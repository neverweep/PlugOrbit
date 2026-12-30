#include "IpcServer.h"
#include "../common/UiSettings.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <process.h>
#include <sddl.h>

namespace hl {
namespace ipc {

namespace {

// IPC 侧诊断日志：会话建立/结束、写失败、解码失败都必须留痕。
// 此前三处 WriteFile 失败被静默丢弃，客户端表现为「连接成功、写入成功、
// 永不应答」，而 daemon 侧没有任何记录 —— 没有日志就无法定位这类问题。
// 诊断文件保持打开（原先每次追加都 fopen/fclose，事件频繁时是可见开销）；
// 仅在首次调用时创建目录/打开文件，进程退出由系统回收句柄。
void ipcLog(const char* what, const char* detail = nullptr) {
    static std::mutex logMu;
    std::lock_guard<std::mutex> lk(logMu);
    static FILE* f = nullptr;
    if (!f) {
        // 诊断文件跟随 exe：logs\daemon-ipc.log（不再写 %LOCALAPPDATA%\PlugOrbit）
        const std::wstring wpath = hl::uiprefs::diagPath(L"daemon-ipc.log");
        if (_wfopen_s(&f, wpath.c_str(), L"a") != 0) { f = nullptr; return; }
    }
    SYSTEMTIME st;
    ::GetLocalTime(&st);
    if (detail)
        fprintf(f, "[%02u:%02u:%02u.%03u] %s: %s\n", st.wHour, st.wMinute, st.wSecond,
                st.wMilliseconds, what, detail);
    else
        fprintf(f, "[%02u:%02u:%02u.%03u] %s\n", st.wHour, st.wMinute, st.wSecond,
                st.wMilliseconds, what);
    fflush(f);
}

// 单次 I/O 的超时上限。出站写超过它说明客户端已停止读取（缓冲满），
// 继续等只会重现「同步写永久阻塞 + 持锁冻结」的故障，必须放弃该客户端。
constexpr DWORD kWriteTimeoutMs = 2000;
// 帧内后续分段的读超时：兜底半截帧；等待帧首字节（空闲连接）不设超时。
constexpr DWORD kReadTimeoutMs = 30000;
// 监听线程的 ConnectNamedPipe 等待步长：便于周期检查 stopRequested_。
constexpr DWORD kConnectStepMs = 250;

// ------------------------------------------------------------ 重叠 I/O 原语

// 重叠等待完成；超时返回 false 并取消在途 I/O。
bool ovWait(HANDLE pipe, OVERLAPPED& ov, DWORD timeoutMs) {
    const DWORD w = ::WaitForSingleObject(ov.hEvent, timeoutMs);
    if (w == WAIT_OBJECT_0) return true;
    ::CancelIoEx(pipe, &ov);
    // 取消后等一次，避免句柄关闭时 OVERLAPPED 仍被引用
    if (w == WAIT_TIMEOUT) {
        ::WaitForSingleObject(ov.hEvent, 1000);
        ::ResetEvent(ov.hEvent);
    }
    return false;
}

// 分段读满 len 字节；超时/失败返回 false。
// event 由调用方复用（原实现每段 I/O 都 CreateEventW/CloseHandle，高频请求下开销明显），
// 每次发起重叠 I/O 前 ResetEvent，完成后不复位，下次操作前再 Reset。
// firstWait: 第一段（等待帧首字节）的等待上限，可传 INFINITE：
//   连接空闲时请求线程不应周期性超时断开（旧实现靠 PeekNamedPipe 轮询保持会话，
//   空闲永不超时）；一旦有数据到达，同帧后续分段改用 timeoutMs 兜底。
bool readExactTimeout(HANDLE pipe, uint8_t* dst, DWORD len, DWORD timeoutMs, DWORD firstWait,
                      HANDLE event) {
    DWORD off = 0;
    while (off < len) {
        const DWORD waitMs = (off == 0) ? firstWait : timeoutMs;
        ::ResetEvent(event);
        OVERLAPPED ov{};
        ov.hEvent = event;
        DWORD got = 0;
        BOOL ok = ::ReadFile(pipe, dst + off, len - off, nullptr, &ov);
        if (!ok && ::GetLastError() != ERROR_IO_PENDING) return false;
        if (!ovWait(pipe, ov, waitMs)) return false;
        if (!::GetOverlappedResult(pipe, &ov, &got, FALSE) || got == 0) return false;
        off += got;
    }
    return true;
}

// 分段写完一帧；超时/失败返回 false。每次 WriteFile 都是独立重叠操作
// （命名管道不依赖 OVERLAPPED 偏移）。event 复用同 readExactTimeout。
bool writeAllTimeout(HANDLE pipe, const uint8_t* src, DWORD len, DWORD timeoutMs, HANDLE event) {
    DWORD off = 0;
    while (off < len) {
        ::ResetEvent(event);
        OVERLAPPED ov{};
        ov.hEvent = event;
        DWORD wrote = 0;
        BOOL ok = ::WriteFile(pipe, src + off, len - off, nullptr, &ov);
        if (!ok && ::GetLastError() != ERROR_IO_PENDING) return false;
        if (!ovWait(pipe, ov, timeoutMs)) return false;
        if (!::GetOverlappedResult(pipe, &ov, &wrote, FALSE) || wrote == 0) return false;
        off += wrote;
    }
    return true;
}

bool readFrame(HANDLE pipe, std::string& frame, DWORD timeoutMs, HANDLE event) {
    uint8_t header[4];
    // 等帧首字节不设超时（空闲连接保持会话；stop() 的 CancelIoEx 会唤醒），
    // 帧内后续分段用 timeoutMs 兜底半截帧。
    if (!readExactTimeout(pipe, header, 4, timeoutMs, INFINITE, event)) return false;
    const uint32_t len =
        static_cast<uint32_t>(header[0]) | (static_cast<uint32_t>(header[1]) << 8) |
        (static_cast<uint32_t>(header[2]) << 16) | (static_cast<uint32_t>(header[3]) << 24);
    if (len > kMaxMessageBytes) return false;
    if (len == 0) { frame = "{}"; return true; }
    frame.resize(len);
    if (!readExactTimeout(pipe, reinterpret_cast<uint8_t*>(frame.data()), len, timeoutMs,
                          timeoutMs, event))
        return false;
    return true;
}

} // namespace

IpcServer& IpcServer::instance() {
    static IpcServer inst;
    return inst;
}

SECURITY_ATTRIBUTES* IpcServer::makePipeSecurity() {
    // DACL：仅当前用户、SYSTEM、Administrators 完全控制。
    // SDDL: D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)
    //   SY=SYSTEM, BA=Administrators, OW=Owner(当前用户)
    static SECURITY_DESCRIPTOR sd{};
    static SECURITY_ATTRIBUTES sa{};
    static bool initialized = false;
    if (initialized) return &sa;

    if (!::InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION)) return nullptr;
    PSECURITY_DESCRIPTOR pSd = nullptr;
    if (!::ConvertStringSecurityDescriptorToSecurityDescriptorA(
            "D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)",
            SDDL_REVISION_1, &pSd, nullptr)) {
        return nullptr;
    }
    // 把转换得到的自相对 SD 复制进静态缓冲（简化：直接引用其 DACL 指针需保活，
    // 这里改为把整个 SD 保留在堆上，sa 指向它）。
    static PSECURITY_DESCRIPTOR heapSd = pSd;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = heapSd;
    sa.bInheritHandle = FALSE;
    initialized = true;
    return &sa;
}

void IpcServer::setRequestHandler(RequestHandler handler) {
    std::lock_guard<std::mutex> lk(clientsMu_);
    handler_ = std::move(handler);
}

int IpcServer::clientCount() const {
    std::lock_guard<std::mutex> lk(clientsMu_);
    return static_cast<int>(clients_.size());
}

// 会话线程负责创建/关闭 client.readEvent、client.writeEvent。
void IpcServer::closeClient(Client& c) {
    std::lock_guard<std::mutex> lk(c.mu);
    if (c.closed) return;
    c.closed = true;
    if (c.pipe) {
        ::CancelIoEx(c.pipe, nullptr);       // 唤醒阻塞在读写上的会话
        ::DisconnectNamedPipe(c.pipe);
        ::CloseHandle(c.pipe);
        c.pipe = nullptr;
    }
    if (c.readEvent) {
        ::CloseHandle(c.readEvent);
        c.readEvent = nullptr;
    }
    if (c.writeEvent) {
        ::CloseHandle(c.writeEvent);
        c.writeEvent = nullptr;
    }
}

bool IpcServer::writeClient(Client& c, const std::string& frame) {
    std::lock_guard<std::mutex> lk(c.mu);
    if (c.closed || c.dead || !c.pipe || !c.writeEvent) return false;
    // 帧格式 = 4 字节小端长度前缀 + UTF-8 JSON（对齐 IpcProtocol.h 的 writeFrame）。
    // encode() 只产 JSON，前缀必须在这里补上 —— 曾经漏掉前缀直接写 JSON，
    // UI 侧 ReadFrame 把 JSON 头 4 字节当长度读，导致 ping/请求全部解析失败。
    if (frame.size() > kMaxMessageBytes) return false;
    std::string buf;
    buf.reserve(4 + frame.size());
    const uint32_t len = static_cast<uint32_t>(frame.size());
    buf.push_back(static_cast<char>(len & 0xFF));
    buf.push_back(static_cast<char>((len >> 8) & 0xFF));
    buf.push_back(static_cast<char>((len >> 16) & 0xFF));
    buf.push_back(static_cast<char>((len >> 24) & 0xFF));
    buf.append(frame);
    if (!writeAllTimeout(c.pipe, reinterpret_cast<const uint8_t*>(buf.data()),
                         static_cast<DWORD>(buf.size()), kWriteTimeoutMs, c.writeEvent)) {
        // 写失败/超时：帧序已不可信（可能写了一半），标记死亡。
        // 句柄仍由会话线程负责关闭（通过 Peek 失败或 stop 触发 closeClient）。
        c.dead = true;
        return false;
    }
    return true;
}

void IpcServer::clientSession(ClientPtr client) {
    std::string frame;
    HANDLE pipe = client->pipe;
    // 每个客户端两个可复用的重叠 I/O 事件（必须在注册进 clients_ 之前创建好，
    // 否则并发的 broadcast 可能在事件创建前就尝试写入而失败）：
    //   readEvent  —— 仅会话线程用于读（与广播写可并发在途，全双工管道允许）；
    //   writeEvent —— writeClient 在 client.mu 下用于写，与广播/应答串行。
    // 原实现每段 I/O 都 CreateEventW/CloseHandle，高频往返时是持续开销。
    client->readEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    client->writeEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!client->readEvent || !client->writeEvent) {
        ipcLog("CreateEvent failed in client session");
        closeClient(*client);
        return;
    }
    // 注册到客户端列表（只动列表，不做 I/O）
    {
        std::lock_guard<std::mutex> lk(clientsMu_);
        clients_.push_back(client);
    }
    ipcLog("client session started");
    while (running_.load() && !stopRequested_.load() && client->readEvent && client->writeEvent) {
        // 直接发起重叠读：帧到达即唤醒，空闲时不占 CPU（原实现 PeekNamedPipe +
        // Sleep 轮询，连接空闲时仍每秒唤醒上百次）。空闲等待不设超时（保持长连接），
        // 帧内后续分段带 kReadTimeoutMs 兜底；断开时 ReadFile 立即失败退出会话。
        if (!readFrame(pipe, frame, kReadTimeoutMs, client->readEvent)) break;
        Message req;
        std::string err;
        if (!decode(frame, req, err)) {
            ipcLog("decode failed", err.c_str());
            Message resp = makeError(msg::kErrorInvalid, err, makeMessageId());
            if (!writeClient(*client, encode(resp))) break;
            continue;
        }
        RequestHandler handler;
        {
            std::lock_guard<std::mutex> lk(clientsMu_);
            handler = handler_;
        }
        Message resp;
        bool shouldReply = true;
        if (handler) {
            try {
                shouldReply = handler(req, resp);
            } catch (const std::exception& e) {
                resp = makeError(msg::kErrorInternal, e.what(), req.messageId);
                shouldReply = true;
            } catch (...) {
                resp = makeError(msg::kErrorInternal, "unknown exception", req.messageId);
                shouldReply = true;
            }
        } else {
            resp = makeError(msg::kErrorUnknown, "no handler registered", req.messageId);
        }
        if (shouldReply) {
            if (resp.messageId.empty()) resp.messageId = req.messageId;
            if (resp.protocolVersion != kProtocolVersion) resp.protocolVersion = kProtocolVersion;
            if (!writeClient(*client, encode(resp))) {
                ipcLog("response write failed, ending session");
                break;
            }
        }
    }
    // 从客户端列表移除并关闭（closeClient 内部与并发写互斥）
    {
        std::lock_guard<std::mutex> lk(clientsMu_);
        clients_.erase(std::remove(clients_.begin(), clients_.end(), client), clients_.end());
    }
    closeClient(*client);
    ipcLog("client session ended");
}

