#include "ServiceManager.h"

#include <windows.h>
#include <shellapi.h>
#include <algorithm>

// 旧 SDK 的 winerror.h 可能没有 ERROR_CANCELED（UAC 用户取消）
#ifndef ERROR_CANCELED
#define ERROR_CANCELED 1223L
#endif

namespace hl {
namespace {

constexpr DWORD kStopWaitMs = 8000;    // 停止服务的确认等待上限
constexpr DWORD kStartConfirmMs = 3000; // 启动后的运行状态确认窗口

// SERVICE_STATUS_CURRENT_STATES 映射成 WinServiceInfo.state 的 int
int StateToInt(DWORD dw) {
    switch (dw) {
    case SERVICE_STOPPED: return 1;
    case SERVICE_START_PENDING: return 2;
    case SERVICE_STOP_PENDING: return 3;
    case SERVICE_RUNNING: return 4;
    case SERVICE_CONTINUE_PENDING: return 5;
    case SERVICE_PAUSE_PENDING: return 6;
    case SERVICE_PAUSED: return 7;
    default: return 0;
    }
}

std::wstring ServiceDisplay(const WinServiceInfo& s) {
    return s.displayName.empty() ? s.name : s.displayName + L" (" + s.name + L")";
}

// 提权兜底会把服务名拼进 cmd 命令行（用双引号包裹），必须挡住 cmd 元字符、
// 引号与控制字符，防止配置里的异常服务名破坏命令或注入额外指令。
// 注意：不能简单按 [A-Za-z0-9._-] 白名单拦掉空格 —— 实测本机 327 个服务中
// 「Steam Client Service」「VMware NAT Service」等带空格的服务名很常见，
// 它们在引号内是合法的 SCM 服务名。
bool IsSafeServiceName(const std::wstring& name) {
    if (name.empty() || name.size() > 256) return false;
    for (wchar_t c : name) {
        if (c < L' ' || c == 0x7F) return false;
        switch (c) {
        case L'"': case L'&': case L'|': case L'<': case L'>':
        case L'(': case L')': case L'^': case L'%': case L'!':
        case L'\\': case L'/':
            return false;
        default: break;
        }
    }
    return true;
}

std::wstring StateText(int state) {
    switch (state) {
    case 1: return L"Stopped";
    case 2: return L"Starting";
    case 3: return L"Stopping";
    case 4: return L"Running";
    case 5: return L"Continuing";
    case 6: return L"Pausing";
    case 7: return L"Paused";
    default: return L"Unknown";
    }
}

// 打开指定服务的句柄；openAccess 如 SERVICE_START | SERVICE_QUERY_STATUS。
SC_HANDLE OpenServiceHandle(const std::wstring& name, DWORD openAccess, DWORD& err) {
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) { err = ::GetLastError(); return nullptr; }
    SC_HANDLE svc = ::OpenServiceW(scm, name.c_str(), openAccess);
    err = svc ? ERROR_SUCCESS : ::GetLastError();
    ::CloseServiceHandle(scm);
    return svc;
}

// 在已有服务句柄上等待目标状态（running / stopped），最多 timeoutMs。
// 状态一旦不再是 pending（无论到达目标还是变成别的）就立即返回，
// 避免服务启动后立即崩溃还被报成「启动成功」。
bool WaitForState(SC_HANDLE svc, bool start, DWORD timeoutMs, SERVICE_STATUS& st) {
    const DWORD target = start ? SERVICE_RUNNING : SERVICE_STOPPED;
    const DWORD pending = start ? SERVICE_START_PENDING : SERVICE_STOP_PENDING;
    const DWORD deadline = ::GetTickCount() + timeoutMs;
    for (;;) {
        if (!::QueryServiceStatus(svc, &st)) return false;
        if (st.dwCurrentState == target || st.dwCurrentState != pending) return true;
        if (::GetTickCount() >= deadline) return true;
        ::Sleep(200);
    }
}

// 无提权尝试启动。返回 true=已处理（不需提权）；false=尝试提权（denied 置位）或业务失败。
bool TryStartDirect(const std::wstring& name, ServiceControlOutcome& out, bool& denied) {
    DWORD err = 0;
    SC_HANDLE svc = OpenServiceHandle(name, SERVICE_START | SERVICE_QUERY_STATUS, err);
    if (!svc) {
        denied = (err == ERROR_ACCESS_DENIED);
        out.detail = L"Failed to open service (error " + std::to_wstring(err) + L")";
        return false;
    }
    BOOL ok = ::StartServiceW(svc, 0, nullptr);
    if (!ok) err = ::GetLastError();
    if (ok) {
        // 启动指令送达后做短窗口确认：StartServiceW 成功不代表服务真的就绪，
        // 依赖缺失时服务可能立刻退出；规则日志必须反映真实结果。
        SERVICE_STATUS st{};
        if (WaitForState(svc, true, kStartConfirmMs, st)) {
            if (st.dwCurrentState == SERVICE_RUNNING) {
                out.success = true; out.detail = L"Service started";
            } else if (st.dwCurrentState == SERVICE_START_PENDING) {
                out.success = true; out.detail = L"Start command sent; waiting for service to be ready";
            } else {
                out.success = false;
                out.detail = L"Service entered " + StateText(StateToInt(st.dwCurrentState)) + L" state";
            }
        } else {
            out.success = true; out.detail = L"Start command sent";
        }
        ::CloseServiceHandle(svc);
        return true;
    }
    ::CloseServiceHandle(svc);
    if (err == ERROR_SERVICE_ALREADY_RUNNING) {
        out.success = true; out.detail = L"Service already running"; return true;
    }
    denied = (err == ERROR_ACCESS_DENIED);
    if (!denied) {
        if (err == ERROR_SERVICE_DISABLED) out.detail = L"Service is disabled; cannot start";
        else out.detail = L"Start failed (error " + std::to_wstring(err) + L")";
    }
    return false;
}

// 无提权尝试停止（含停止等待）。语义同上。
bool TryStopDirect(const std::wstring& name, ServiceControlOutcome& out, bool& denied) {
    DWORD err = 0;
    SC_HANDLE svc = OpenServiceHandle(name, SERVICE_STOP | SERVICE_QUERY_STATUS, err);
    if (!svc) {
        denied = (err == ERROR_ACCESS_DENIED);
        out.detail = L"Failed to open service (error " + std::to_wstring(err) + L")";
        return false;
    }
    SERVICE_STATUS st{};
    if (!::QueryServiceStatus(svc, &st)) {
        err = ::GetLastError();
        ::CloseServiceHandle(svc);
        out.detail = L"Failed to query service state (error " + std::to_wstring(err) + L")";
        return false;
    }
    if (st.dwCurrentState == SERVICE_STOPPED) {
        ::CloseServiceHandle(svc);
        out.success = true; out.detail = L"Service not running"; return true;
    }
    // 已在停止中：再发 SERVICE_CONTROL_STOP 会报 1061（无法接受控制），
    // 直接等待其到 STOPPED 即可。
    if (st.dwCurrentState == SERVICE_STOP_PENDING) {
        const bool done = WaitForState(svc, false, kStopWaitMs, st);
        ::CloseServiceHandle(svc);
        if (done && st.dwCurrentState == SERVICE_STOPPED) {
            out.success = true; out.detail = L"Service stopped";
        } else {
            out.success = true; out.detail = L"Stop command sent; waiting for service to exit";
        }
        return true;
    }
    if (!(st.dwControlsAccepted & SERVICE_ACCEPT_STOP)) {
        ::CloseServiceHandle(svc);
        out.detail = L"Service does not accept stop requests"; return false;
    }
    BOOL ok = ::ControlService(svc, SERVICE_CONTROL_STOP, &st);
    if (!ok) err = ::GetLastError();
    if (ok) {
        if (WaitForState(svc, false, kStopWaitMs, st) &&
            st.dwCurrentState == SERVICE_STOPPED) {
            ::CloseServiceHandle(svc);
            out.success = true; out.detail = L"Service stopped"; return true;
        }
        ::CloseServiceHandle(svc);
        // 指令已送达但等待超时：按已发起处理（停止通常只是慢，不是失败）
        out.success = true; out.detail = L"Stop command sent; waiting for service to exit"; return true;
    }
    ::CloseServiceHandle(svc);
    denied = (err == ERROR_ACCESS_DENIED);
    if (!denied) out.detail = L"Stop failed (error " + std::to_wstring(err) + L")";
    return false;
}

// 无提权尝试；denied 置位表示需要提权兜底。
bool TryDirect(const std::wstring& name, bool start, ServiceControlOutcome& out, bool& denied) {
    return start ? TryStartDirect(name, out, denied) : TryStopDirect(name, out, denied);
}

// 经 UAC 提权执行 sc.exe 的单条指令（params 为完整参数串）。
// userCancelled 区分「用户拒绝授权」。
bool RunScElevatedParams(const std::wstring& params, ServiceControlOutcome& out,
                         bool& userCancelled) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";               // 触发 UAC
    sei.lpFile = L"sc.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!::ShellExecuteExW(&sei)) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_CANCELED) {
            userCancelled = true;
            out.detail = L"User cancelled admin consent";
        } else if (err == ERROR_ACCESS_DENIED) {
            // 标准用户且无可用管理员凭据时，runas 直接返回 5，根本不会弹 UAC
            out.detail = L"Current account is not admin and no admin credentials available; cannot elevate";
        } else {
            out.detail = L"Elevation launch failed (error " + std::to_wstring(err) + L")";
        }
        return false;
    }
    // 等 sc.exe 结束并取退出码
    if (sei.hProcess) {
        const DWORD wait = ::WaitForSingleObject(sei.hProcess, 20000);
        DWORD code = 0;
        if (wait == WAIT_TIMEOUT) {
            ::TerminateProcess(sei.hProcess, 1);
            ::CloseHandle(sei.hProcess);
            out.detail = L"Elevation timed out (sc.exe did not exit within 20 s)";
            return false;
        }
        ::GetExitCodeProcess(sei.hProcess, &code);
        ::CloseHandle(sei.hProcess);
        if (code != 0) {
            out.detail = L"sc.exe exit code " + std::to_wstring(code) +
                         L" (service may not exist or is disabled)";
            return false;
        }
    }
    out.usedElevation = true;
    return true;
}

