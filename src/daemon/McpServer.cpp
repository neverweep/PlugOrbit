// PlugOrbit - MCP 服务端实现（v1.7.0）
//
// 协议：MCP 2.x streamable HTTP —— POST / 带 JSON-RPC 2.0 请求体；
// 响应为 application/json（无 SSE 流式需求：全部工具都是短平快调用）。
// 实现的方法：
//   initialize            → 协议握手（serverInfo + capabilities）
//   notifications/initialized（通知，204）
//   ping                  → {}（健康检查）
//   tools/list            → 工具清单（rule.* 全集 + device/scene 只读集）
//   tools/call            → 执行工具，映射到 daemon IPC 数据面同一套处理逻辑
//
// 工具集（与 IPC msg:: 常量一一对应，字段契约沿用 docs/IPC_PROTOCOL.md）：
//   rule.list / rule.get / rule.create / rule.update / rule.delete
//   rule.enable / rule.disable / rule.test / rule.dry_run / rule.diagnose
//   rule.export / rule.import
//   scene.list / scene.apply
//   device.list / settings.get / settings.update
//   status.get（daemon 运行状态）/ history.get（结构化执行历史）
//
// 设计约束（全部继承自 IpcServer 的冻结教训）：
//   - 任何写都不得无限阻塞：recv/send 带超时，超时即断开；
//   - 会话线程绝不长期持锁：业务处理走 ConfigManager 加锁接口；
//   - 崩溃隔离：JSON-RPC 处理整段 try/catch，异常转 -32603。
#include "McpServer.h"
#include "../ipc/IpcProtocol.h"
#include "../config/ConfigManager.h"
#include "../config/ModelJson.h"
#include "../common/UiSettings.h"
#include "../common/Utils.h"
#include "../daemon/IpcDataHandlers.h"
#include "../ipc/IpcServer.h"
#include "../engine/StateManager.h"
#include "../engine/ExecutionHistory.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")

