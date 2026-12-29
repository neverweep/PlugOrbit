#pragma once
// PlugOrbit - MCP (Model Context Protocol) 服务端（v1.7.0 新增）
//
// 目标：让外部 agent（Claude / 其它 MCP 客户端）通过标准 MCP 协议
// 创建、编辑、管理 PlugOrbit 的全部规则 —— 复用 daemon IPC 数据面的
// 同一套 ConfigManager 写入路径（mutateRules），不绕开任何校验与落盘逻辑。
//
// 传输层：streamable HTTP（POST 单端点，JSON-RPC 2.0），仅绑定 127.0.0.1。
// 安全模型：
//   1. 只监听 loopback，局域网不可达；
//   2. 可选 Bearer Token 鉴权（settings.mcp_token 非空时强制校验）；
//   3. 会话线程与 IPC 数据面一样运行在独立线程，全部业务调用走
//      ConfigManager 的加锁接口（snapshot / mutateRules）。
//
// 生命周期：由 DaemonMain 在配置加载后按 settings.mcp_enabled 启动/停止；
// settings.update 热更新时经 ConfigManager::setOnChanged 回调联动重启。
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <string>
#include <functional>
#include <atomic>
#include <mutex>
#include <thread>

namespace hl {
namespace mcp {

// 每条规则的完整 JSON（与 IPC rule.get_list 的 ruleToJson 输出同一字段契约）
using RuleListProvider = std::function<std::string()>;

class McpServer {
public:
    static McpServer& instance();

    // 启动 HTTP 监听（127.0.0.1:port）。已在运行时先停止旧实例再启动。
    // token 为空 = 不鉴权（仅 loopback 保护）。
    bool start(int port, const std::string& token);
    // 停止监听并等待线程退出（幂等）。
    void stop();

    bool running() const { return running_.load(); }
    int port() const { return port_.load(); }

private:
    McpServer() = default;
    ~McpServer() = default;
    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // 监听线程：accept 循环，每连接短线程处理（MCP 客户端量级极小）
    void listenLoop();
    // 处理单个 HTTP 连接：读请求 → 路由 → 写响应（Connection: close）
    void handleConnection(SOCKET fd);
    // 已持 startMutex_ 的内部停止路径：stop() 与 start() 复用。
    // 严禁在未持锁状态下直接调用（v1.7.0 死锁教训：stop() 若在持锁路径上
    // 再次锁 startMutex_，std::mutex 非递归 → MSVC 抛 ERROR_POSSIBLE_DEADLOCK
    // "resource deadlock would occur"，监听状态被破坏后 daemon 随之崩溃）。
    void stopLocked();

    std::atomic<bool> running_{false};
    std::atomic<int> port_{0};
    // token 在连接线程读取、start() 写入：用 mutex + 局部拷贝读写，
    // 避免跨线程数据竞争（string 非原子）。
    std::mutex tokenMutex_;
    std::string token_;
    std::mutex startMutex_;
    SOCKET listenSock_ = INVALID_SOCKET;
    std::thread listenThread_;
    bool wsaInitialized_ = false;
};

} // namespace mcp
} // namespace hl