// 经 UAC 提权执行 sc.exe 单条指令（verb + 引号包裹的服务名）。
bool RunScElevated(const std::wstring& verb, const std::wstring& name,
                   ServiceControlOutcome& out, bool& userCancelled) {
    // 参数里出现引号的概率极低，但要防命令注入式破损：剥掉引号
    std::wstring safe = name;
    safe.erase(std::remove(safe.begin(), safe.end(), L'"'), safe.end());
    return RunScElevatedParams(verb + L" \"" + safe + L"\"", out, userCancelled);
}

// 提权后确认最终状态（启动→RUNNING，停止→STOPPED），带短暂等待。
// 结果文案必须与 success 一致：未达目标状态时不能再写「指令已送达」这类成功语气。
void ConfirmFinalState(const std::wstring& name, bool start, ServiceControlOutcome& out) {
    const DWORD deadline = ::GetTickCount() +
        (start ? kStartConfirmMs : kStopWaitMs);
    for (;;) {
        const int st = ServiceManager::QueryState(name);
        if (st == (start ? 4 : 1)) {
            out.success = true;
            out.detail = start ? L"Service started" : L"Service stopped";
            return;
        }
        if (::GetTickCount() >= deadline) {
            if (start ? st == 2 : st == 3) {
                out.success = true;
                out.detail = start ? L"Start command sent; waiting for service to be ready"
                                   : L"Stop command sent; waiting for service to exit";
            } else if (st > 0) {
                out.success = false;
    out.detail = L"Service did not reach " + std::wstring(start ? L"start" : L"stop") +
                 L" target (current: " + StateText(st) + L")";
            } else {
                out.success = false;
                out.detail = L"Cannot confirm service state";
            }
            return;
        }
        ::Sleep(250);
    }
}

} // namespace