namespace hl {
namespace mcp {

namespace {

// ---------------------------------------------------------------- 日志

// MCP 侧诊断日志（与 IpcServer::ipcLog 同风格）：启动/停止/请求失败必须留痕。
void mcpLog(const char* what, const char* detail = nullptr) {
    static std::mutex logMu;
    std::lock_guard<std::mutex> lk(logMu);
    static FILE* f = nullptr;
    if (!f) {
        const std::wstring wpath = uiprefs::diagPath(L"daemon-mcp.log");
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

// ---------------------------------------------------------------- JSON-RPC 帮助

using json::Json;

// 组 JSON-RPC 成功响应
Json makeResult(const Json& id, Json result) {
    Json r = Json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["result"] = std::move(result);
    return r;
}

// 组 JSON-RPC 错误响应（code/message/data 可选）
Json makeRpcError(const Json& id, int code, const std::string& message,
                  const std::string& data = "") {
    Json e = Json::object();
    e["code"] = code;
    e["message"] = message;
    if (!data.empty()) e["data"] = data;
    Json r = Json::object();
    r["jsonrpc"] = "2.0";
    r["id"] = id;
    r["error"] = std::move(e);
    return r;
}

// ---------------------------------------------------------------- 工具定义

// 工具的 inputSchema 定义（MCP 要求 JSON Schema 形式）。
// 保持精简：description 一句话说明，字段用 type + description 描述。
Json prop(const char* type, const char* desc) {
    Json p = Json::object();
    p["type"] = type;
    p["description"] = desc;
    return p;
}

Json toolDef(const char* name, const char* desc, Json props, const char* required = "") {
    Json t = Json::object();
    t["name"] = name;
    t["description"] = desc;
    Json schema = Json::object();
    schema["type"] = "object";
    schema["properties"] = std::move(props);
    // required 数组：逗号分隔名 → 数组
    Json req = Json::array();
    std::string reqStr(required);
    size_t pos = 0;
    while (pos < reqStr.size()) {
        const size_t comma = reqStr.find(',', pos);
        const std::string item = reqStr.substr(pos,
            comma == std::string::npos ? std::string::npos : comma - pos);
        if (!item.empty()) req.push_back(Json(item));
        if (comma == std::string::npos) break;
        pos = comma + 1;
    }
    if (req.size() > 0) schema["required"] = req;
    t["inputSchema"] = std::move(schema);
    return t;
}

// 全部工具清单（tools/list 返回）
Json toolsList() {
    Json arr = Json::array();
    Json p;

    p = Json::object();
    p["keyword"] = prop("string", "Case-insensitive substring matched against rule id/name");
    p["enabled"] = prop("boolean", "Filter by rule enabled state");
    arr.push_back(toolDef("rule.list", "List all automation rules with runtime state", std::move(p)));

    p = Json::object();
    p["id"] = prop("string", "Rule id");
    arr.push_back(toolDef("rule.get", "Get one rule's full JSON (chains, conditions, actions)",
                          std::move(p), "id"));

    p = Json::object();
    p["rule"] = prop("object", "Full rule JSON (same schema as rule.get output; "
                              "id optional -> auto-generated; start_chain.items[].kind: "
                              "application|service|action)");
    arr.push_back(toolDef("rule.create", "Create a new rule", std::move(p), "rule"));

    p = Json::object();
    p["rule"] = prop("object", "Full rule JSON; rule.id must reference an existing rule");
    arr.push_back(toolDef("rule.update", "Replace an existing rule (full-object update)",
                          std::move(p), "rule"));

    p = Json::object();
    p["id"] = prop("string", "Rule id to delete");
    arr.push_back(toolDef("rule.delete", "Delete a rule permanently", std::move(p), "id"));

    p = Json::object();
    p["id"] = prop("string", "Rule id to enable");
    arr.push_back(toolDef("rule.enable", "Enable a rule", std::move(p), "id"));

    p = Json::object();
    p["id"] = prop("string", "Rule id to disable");
    arr.push_back(toolDef("rule.disable", "Disable a rule", std::move(p), "id"));

    p = Json::object();
    p["id"] = prop("string", "Rule id to test");
    arr.push_back(toolDef("rule.test", "Force-evaluate a rule now (may launch applications; "
                          "ask-user prompts can block up to 60s)", std::move(p), "id"));

    p = Json::object();
    p["rule"] = prop("object", "Optional draft rule JSON; omit to dry-run all saved rules");
    arr.push_back(toolDef("rule.dry_run", "Read-only evaluation: what would trigger now, "
                          "nothing is launched", std::move(p)));

    p = Json::object();
    p["id"] = prop("string", "Optional rule id; omit to diagnose all rules");
    arr.push_back(toolDef("rule.diagnose", "Read-only diagnosis: why a rule did/did not "
                          "trigger + recent failure logs", std::move(p)));

    p = Json::object();
    p["id"] = prop("string", "Rule id to export");
    arr.push_back(toolDef("rule.export", "Export one rule as JSON", std::move(p), "id"));

    p = Json::object();
    p["rule"] = prop("object", "Rule JSON to import (id conflict -> new id; name conflict -> suffix)");
    arr.push_back(toolDef("rule.import", "Import a rule (never overwrites existing ids)",
                          std::move(p), "rule"));

    arr.push_back(toolDef("scene.list", "List scenes and current per-rule enable states",
                          Json::object()));

    p = Json::object();
    p["id"] = prop("string", "Scene id to apply");
    arr.push_back(toolDef("scene.apply", "Apply a scene: enable its rules, disable the rest "
                          "(mutually exclusive)", std::move(p), "id"));

    p = Json::object();
    p["state"] = prop("string", "connected | disconnected | ignored | all (default all)");
    p["keyword"] = prop("string", "Case-insensitive substring filter");
    arr.push_back(toolDef("device.list", "List hardware devices with connection state",
                          std::move(p)));

    p = Json::object();
    p["field"] = prop("string", "Optional single field name; omit for all settings");
    arr.push_back(toolDef("settings.get", "Read current settings (debounce, logging, mcp...)",
                          std::move(p)));

    p = Json::object();
    p["settings"] = prop("object", "Partial settings object; only provided keys are updated "
                                    "(e.g. {\"enable_logging\": true})");
    arr.push_back(toolDef("settings.update", "Update settings incrementally",
                          std::move(p), "settings"));

    arr.push_back(toolDef("status.get", "Daemon status: running, rule count, client count, "
                          "monitoring paused", Json::object()));

    p = Json::object();
    p["count"] = prop("integer", "Maximum number of recent records (1..500, default 50)");
    p["rule_id"] = prop("string", "Optional rule id filter (exact match)");
    p["success"] = prop("boolean", "Optional success filter");
    arr.push_back(toolDef("history.get", "Read recent structured execution history "
                          "(rule triggers and action results)", std::move(p)));
    return arr;
}

// ---------------------------------------------------------------- 工具执行

// 把一次工具调用翻译成 daemon IPC 数据面调用（复用 handleDataRequest，
// 与 UI 走同一套校验/落盘/广播路径 —— MCP 与 UI 永不漂移）。
// 返回 JSON-RPC result 对象（content 数组包一层文本，MCP tools/call 契约）。
Json callTool(const std::string& name, const Json& args, std::string& callErr) {
    const bool running = hl::mcp::McpServer::instance().running();

    // 结构化执行历史：直接读 ExecutionHistory 内存环（与 UI「执行历史」页签同源），
    // 不落 IPC 数据面；支持条数 / 规则 / 成败过滤，供 MCP 客户端做触发排障。
    if (name == "history.get") {
        int limit = 50;
        if (args.contains("count") && args["count"].isNumber())
            limit = args["count"].asInt();
        if (limit < 1) limit = 1;
        if (limit > 500) limit = 500;
        const std::string ruleFilter = args.contains("rule_id") && args["rule_id"].isString()
            ? args["rule_id"].asString() : "";
        const bool hasSuccess = args.contains("success") && args["success"].isBool();
        const bool wantSuccess = args["success"].asBool(true);
        // 先按条件过滤再取最近 limit 条，避免「取末 50 条再过滤」导致有过滤时结果过少。
        // 内存环上限 500，全部取出过滤后截断即可；输出保持旧→新时间序。
        auto all = hl::ExecutionHistory::instance().recent(500);
        std::vector<ExecutionRecord> matched;
        for (const auto& r : all) {
            if (!ruleFilter.empty() && utils::WideToUtf8(r.ruleId) != ruleFilter) continue;
            if (hasSuccess && r.success != wantSuccess) continue;
            matched.push_back(r);
        }
        if (matched.size() > static_cast<size_t>(limit))
            matched.erase(matched.begin(), matched.end() - static_cast<size_t>(limit));
        Json records = Json::array();
        for (const auto& r : matched) {
            Json one;
            std::string parseErr;
            if (json::Json::parse(utils::WideToUtf8(FormatExecutionRecord(r)), one, parseErr))
                records.push_back(std::move(one));
        }
        Json out = Json::object();
        out["count"] = static_cast<int>(records.size());
        out["records"] = std::move(records);
        Json content = Json::array();
        Json text = Json::object();
        text["type"] = "text";
        text["text"] = out.dump(2);
        content.push_back(std::move(text));
        Json result = Json::object();
        result["content"] = std::move(content);
        return result;
    }
    // status.get 不走 IPC 数据面（kGetStatus 由 DaemonMain::handleIpcRequest
    // 处理，不在 daemonipc::handleDataRequest 内）：这里本地组装等价状态，
    // 字段与 IPC kStatus 响应保持一致，另附 MCP 自身运行状态（agent 排障用）。
    if (name == "status.get") {
        auto& cm = hl::ConfigManager::instance();
        Json st = Json::object();
        st["running"] = true;   // 能响应本请求即 daemon 存活
        st["clients"] = hl::ipc::IpcServer::instance().clientCount();
        st["monitoring_paused"] = hl::StateManager::instance().monitoringPaused();
        st["rule_count"] = static_cast<int>(cm.snapshot().rules.size());
        // MCP 自身状态（v1.7.0）：外部诊断用，不属于 IPC kStatus 契约字段
        st["mcp_enabled"] = running;
        st["mcp_port"] = hl::mcp::McpServer::instance().port();
        Json content = Json::array();
        Json text = Json::object();
        text["type"] = "text";
        text["text"] = st.dump(2);
        content.push_back(std::move(text));
        Json result = Json::object();
        result["content"] = std::move(content);
        return result;
    }

    // 工具名 → IPC 消息类型映射
    using namespace hl::ipc;
    std::string type;
    if (name == "rule.list") type = msg::kRuleList;
    else if (name == "rule.get") type = msg::kRuleExport;
    else if (name == "rule.create") type = msg::kRuleCreate;
    else if (name == "rule.update") type = msg::kRuleUpdate;
    else if (name == "rule.delete") type = msg::kRuleDelete;
    else if (name == "rule.enable") type = msg::kRuleEnable;
    else if (name == "rule.disable") type = msg::kRuleDisable;
    else if (name == "rule.test") type = msg::kRuleTest;
    else if (name == "rule.dry_run") type = msg::kRuleDryRun;
    else if (name == "rule.diagnose") type = msg::kRuleDiagnose;
    else if (name == "rule.export") type = msg::kRuleExport;   // 与 rule.get 同消息：单规则完整 JSON
    else if (name == "rule.import") type = msg::kRuleImport;
    else if (name == "scene.list") type = msg::kSceneList;
    else if (name == "scene.apply") type = msg::kSceneApply;
    else if (name == "device.list") type = msg::kDeviceList;
    else if (name == "settings.get") type = msg::kSettingsGet;
    else if (name == "settings.update") type = msg::kSettingsUpdate;
    else { callErr = "Unknown tool: " + name; return Json(); }

    // 组 IPC Message 并调用数据面（线程安全：handleDataRequest 的全部业务
    // 都走 ConfigManager 加锁接口，与 UI 会话线程并发无数据竞争）
    Message req;
    req.type = type;
    req.messageId = makeMessageId();
    req.payload = args;
    Message resp;
    bool handled = false;
    try {
        handled = daemonipc::handleDataRequest(req, resp);
    } catch (const std::exception& e) {
        callErr = std::string("handler exception: ") + e.what();
        return Json();
    } catch (...) {
        callErr = "handler exception (unknown)";
        return Json();
    }
    if (!handled) {
        callErr = "daemon data plane did not handle: " + type;
        return Json();
    }
    // 数据面业务错误转 MCP 工具失败。字段约定（IpcProtocol.h）：
    //   makeError → payload["detail"]；个别处理器直接写 payload["error"]；
    //   部分处理器成功路径才带 ok:true，失败时返回 makeError（detail）。
    // 三种形态都检测，避免业务失败被包装成"成功响应"。
    if (resp.payload.contains("error") && resp.payload["error"].isString()) {
        callErr = resp.payload["error"].asString();
        return Json();
    }
    if (resp.payload.contains("detail") && resp.payload["detail"].isString()
        && !resp.payload["detail"].asString().empty()
        && (!resp.payload.contains("ok") || resp.payload["ok"].asBool(false) == false)) {
        callErr = resp.payload["detail"].asString();
        return Json();
    }
    if (resp.payload.contains("ok") && resp.payload["ok"].isBool()
        && resp.payload["ok"].asBool(true) == false) {
        callErr = resp.payload.contains("detail")
            ? resp.payload["detail"].asString("") : "operation failed";
        return Json();
    }
    // err 路径：handleDataRequest 内部把业务错误放进 err 但返回 true 时
    // 已经组好 makeError（payload.error），上面分支覆盖；这里兜底空响应。
    if (resp.type.empty()) {
        callErr = "empty response";
        return Json();
    }

    Json content = Json::array();
    Json text = Json::object();
    text["type"] = "text";
    text["text"] = resp.payload.dump(2);
    content.push_back(std::move(text));
    Json result = Json::object();
    result["content"] = std::move(content);
    return result;
}

// ---------------------------------------------------------------- JSON-RPC 分发

// 处理一条 JSON-RPC 请求（notifications 返回 null Json → 调用方忽略）
Json dispatchRpc(const Json& req) {
    if (!req.isObject() || req["jsonrpc"].asString() != "2.0") {
        return makeRpcError(Json(), -32600, "Invalid Request: jsonrpc must be \"2.0\"");
    }
    const std::string method = req["method"].asString();
    const bool isNotification = req["id"].isNull();
    const Json id = req["id"];

    if (method == "initialize") {
        Json server = Json::object();
        server["name"] = "PlugOrbit";
        // v1.8.3：serverInfo.version 与产品版本号同步（此前硬编码 1.7.0 脱节）
        server["version"] = "1.11.0";
        Json caps = Json::object();
        Json tools = Json::object();
        tools["listChanged"] = false;
        caps["tools"] = std::move(tools);
        Json result = Json::object();
        result["protocolVersion"] = "2025-06-18";
        result["capabilities"] = std::move(caps);
        result["serverInfo"] = std::move(server);
        return makeResult(id, std::move(result));
    }
    if (method == "notifications/initialized") return Json();   // 通知，无响应
    if (method == "ping") {
        Json result = Json::object();
        return makeResult(id, std::move(result));
    }
    if (method == "tools/list") {
        Json result = Json::object();
        result["tools"] = toolsList();
        return makeResult(id, std::move(result));
    }
    if (method == "tools/call") {
        const std::string name = req["params"]["name"].asString();
        const Json& args = req["params"]["arguments"];
        if (name.empty()) return makeRpcError(id, -32602, "params.name must not be empty");
        std::string callErr;
        Json result = callTool(name, args, callErr);
        if (result.isNull()) {
            // 工具级错误按 MCP 契约放 isError: true，而不是 JSON-RPC error
            Json content = Json::array();
            Json text = Json::object();
            text["type"] = "text";
            text["text"] = callErr;
            content.push_back(std::move(text));
            Json er = Json::object();
            er["content"] = std::move(content);
            er["isError"] = true;
            return makeResult(id, std::move(er));
        }
        return makeResult(id, std::move(result));
    }
    if (isNotification) return Json();
    return makeRpcError(id, -32601, "Method not found: " + method);
}

// ---------------------------------------------------------------- HTTP 帮助

// 大小写不敏感查找 HTTP 头值（头名与头块都转小写后查找；位置在原文中同样成立）
std::string headerValue(const std::string& headers, const char* name) {
    std::string nameLower;
    for (const char* p = name; *p; ++p) nameLower.push_back(static_cast<char>(::tolower(*p)));
    std::string lower;
    lower.reserve(headers.size());
    for (char c : headers) lower.push_back(static_cast<char>(::tolower(c)));
    const std::string needle = "\r\n" + nameLower + ":";
    const size_t pos = lower.find(needle);
    if (pos == std::string::npos) return "";
    const size_t valueBegin = pos + needle.size();
    size_t end = headers.find("\r\n", valueBegin);
    if (end == std::string::npos) end = headers.size();
    std::string value = headers.substr(valueBegin, end - valueBegin);
    const size_t b = value.find_first_not_of(" \t");
    const size_t e = value.find_last_not_of(" \t");
    return (b == std::string::npos) ? "" : value.substr(b, e - b + 1);
}

// 发送完整 HTTP 响应；失败/超时返回 false。
bool sendAll(SOCKET fd, const char* data, int len) {
    int off = 0;
    while (off < len) {
        const int n = ::send(fd, data + off, len - off, 0);
        if (n == SOCKET_ERROR) return false;
        off += n;
    }
    return true;
}

bool sendHttp(SOCKET fd, int status, const std::string& contentType,
              const std::string& body) {
    const char* statusText = status == 200 ? "OK"
                           : status == 202 ? "Accepted"
                           : status == 204 ? "No Content"
                           : status == 400 ? "Bad Request"
                           : status == 401 ? "Unauthorized"
                           : status == 403 ? "Forbidden"
                           : status == 404 ? "Not Found"
                           : status == 405 ? "Method Not Allowed"
                           : "Internal Server Error";
    char head[256];
    snprintf(head, sizeof(head),
             "HTTP/1.1 %d %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %d\r\n"
             "Connection: close\r\n"
             "Access-Control-Allow-Origin: *\r\n"
             "Access-Control-Allow-Headers: Content-Type, Authorization, MCP-Session-Id\r\n"
             "\r\n",
             status, statusText, contentType.c_str(), static_cast<int>(body.size()));
    if (!sendAll(fd, head, static_cast<int>(strlen(head)))) return false;
    if (!body.empty() && status != 204) return sendAll(fd, body.data(), static_cast<int>(body.size()));
    return true;
}

constexpr int kRecvTimeoutMs = 5000;    // 单请求读取上限
constexpr int kSendTimeoutMs = 5000;    // 响应发送上限
constexpr int kMaxRequestBody = 4 * 1024 * 1024;   // 与 IPC kMaxMessageBytes 对齐

} // namespace

// ---------------------------------------------------------------- 服务器生命周期

McpServer& McpServer::instance() {
    static McpServer inst;
    return inst;
}

bool McpServer::start(int port, const std::string& token) {
    std::lock_guard<std::mutex> lk(startMutex_);
    // v1.7.0 死锁修复：原实现此处调用 stop()，而 stop() 内部再次锁
    // startMutex_ —— std::mutex 非递归，同线程二次加锁被 MSVC 检测为
    // ERROR_POSSIBLE_DEADLOCK("resource deadlock would occur")。表现为：
    // 首次配置写操作（notifyChanged → 回调 → start）抛异常；监听状态被
    // 破坏（running_=false 但 socket/线程残留）；第二次写操作时
    // listenThread_（仍 joinable）被直接赋值 → std::terminate → daemon
    // 崩溃。修复：start 持锁时走无锁的 stopLocked()。
    if (running_.load()) stopLocked();
    if (port <= 0 || port > 65535) {
        mcpLog("start refused: invalid port");
        return false;
    }

    // Winsock 初始化（进程级一次；WSACleanup 不在 stop 里做 —— daemon 生命周期内常驻）
    static bool wsaReady = false;
    static bool wsaTried = false;
    if (!wsaTried) {
        wsaTried = true;
        WSADATA data{};
        wsaReady = ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
        if (!wsaReady) mcpLog("WSAStartup failed");
        wsaInitialized_ = wsaReady;
    }
    if (!wsaReady) return false;

    SOCKET sock = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) {
        mcpLog("socket() failed");
        return false;
    }
    // 地址复用：热更新重启时旧连接 TIME_WAIT 不阻塞再绑定
    BOOL reuse = TRUE;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    // 只绑定 loopback：MCP 接口不对局域网开放（安全边界 1）
    addr.sin_addr.s_addr = ::htonl(INADDR_LOOPBACK);
    addr.sin_port = ::htons(static_cast<u_short>(port));
    if (::bind(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        char detail[64];
        snprintf(detail, sizeof(detail), "port=%d gle=%d", port, ::WSAGetLastError());
        mcpLog("bind failed", detail);
        ::closesocket(sock);
        return false;
    }
    if (::listen(sock, 4) == SOCKET_ERROR) {
        mcpLog("listen failed");
        ::closesocket(sock);
        return false;
    }

    listenSock_ = sock;
    {
        std::lock_guard<std::mutex> tlk(tokenMutex_);
        token_ = token;
    }
    port_.store(port);
    running_.store(true);
    listenThread_ = std::thread(&McpServer::listenLoop, this);
    char detail[96];
    snprintf(detail, sizeof(detail), "listening on 127.0.0.1:%d auth=%s",
             port, token.empty() ? "none" : "bearer");
    mcpLog("started", detail);
    return true;
}

void McpServer::stop() {
    // 外部入口（配置回调/退出路径）：先取 CAS 闸门，拿到闸门的线程持锁清理，
    // 并发/重复 stop 直接返回。running_ 清零由 stopLocked 统一负责
    //（顺序必须是「停标志 → join → 关 socket」，见 stopLocked 注释）。
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false)) {
        // 未在运行：仍需清理可能残留的 socket
        std::lock_guard<std::mutex> lk(startMutex_);
        if (listenSock_ != INVALID_SOCKET) {
            ::closesocket(listenSock_);
            listenSock_ = INVALID_SOCKET;
        }
        if (listenThread_.joinable()) listenThread_.join();
        return;
    }
    std::lock_guard<std::mutex> lk(startMutex_);
    stopLocked();
}

// 前提：调用方已持有 startMutex_（stop() 与 start() 的共用内部路径）。
// 顺序刻意为「停标志 → join → 关 socket」：Windows 上 closesocket 不会
// 唤醒另一线程阻塞中的 accept()（与 Unix 不同），若先关 socket 再 join，
// 监听线程将永远卡在 accept，join 挂死、端口失联（实测复现）。
// 现在监听线程以 select 轮询 running_，最多 250ms 自行退出，之后才关句柄。
void McpServer::stopLocked() {
    running_.store(false);
    if (listenThread_.joinable()) listenThread_.join();
    if (listenSock_ != INVALID_SOCKET) {
        ::closesocket(listenSock_);
        listenSock_ = INVALID_SOCKET;
    }
    mcpLog("stopped");
}

// ---------------------------------------------------------------- 监听线程

void McpServer::listenLoop() {
    while (running_.load()) {
        // select 轮询等待：250ms 一档，确保 stop() 置 running_=false 后
        // 监听线程能在半秒内自行退出 —— Windows 上 closesocket 无法唤醒
        // 阻塞中的 accept()，纯阻塞 accept 会让 stop 的 join 永久挂死
        //（与 IpcServer 的分步等待同一条冻结教训）。
        fd_set readSet;
        FD_ZERO(&readSet);
        FD_SET(listenSock_, &readSet);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 250 * 1000;
        const int ready = ::select(0, &readSet, nullptr, nullptr, &tv);
        if (!running_.load()) break;          // stop() 已置位：立即退出
        if (ready <= 0) continue;             // 超时或 select 失败：重查 running_
        sockaddr_in client{};
        int clen = sizeof(client);
        SOCKET fd = ::accept(listenSock_, reinterpret_cast<sockaddr*>(&client), &clen);
        if (fd == INVALID_SOCKET) {
            if (!running_.load()) break;   // stop() 关闭监听 socket 导致的退出
            ::Sleep(50);
            continue;
        }
        // 短连接模型（Connection: close）：每连接一线程，MCP 客户端量级极小，
        // 串行 recv→dispatch→send 后立即关闭，无并发状态需要保护。
        std::thread(&McpServer::handleConnection, this, fd).detach();
    }
}

void McpServer::handleConnection(SOCKET fd) {
    // 收发超时：绝不无限阻塞（继承 IPC 冻结教训）
    DWORD tv = kRecvTimeoutMs;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    tv = kSendTimeoutMs;
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));

