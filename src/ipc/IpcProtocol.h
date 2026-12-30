#pragma once
// PlugOrbit - IPC 协议定义（产品级）
// 帧格式：4 字节小端长度前缀 + UTF-8 JSON body
// 消息信封：{ protocol_version, message_id, type, payload }
// 设计详见 docs/IPC_PROTOCOL.md
#include <windows.h>
#include <string>
#include <cstdint>
#include <atomic>
#include "Json.h"   // src/common/Json.h（配置与 IPC 共用的 JSON 实现）

namespace hl {
namespace ipc {

constexpr int kProtocolVersion = 1;
constexpr uint32_t kMaxMessageBytes = 4u * 1024u * 1024u;
constexpr wchar_t kPipeName[] = L"\\\\.\\pipe\\PlugOrbit.Ipc";
// 测试隔离：HL_IPC_PIPE 可指定独立管道名，使隔离验收能与用户真机 daemon 并行运行而不串线。
// 未设置时恒为 kPipeName，生产行为不变。
inline std::wstring PipeName() {
    wchar_t buf[256]{};
    const DWORD n = ::GetEnvironmentVariableW(L"HL_IPC_PIPE", buf, 256);
    if (n == 0 || n >= 256) return kPipeName;
    std::wstring name(buf, n);
    const std::wstring prefix = L"\\\\.\\pipe\\";
    if (name.compare(0, prefix.size(), prefix) != 0) name = prefix + name;
    return name;
}

// 单实例互斥名随 HL_IPC_PIPE 一起隔离：隔离验收可与应用户正在运行的真机 daemon 并行，
// 不会互相抢占单实例，也不会串线。未设置 HL_IPC_PIPE 时保持原名不变。
inline std::wstring IpcMutexName() {
    wchar_t buf[256]{};
    const DWORD n = ::GetEnvironmentVariableW(L"HL_IPC_PIPE", buf, 256);
    if (n == 0 || n >= 256) return L"PlugOrbit.Daemon.Mutex";
    std::wstring tag(buf, n);
    const std::wstring prefix = L"\\\\.\\pipe\\";
    if (tag.compare(0, prefix.size(), prefix) == 0) tag = tag.substr(prefix.size());
    std::wstring safe;
    for (wchar_t c : tag) {
        if ((c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z') ||
            (c >= L'0' && c <= L'9') || c == L'_' || c == L'.' || c == L'-') safe += c;
    }
    return safe.empty() ? L"PlugOrbit.Daemon.Mutex" : L"PlugOrbit.Daemon.Mutex." + safe;
}
// 注意：命名管道没有「读写超时」这个参数。CreateNamedPipeW 的 nDefaultTimeOut
// 是 ConnectNamedPipe 的连接等待上限（曾把它误当 I/O 超时使用，导致监听线程
// 每 5 秒重建实例、与客户端连接产生竞争）。现在监听用 NMPWAIT_WAIT_FOREVER，
// 读写侧的超时由客户端（UI 的 PeekNamedPipe 轮询）负责。
constexpr DWORD kIoTimeoutMs = 5000;

// ---------------------------------------------------------------- 消息类型
// UI -> Daemon 请求
namespace msg {
constexpr char kPing[] = "system.ping";
constexpr char kGetStatus[] = "system.get_status";
// 请求 daemon 退出（卸载用）：payload { save_config: bool }，默认 true；
// false 时不把内存配置写回 rules.json，避免卸载清理后的配置被退出流程重新写回。
constexpr char kQuit[] = "system.quit";
constexpr char kDeviceList[] = "device.get_list";
constexpr char kDeviceRescan[] = "device.rescan";
constexpr char kDeviceResolve[] = "device.resolve";
constexpr char kDeviceSetIgnored[] = "device.set_ignored";
constexpr char kDeviceGetMeta[] = "device.get_meta";
constexpr char kDeviceSetMeta[] = "device.set_meta";
constexpr char kRuleList[] = "rule.get_list";
constexpr char kRuleCreate[] = "rule.create";
constexpr char kRuleUpdate[] = "rule.update";
constexpr char kRuleDelete[] = "rule.delete";
constexpr char kRuleEnable[] = "rule.enable";
constexpr char kRuleDisable[] = "rule.disable";
constexpr char kRuleTest[] = "rule.test";
// 试运行：只读求值，不启动/关闭任何程序。payload 可带 rule（草稿规则）。
constexpr char kRuleDryRun[] = "rule.dry_run";
// 规则诊断：只读求值 + 运行状态 + 最近触发/失败原因与相关日志；payload 可带 id 过滤。
constexpr char kRuleDiagnose[] = "rule.diagnose";
// 单条规则导出/导入（v3）：export 返回 rule JSON；import 把一条规则并入配置（重名/冲突自动生成新 Id）
constexpr char kRuleExport[] = "rule.export";
constexpr char kRuleImport[] = "rule.import";
// 场景 / 模式（v3）：list / save / delete / apply
constexpr char kSceneList[] = "scene.get_list";
constexpr char kSceneSave[] = "scene.save";
constexpr char kSceneDelete[] = "scene.delete";
constexpr char kSceneApply[] = "scene.apply";
// 当前生效场景 Id 与各规则启用状态（场景切换后附带在 scene.apply / scene.get_list 里）
constexpr char kSceneActive[] = "scene.active";
constexpr char kAppList[] = "application.get_list";
constexpr char kAppCreate[] = "application.create";
constexpr char kAppUpdate[] = "application.update";
constexpr char kAppDelete[] = "application.delete";
constexpr char kMonitorPause[] = "monitor.pause";
constexpr char kMonitorResume[] = "monitor.resume";
constexpr char kServiceList[] = "service.get_list";
constexpr char kServiceControl[] = "service.control";
constexpr char kSettingsGet[] = "settings.get";
constexpr char kSettingsUpdate[] = "settings.update";
// Windows 通知测试（审计 1.11）：绕过总开关发一条测试 Toast，供用户验证系统权限
constexpr char kNotificationTest[] = "notification.test";
constexpr char kLogGet[] = "log.get";
constexpr char kLogClear[] = "log.clear";
// 结构化执行历史（只读查询）：payload.count 缺省 200，返回旧→新的 JSONL 记录数组
constexpr char kHistoryGet[] = "history.get";
constexpr char kConfigExport[] = "config.export";
constexpr char kConfigImport[] = "config.import";
// 配置导入预览（只读差异摘要）与配置文件校验（只读）
constexpr char kConfigPreview[] = "config.preview";
constexpr char kConfigValidate[] = "config.validate";

// Daemon -> UI 响应 / 推送
constexpr char kPong[] = "system.pong";
constexpr char kQuitResult[] = "system.quit_result";
constexpr char kStatus[] = "system.status";
constexpr char kServiceListResult[] = "service.list";
constexpr char kServiceControlResult[] = "service.control_result";
constexpr char kDeviceConnected[] = "device.connected";
constexpr char kDeviceDisconnected[] = "device.disconnected";
constexpr char kDeviceUpdated[] = "device.updated";
constexpr char kRuleStateChanged[] = "rule.state_changed";
// 规则配置（含 enabled）被 daemon 侧改动（如托盘切换场景）后广播，供 UI 失效规则缓存
constexpr char kRulesChanged[] = "rules.changed";
// 场景列表（新建/删除/规则被移除导致场景成员变化）被 daemon 侧改动后广播，
// 供 UI 失效场景缓存并刷新规则页场景下拉。
constexpr char kScenesChanged[] = "scenes.changed";
constexpr char kAppStarted[] = "application.started";
constexpr char kAppFailed[] = "application.failed";
constexpr char kAppStopped[] = "application.stopped";
constexpr char kProcessUpdated[] = "process.updated";
constexpr char kLogCreated[] = "log.created";
constexpr char kDaemonStatusChanged[] = "daemon.status_changed";
// 主动退出通知：托盘「退出程序」或 daemon 决定退出时推送，UI 收到后自行关闭退出。
constexpr char kDaemonExiting[] = "daemon.exiting";

// 错误响应
constexpr char kErrorInvalid[] = "error.invalid_message";
constexpr char kErrorUnknown[] = "error.unknown_type";
constexpr char kErrorInternal[] = "error.internal";
} // namespace msg

// ---------------------------------------------------------------- 消息结构
struct Message {
    int protocolVersion = kProtocolVersion;
    std::string messageId;
    std::string type;
    hl::json::Json payload = hl::json::Json::object();
};

inline std::string makeMessageId() {
    static std::atomic<unsigned long long> counter{0};
    return std::to_string(::GetCurrentProcessId()) + "-" +
           std::to_string(counter.fetch_add(1, std::memory_order_relaxed));
}

inline Message makeRequest(const std::string& type) {
    Message m;
    m.type = type;
    m.messageId = makeMessageId();
    return m;
}

inline std::string encode(const Message& m) {
    hl::json::Json root = hl::json::Json::object();
    root["protocol_version"] = m.protocolVersion;
    root["message_id"] = m.messageId;
    root["type"] = m.type;
    root["payload"] = m.payload;
    return root.dump();
}

// 校验并解码。返回 false 时 err 描述原因。
inline bool decode(const std::string& text, Message& out, std::string& err) {
    hl::json::Json root;
    if (!hl::json::Json::parse(text, root, err)) return false;
    if (!root.isObject()) { err = "root is not an object"; return false; }
    const int v = root["protocol_version"].asInt(-1);
    if (v != kProtocolVersion) { err = "unsupported protocol_version"; return false; }
    out.protocolVersion = v;
    out.messageId = root["message_id"].asString();
    out.type = root["type"].asString();
    if (out.messageId.empty()) { err = "missing message_id"; return false; }
    if (out.type.empty()) { err = "missing type"; return false; }
    const auto& p = root["payload"];
    out.payload = p.isObject() ? p : hl::json::Json::object();
    return true;
}

inline Message makeError(const std::string& type, const std::string& detail,
                         const std::string& messageId = std::string()) {
    Message m;
    m.type = type;
    m.messageId = messageId.empty() ? makeMessageId() : messageId;
    m.payload["detail"] = detail;
    return m;
}

// ---------------------------------------------------------------- 帧读写
inline bool writeAll(HANDLE h, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD written = 0;
        if (!::WriteFile(h, data + off, static_cast<DWORD>(len - off), &written, nullptr)) return false;
        if (written == 0) return false;
        off += written;
    }
    return true;
}

inline bool writeFrame(HANDLE h, const std::string& utf8) {
    if (utf8.size() > kMaxMessageBytes) return false;
    const uint32_t len = static_cast<uint32_t>(utf8.size());
    const char hdr[4] = {
        static_cast<char>(len & 0xFF),
        static_cast<char>((len >> 8) & 0xFF),
        static_cast<char>((len >> 16) & 0xFF),
        static_cast<char>((len >> 24) & 0xFF)
    };
    return writeAll(h, hdr, 4) && writeAll(h, utf8.data(), utf8.size());
}

inline bool readExact(HANDLE h, char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        DWORD got = 0;
        if (!::ReadFile(h, data + off, static_cast<DWORD>(len - off), &got, nullptr)) return false;
        if (got == 0) return false;
        off += got;
    }
    return true;
}

inline bool readFrame(HANDLE h, std::string& utf8) {
    char hdr[4];
    if (!readExact(h, hdr, 4)) return false;
    const uint32_t len = static_cast<uint32_t>(static_cast<unsigned char>(hdr[0]))
        | (static_cast<uint32_t>(static_cast<unsigned char>(hdr[1])) << 8)
        | (static_cast<uint32_t>(static_cast<unsigned char>(hdr[2])) << 16)
        | (static_cast<uint32_t>(static_cast<unsigned char>(hdr[3])) << 24);
    if (len > kMaxMessageBytes) return false;
    utf8.assign(len, '\0');
    return len == 0 || readExact(h, utf8.data(), len);
}

// ---------------------------------------------------------------- UTF-8 <-> Wide
inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}
inline std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n > 0 ? n : 0), '\0');
    if (n > 0) ::WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n, nullptr, nullptr);
    return out;
}

} // namespace ipc
} // namespace hl