int ServiceManager::QueryState(const std::wstring& name) {
    DWORD err = 0;
    SC_HANDLE svc = OpenServiceHandle(name, SERVICE_QUERY_STATUS, err);
    if (!svc) return -1;
    SERVICE_STATUS st{};
    const bool ok = ::QueryServiceStatus(svc, &st) != FALSE;
    ::CloseServiceHandle(svc);
    return ok ? StateToInt(st.dwCurrentState) : -1;
}

std::vector<WinServiceInfo> ServiceManager::ListServices() {
    std::vector<WinServiceInfo> out;
    SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_ENUMERATE_SERVICE);
    if (!scm) return out;

    // 先探缓冲区大小，再一次性取全量（SERVICE_WIN32 = 排除驱动）
    DWORD bytesNeeded = 0, count = 0, resume = 0;
    ::EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                            nullptr, 0, &bytesNeeded, &count, &resume, nullptr);
    std::vector<BYTE> buf(bytesNeeded > 0 ? bytesNeeded : 1);
    if (!::EnumServicesStatusExW(scm, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                 buf.data(), static_cast<DWORD>(buf.size()),
                                 &bytesNeeded, &count, &resume, nullptr)) {
        ::CloseServiceHandle(scm);
        return out;
    }
    auto* items = reinterpret_cast<ENUM_SERVICE_STATUS_PROCESSW*>(buf.data());
    out.reserve(count);
    for (DWORD i = 0; i < count; ++i) {
        WinServiceInfo info;
        info.name = items[i].lpServiceName;
        info.displayName = items[i].lpDisplayName;
        info.state = StateToInt(items[i].ServiceStatusProcess.dwCurrentState);
        // 启动类型需要 QueryServiceConfig（无需管理员）
        DWORD err = 0;
        SC_HANDLE svc = OpenServiceHandle(info.name, SERVICE_QUERY_CONFIG, err);
        if (svc) {
            BYTE cfgBuf[4096];
            DWORD needed = 0;
            if (::QueryServiceConfigW(svc, reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cfgBuf),
                                      sizeof(cfgBuf), &needed)) {
                info.startType = static_cast<int>(
                    reinterpret_cast<QUERY_SERVICE_CONFIGW*>(cfgBuf)->dwStartType);
            }
            ::CloseServiceHandle(svc);
        }
        out.push_back(std::move(info));
    }
    ::CloseServiceHandle(scm);
    return out;
}