    // 严格解析 Content-Length：只接受十进制数字且不超过上限。
    // 原实现用 atoi，形如 "100abc" 会被当成 100、"abc" 会被当成 0，
    // 导致请求体被忽略或截断后进入 JSON 解析，报错难以定位。
    auto parseContentLength = [](const std::string& cl, size_t& out) -> bool {
        if (cl.empty()) { out = 0; return true; }
        size_t v = 0;
        for (const char ch : cl) {
            if (ch < '0' || ch > '9') return false;
            if (v > static_cast<size_t>(kMaxRequestBody) / 10) return false;
            v = v * 10 + static_cast<size_t>(ch - '0');
            if (v > static_cast<size_t>(kMaxRequestBody)) return false;
        }
        out = v;
        return true;
    };

    // 读到头块结束（\r\n\r\n）并按 Content-Length 收齐请求体
    std::string buf;
    buf.reserve(4096);
    char chunk[4096];
    size_t headEnd = std::string::npos;
    size_t bodyLen = 0;
    bool hasBodyLen = false;
    while (buf.size() < kMaxRequestBody) {
        const int n = ::recv(fd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        buf.append(chunk, static_cast<size_t>(n));
        headEnd = buf.find("\r\n\r\n");
        if (headEnd != std::string::npos) {
            // 头已完整；按 Content-Length 继续读 body
            const std::string cl = headerValue(buf.substr(0, headEnd), "Content-Length");
            if (!parseContentLength(cl, bodyLen)) {
                sendHttp(fd, 400, "application/json", "{\"error\":\"invalid or oversized Content-Length\"}");
                ::closesocket(fd);
                return;
            }
            hasBodyLen = !cl.empty();
            const size_t have = buf.size() - (headEnd + 4);
            if (have >= bodyLen) break;
        }
    }
    if (headEnd == std::string::npos) {
        ::closesocket(fd);
        return;
    }
    const size_t have = buf.size() - (headEnd + 4);
    if (hasBodyLen && have < bodyLen) {
        // 请求体未收齐（超时/上限截断）必须拒绝，不能拿半截 JSON 去解析。
        sendHttp(fd, 400, "application/json", "{\"error\":\"incomplete body\"}");
        ::closesocket(fd);
        return;
    }
    // 按 Content-Length 截断，避免同一 TCP 包中流水线请求或尾随字节污染 JSON 解析。
    const size_t bodySize = hasBodyLen ? bodyLen : have;

    const std::string headers = buf.substr(0, headEnd);
    std::string body = buf.substr(headEnd + 4, bodySize);

    // CORS 预检：直接放行
    if (buf.compare(0, 5, "OPTIO") == 0) {
        sendHttp(fd, 204, "application/json", "");
        ::closesocket(fd);
        return;
    }

    // 路由：只接受 POST /（MCP streamable HTTP 单端点）
    const size_t sp1 = headers.find(' ');
    const size_t sp2 = headers.find(' ', sp1 + 1);
    const std::string method = sp1 == std::string::npos ? "" : headers.substr(0, sp1);
    const std::string path = (sp1 != std::string::npos && sp2 != std::string::npos)
        ? headers.substr(sp1 + 1, sp2 - sp1 - 1) : "";

    // 鉴权（安全边界 2）：token 非空时要求 Authorization: Bearer <token>。
    // token_ 受 tokenMutex_ 保护（start() 热更新时会并发改写），先拷贝再比较。
    {
        std::string currentToken;
        {
            std::lock_guard<std::mutex> tlk(tokenMutex_);
            currentToken = token_;
        }
        if (!currentToken.empty()) {
            std::string auth = headerValue(headers, "Authorization");
            const std::string expect = "Bearer " + currentToken;
            if (auth != expect) {
                char detail[64];
                snprintf(detail, sizeof(detail), "path=%s", path.c_str());
                mcpLog("auth failed", detail);
                sendHttp(fd, 401, "application/json", "{\"error\":\"unauthorized\"}");
                ::closesocket(fd);
                return;
            }
        }
    }

    if (method != "POST" || (path != "/" && path.rfind("/mcp", 0) != 0)) {
        sendHttp(fd, 405, "application/json", "{\"error\":\"use POST /\"}");
        ::closesocket(fd);
        return;
    }

    // 解析 JSON-RPC
    json::Json req;
    std::string err;
    if (!json::Json::parse(body, req, err)) {
        mcpLog("json parse failed", err.c_str());
        const Json errResp = makeRpcError(Json(), -32700, "Parse error: " + err);
        sendHttp(fd, 400, "application/json", errResp.dump());
        ::closesocket(fd);
        return;
    }

    // 分发（支持批量：数组 = 多请求顺序处理，MCP 2.x 兼容）
    std::string respBody;
    if (req.isArray()) {
        Json results = Json::array();
        for (const auto& one : req.asArray()) {
            Json r;
            try { r = dispatchRpc(one); }
            catch (const std::exception& e) {
                r = makeRpcError(one["id"], -32603, e.what());
            } catch (...) {
                r = makeRpcError(one["id"], -32603, "internal error");
            }
            if (!r.isNull()) results.push_back(std::move(r));
        }
        respBody = results.size() == 1 ? results[0].dump(2) : results.dump(2);
    } else {
        Json r;
        try { r = dispatchRpc(req); }
        catch (const std::exception& e) {
            r = makeRpcError(req["id"], -32603, e.what());
        } catch (...) {
            r = makeRpcError(req["id"], -32603, "internal error");
        }
        if (r.isNull()) {
            // 通知（notifications/initialized）：无响应体
            sendHttp(fd, 204, "application/json", "");
            ::closesocket(fd);
            return;
        }
        respBody = r.dump(2);
    }

    sendHttp(fd, 200, "application/json", respBody);
    ::closesocket(fd);
}

} // namespace mcp
} // namespace hl
