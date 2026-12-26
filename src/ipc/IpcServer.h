#pragma once
// Named Pipe 服务端：多客户端 + 重叠 I/O + DACL ACL + 事件推送
// 职责：接受多个 UI 连接，分发请求给注册的处理器，向所有客户端推送事件。
//
// 冻结教训（2026-12-22 实测）：旧实现所有读写均为同步阻塞，且 broadcast()
// 整体持有 clientsMu_ 再逐客户端 WriteFile。一旦某个客户端停止读取
// （UI 事件线程死亡、管道半开），出站缓冲写满后 WriteFile 永久阻塞：
//   broadcast 持 clientsMu_ 等 writeMu_（被卡死的会话写持有）
//   → 新会话注册卡在 clientsMu_ → 整个 IPC 冻结（实测新连接连
//   "client session started" 日志都打不出来，ping 永不应答）。
//
// 现在的设计：
//   1. 管道一律 FILE_FLAG_OVERLAPPED，所有 I/O 带超时（写 2s），超时即
//      CancelIoEx 并判该客户端死亡 —— 任何写都不会无限阻塞。
//   2. 每客户端一把独立互斥（mu），串行化「写 + 关闭」：写失败标记 dead，
//      后续写直接跳过；关闭前必须拿到 mu，保证没有在途 I/O。
//   3. clientsMu_ 只保护客户端列表的增删，绝不在持有期间做任何 I/O。
//      广播先取快照再逐个写，杜绝锁序死锁。
#include "IpcProtocol.h"
#include <windows.h>
#include <functional>
#include <mutex>
#include <vector>
#include <memory>
#include <atomic>
#include <string>

namespace hl {
namespace ipc {

// 请求处理器：入站消息 -> 响应消息（返回 false 表示不产生响应）
using RequestHandler = std::function<bool(const Message& req, Message& resp)>;

class IpcServer {
public:
    static IpcServer& instance();

    // 启动服务端（创建管道、ACL、监听线程）。成功返回 true。
    bool start();
    void stop();

    // 注册请求处理器（在监听线程调用，处理器需线程安全）
    void setRequestHandler(RequestHandler handler);

    // 向所有已连接客户端推送事件；写不阻塞（带超时），失败客户端被标记死亡。
    void broadcast(const Message& event);

    bool running() const { return running_.load(); }
    int clientCount() const;

private:
    IpcServer() = default;
    ~IpcServer() = default;
    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    // 单个客户端：独立互斥保护「写 / 关闭」互斥进行
    struct Client {
        HANDLE pipe = nullptr;
        HANDLE readEvent = nullptr;    // 会话线程独占的重叠读事件（可复用）
        HANDLE writeEvent = nullptr;   // 广播/应答写共用的重叠写事件（受 mu 保护）
        std::mutex mu;
        bool closed = false;   // 已关闭：后续写一律拒绝
        bool dead = false;     // 写失败/超时：管道帧序已不可信，跳过后续写
    };
    using ClientPtr = std::shared_ptr<Client>;

    // 创建仅当前用户 + SYSTEM + Administrators 可访问的 DACL
    static SECURITY_ATTRIBUTES* makePipeSecurity();

    // 单个客户端会话（运行在独立线程）
    void clientSession(ClientPtr client);
    void listenLoop();

    // 关闭客户端：标记 closed -> 取消在途 I/O -> 断开 -> 关句柄。
    // 持有 client.mu 期间完成，保证没有并发写正在使用句柄。
    static void closeClient(Client& c);

    // 对单个客户端写一帧：持 client.mu 与 closeClient 互斥，写带超时；
    // 失败/超时标记 dead，绝不无限阻塞。返回 false 表示客户端不可用。
    static bool writeClient(Client& c, const std::string& frame);

    RequestHandler handler_;
    mutable std::mutex clientsMu_;
    std::vector<ClientPtr> clients_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stopRequested_{false};
    HANDLE listenThread_ = nullptr;
    HANDLE stopEvent_ = nullptr;
};

} // namespace ipc
} // namespace hl