ServiceControlOutcome ServiceManager::Control(const std::wstring& name, bool start) {
    ServiceControlOutcome out;
    if (!IsSafeServiceName(name)) {
        out.detail = L"Invalid service name (contains quotes or command metacharacters)";
        return out;
    }
    bool denied = false;
    if (TryDirect(name, start, out, denied)) return out;
    if (!denied) return out;    // 业务性失败（禁用/不支持停止等），不提权

    // 提权兜底：单次 UAC
    bool cancelled = false;
    if (RunScElevated(start ? L"start" : L"stop", name, out, cancelled)) {
        ConfirmFinalState(name, start, out);
    }
    return out;
}

std::vector<ServiceControlOutcome> ServiceManager::ControlBatch(
    const std::vector<std::pair<std::wstring, bool>>& actions) {
    std::vector<ServiceControlOutcome> results;
    results.reserve(actions.size());

    // 第一轮：无提权直连；不合法服务名直接业务失败，绝不进入提权命令行
    std::vector<size_t> deniedIdx;
    for (size_t i = 0; i < actions.size(); ++i) {
        ServiceControlOutcome out;
        if (!IsSafeServiceName(actions[i].first)) {
            out.detail = L"Invalid service name (contains quotes or command metacharacters)";
            results.push_back(std::move(out));
            continue;
        }
        bool denied = false;
        TryDirect(actions[i].first, actions[i].second, out, denied);
        if (denied) deniedIdx.push_back(i);
        results.push_back(std::move(out));
    }
    if (deniedIdx.empty()) return results;

    // 第二轮：所有被拒动作合并成一次 UAC（cmd 串联 sc.exe）。
    // 经过上面的白名单校验，这里的服务名不含任何 cmd 元字符。
    std::wstring chain;
    for (size_t idx : deniedIdx) {
        if (!chain.empty()) chain += L" & ";
        chain += L"sc.exe " + std::wstring(actions[idx].second ? L"start \"" : L"stop \"")
               + actions[idx].first + L"\"";
    }
    const std::wstring params = L"/c \"" + chain + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = params.c_str();
    sei.nShow = SW_HIDE;
    if (!::ShellExecuteExW(&sei)) {
        const DWORD err = ::GetLastError();
        const std::wstring reason = err == ERROR_CANCELED
            ? L"User cancelled admin consent"
            : err == ERROR_ACCESS_DENIED
                ? L"Current account is not admin and no admin credentials available; cannot elevate"
                : L"Elevation launch failed (error " + std::to_wstring(err) + L")";
        for (size_t idx : deniedIdx) {
            results[idx].detail = reason;
            // 授权被取消 / 启动失败：并没有真正提权执行，不得虚报 elevated
            results[idx].usedElevation = false;
        }
        return results;
    }
    if (sei.hProcess) {
        ::WaitForSingleObject(sei.hProcess, 60000);   // 多服务停止可能较慢
        ::CloseHandle(sei.hProcess);
    }
    // 提权执行后逐个确认真实状态（cmd 链拿不到单条退出码）
    for (size_t idx : deniedIdx) {
        results[idx].usedElevation = true;
        ConfirmFinalState(actions[idx].first, actions[idx].second, results[idx]);
    }
    return results;
}