void IpcServer::listenLoop() {
    // 重叠监听模型：ConnectNamedPipe 用重叠 + 分步等待，
    // 每 kConnectStepMs 检查一次 stopRequested_，退出不再依赖唤醒技巧。
    while (running_.load() && !stopRequested_.load()) {
        HANDLE pipe = ::CreateNamedPipeW(
            PipeName().c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            65536, 65536, NMPWAIT_WAIT_FOREVER,
            makePipeSecurity());
        if (pipe == INVALID_HANDLE_VALUE) {
            char detail[64];
            snprintf(detail, sizeof(detail), "gle=%lu", ::GetLastError());
            ipcLog("CreateNamedPipe failed", detail);
            ::Sleep(200);
            continue;
        }

        OVERLAPPED cov{};
        cov.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!cov.hEvent) {
            ipcLog("CreateEvent failed in listen loop");
            ::CloseHandle(pipe);
            ::Sleep(50);
            continue;
        }
        // 连接判定：显式区分三种成功路径，避免 GetLastError 被中间调用污染。
        //   1) 同步返回 TRUE：客户端在调用前已连上；
        //   2) ERROR_PIPE_CONNECTED / ERROR_NO_DATA：连接已建立（后者是连上即断）；
        //   3) ERROR_IO_PENDING：分步等待事件，期间响应 stop。
        bool connectedOk = false;
        BOOL connected = ::ConnectNamedPipe(pipe, &cov);
        if (connected) {
            connectedOk = true;
        } else {
            const DWORD err = ::GetLastError();
            if (err == ERROR_PIPE_CONNECTED || err == ERROR_NO_DATA) {
                connectedOk = true;
            } else if (err == ERROR_IO_PENDING) {
                while (running_.load() && !stopRequested_.load()) {
                    const DWORD w = ::WaitForSingleObject(cov.hEvent, kConnectStepMs);
                    if (w == WAIT_OBJECT_0) { connectedOk = true; break; }
                    if (w == WAIT_FAILED) break;
                }
            } else {
                char detail[64];
                snprintf(detail, sizeof(detail), "gle=%lu", err);
                ipcLog("ConnectNamedPipe failed", detail);
            }
        }
        ::CloseHandle(cov.hEvent);
        if (!connectedOk) {
            char detail[64];
            snprintf(detail, sizeof(detail), "gle=%lu", ::GetLastError());
            ipcLog("listen: connect not ok", detail);
            ::CloseHandle(pipe);
            continue;   // stop 或等待失败：循环条件负责退出
        }

        if (running_.load() && !stopRequested_.load()) {
            ipcLog("listen: client accepted, spawning session");
            auto client = std::make_shared<Client>();
            client->pipe = pipe;
            std::thread t(&IpcServer::clientSession, this, std::move(client));
            t.detach();  // 会话线程自行管理生命周期
        } else {
            ::DisconnectNamedPipe(pipe);
            ::CloseHandle(pipe);
        }
    }
}