// ---------------------------------------------------------------- 启动类型 / 等待状态

// 启动类型枚举 -> 人类可读文本（与 UI 下拉项一致）。
static std::wstring StartTypeText(ServiceStartType t) {
    switch (t) {
    case ServiceStartType::Auto: return L"Automatic";
    case ServiceStartType::Manual: return L"Manual";
    case ServiceStartType::Disabled: return L"Disabled";
    }
    return L"Unknown";
}

// 启动类型枚举 -> sc.exe config 的 start= 取值。
// 注意 sc.exe 用 demand 表示「手动」（与 SERVICE_DEMAND_START 对应），
// 直接传 manual 会被 sc 拒绝。
static const wchar_t* StartTypeScValue(ServiceStartType t) {
    switch (t) {
    case ServiceStartType::Auto: return L"auto";
    case ServiceStartType::Manual: return L"demand";
    case ServiceStartType::Disabled: return L"disabled";
    }
    return L"demand";
}

ServiceControlOutcome ServiceManager::SetStartType(const std::wstring& name, ServiceStartType type) {
    ServiceControlOutcome out;
    if (name.empty()) {
        out.detail = L"Service name is empty";
        return out;
    }
    if (!IsSafeServiceName(name)) {
        out.detail = L"Invalid service name";
        return out;
    }

    // 1) 先无提权直连：ChangeServiceConfigW 需 SERVICE_CHANGE_CONFIG。
    {
        DWORD err = 0;
        SC_HANDLE svc = OpenServiceHandle(name, SERVICE_CHANGE_CONFIG | SERVICE_QUERY_CONFIG, err);
        if (svc) {
            const BOOL ok = ::ChangeServiceConfigW(
                svc, SERVICE_NO_CHANGE, SERVICE_NO_CHANGE,
                static_cast<DWORD>(static_cast<int>(type)),
                nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
            const DWORD e = ok ? ERROR_SUCCESS : ::GetLastError();
            ::CloseServiceHandle(svc);
            if (ok) {
                out.success = true;
                out.detail = L"Start type set to " + StartTypeText(type);
                return out;
            }
            if (e != ERROR_ACCESS_DENIED) {
                out.detail = L"Failed to change start type (error " + std::to_wstring(e) + L")";
                return out;
            }
            // ACCESS_DENIED → 走 UAC 兜底
        } else if (err != ERROR_ACCESS_DENIED) {
            out.detail = L"Failed to open service (error " + std::to_wstring(err) + L")";
            return out;
        }
    }

    // 2) UAC 兜底：sc.exe config "<name>" start= <value>
    bool userCancelled = false;
    std::wstring safe = name;
    safe.erase(std::remove(safe.begin(), safe.end(), L'"'), safe.end());
    const std::wstring params = L"config \"" + safe + L"\" start= " + StartTypeScValue(type);
    if (!RunScElevatedParams(params, out, userCancelled)) {
        return out;
    }
    // 提权执行成功 ≠ 配置生效：用 QueryServiceConfig 复核实际启动类型。
    DWORD err = 0;
    SC_HANDLE svc = OpenServiceHandle(name, SERVICE_QUERY_CONFIG, err);
    if (svc) {
        BYTE buf[4096];
        DWORD need = 0;
        if (::QueryServiceConfigW(svc, reinterpret_cast<LPQUERY_SERVICE_CONFIGW>(buf), sizeof(buf), &need)) {
            auto* cfg = reinterpret_cast<QUERY_SERVICE_CONFIGW*>(buf);
            if (cfg->dwStartType != static_cast<DWORD>(static_cast<int>(type))) {
                out.success = false;
                out.detail = L"Start type change did not take effect (current: " +
                             std::to_wstring(static_cast<int>(cfg->dwStartType)) + L")";
                return out;
            }
        }
        ::CloseServiceHandle(svc);
    }
    out.success = true;
    out.detail = L"Start type set to " + StartTypeText(type);
    return out;
}

ServiceWaitOutcome ServiceManager::WaitForTargetState(const std::wstring& name, int targetState,
                                                       DWORD timeoutMs) {
    ServiceWaitOutcome out;
    if (name.empty()) {
        out.detail = L"Service name is empty";
        return out;
    }
    if (targetState != 1 && targetState != 4) {
        out.detail = L"Unsupported target service state";
        return out;
    }
    DWORD err = 0;
    SC_HANDLE svc = OpenServiceHandle(name, SERVICE_QUERY_STATUS, err);
    if (!svc) {
        out.finalState = -1;
        out.detail = L"Failed to open service (error " + std::to_wstring(err) + L")";
        return out;
    }
    const DWORD deadline = (timeoutMs == 0) ? 0 : (::GetTickCount() + timeoutMs);
    for (;;) {
        SERVICE_STATUS st{};
        if (!::QueryServiceStatus(svc, &st)) {
            out.finalState = -1;
            out.detail = L"Failed to query service state";
            break;
        }
        out.finalState = StateToInt(st.dwCurrentState);
        if (out.finalState == targetState) {
            out.reached = true;
            out.detail = L"Service reached " + StateText(targetState) + L" state";
            break;
        }
        // 不再处于 pending 说明状态已经定型（不会再变成目标态），提前结束。
        const int pending = (targetState == 4) ? 2 : 3;
        if (out.finalState != pending) {
            out.detail = L"Service settled in " + StateText(out.finalState) + L" state";
            break;
        }
        if (timeoutMs != 0 && ::GetTickCount() >= deadline) {
            out.timedOut = true;
            out.detail = L"Timed out waiting for service state (current: " +
                         StateText(out.finalState) + L")";
            break;
        }
        ::Sleep(200);
    }
    ::CloseServiceHandle(svc);
    return out;
}

} // namespace hl