bool IpcServer::start() {
    if (running_.load()) return true;
    stopRequested_.store(false);
    stopEvent_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stopEvent_) return false;
    running_.store(true);
    listenThread_ = reinterpret_cast<HANDLE>(
        ::_beginthreadex(nullptr, 0, [](void* self) -> unsigned {
            static_cast<IpcServer*>(self)->listenLoop();
            return 0;
        }, this, 0, nullptr));
    if (!listenThread_) {
        running_.store(false);
        ::CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
        return false;
    }
    return true;
}

void IpcServer::stop() {
    if (!running_.load()) return;
    stopRequested_.store(true);
    running_.store(false);
    if (stopEvent_) ::SetEvent(stopEvent_);

    // 取消所有客户端的在途 I/O，会话线程随即检测到并正常收尾
    std::vector<ClientPtr> snapshot;
    {
        std::lock_guard<std::mutex> lk(clientsMu_);
        snapshot = clients_;
    }
    for (auto& c : snapshot) {
        std::lock_guard<std::mutex> wk(c->mu);
        if (!c->closed && c->pipe) ::CancelIoEx(c->pipe, nullptr);
    }

    if (listenThread_) {
        ::WaitForSingleObject(listenThread_, 3000);
        ::CloseHandle(listenThread_);
        listenThread_ = nullptr;
    }
    if (stopEvent_) {
        ::CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
}

void IpcServer::broadcast(const Message& event) {
    const std::string frame = encode(event);
    // 只取快照（shared_ptr 保活），写操作在锁外逐个进行：
    // 任一客户端写超时都只影响它自己，绝不阻塞其它客户端或会话注册。
    std::vector<ClientPtr> snapshot;
    {
        std::lock_guard<std::mutex> lk(clientsMu_);
        snapshot = clients_;
    }
    for (auto& c : snapshot) {
        if (!writeClient(*c, frame)) {
            ipcLog("broadcast write failed, dropping client");
            // 写超时/失败已把 c.dead 置位；但会话线程此时通常阻塞在空闲读的
            // INFINITE 首字节等待上，不会自行退出 —— 于是这个死客户端会永久留在
            // clients_ 中，之后每一次广播都要再白等 2 秒写超时，拖垮整个事件推送。
            // 主动取消该管道的在途 I/O 唤醒会话线程走正常清理；不能在此直接
            // closeClient：会话线程可能仍持有 readEvent 并在 WaitForSingleObject 中。
            // closeClient may win the race after writeClient releases c.mu; protect
            // the HANDLE read so a recycled handle is never passed to CancelIoEx.
            {
                std::lock_guard<std::mutex> lk(c->mu);
                if (!c->closed && c->pipe) ::CancelIoEx(c->pipe, nullptr);
            }
        }
    }
}

} // namespace ipc
} // namespace hl
