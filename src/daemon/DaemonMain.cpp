// PlugOrbit - Daemon 入口
// 后台托盘服务：承载硬件监控 / 规则引擎 / 进程管理 / 配置，不创建任何用户界面。
// 通过 IPC 命名管道（见 src/ipc/IpcProtocol.h v1）向 UI 主程序提供数据；
// 托盘菜单「打开主界面」可唤起同目录下的 WinUI 3 主程序（PlugOrbit.exe）。
#include "TrayIcon.h"
#include "ipc/IpcServer.h"
#include "IpcDataHandlers.h"
#include "McpServer.h"

#include "ConfigManager.h"
#include "Logger.h"
#include "ExecutionHistory.h"
#include "StartupManager.h"
#include "DeviceMonitor.h"
#include "EventDispatcher.h"
#include "RuleEngine.h"
#include "Debouncer.h"
#include "StateManager.h"
#include "DeviceRegistry.h"
#include "ProcessDetector.h"
#include "ServiceManager.h"
#include "SourceNeeds.h"
#include "UiSettings.h"
#include "Utils.h"

#include <windows.h>
#include <wtsapi32.h>
#include <shellapi.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <fstream>
#include <filesystem>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace {

// 托盘菜单命令 ID（与 TrayIcon.cpp 内部枚举一致）
enum { IDM_SHOW = 1, IDM_PAUSE, IDM_DEVICE_STATUS, IDM_EXIT };

// 蓝牙状态周期校验定时器：WM_DEVICECHANGE 对蓝牙设备经常漏报/不报，
// 低频用 BluetoothGetDeviceInfo 主动确认真实连接状态（开销极低）。
// 存储设备校验搭同一班车（广播漏报/睡眠唤醒后的状态重新同步）。
constexpr UINT_PTR kBluetoothVerifyTimerId = 0x484C;   // 'HL'
constexpr UINT kBluetoothVerifyIntervalMs = 15000;

// 网络状态轮询定时器：网卡插拔 / Wi-Fi 关联切换大多不发设备广播，
// 3 秒一轮差分（含 SSID 防抖确认窗口，见 NetworkMonitor）。
constexpr UINT_PTR kNetworkPollTimerId = 0x484E;       // 'HL'+1
constexpr UINT kNetworkPollIntervalMs = 3000;

// 音频端点轮询定时器（v1.8.2.1 拆分）：端点插拔有 MMDevice 广播兜底且变化极低频，
// 5 秒一轮差分足够（原与网络同车 3 秒，COM 公寓初始化/反初始化每轮一对，
// 拆出来既降频又不拖慢网络轮询的主线程消息处理）。
constexpr UINT_PTR kAudioPollTimerId = 0x4851;         // 'HL'+4
constexpr UINT kAudioPollIntervalMs = 5000;

// USB/PnP 状态兜底轮询：WM_DEVICECHANGE 是到达/移除的主通道，但部分
// 场景（集线器、快速插拔、休眠唤醒）会漏报。10 秒一轮差分枚举，
// 枚举结果与注册表快照不一致时补发到达/移除事件，保证最终一致。
constexpr UINT_PTR kUsbPnpVerifyTimerId = 0x484F;      // 'HL'+2
constexpr UINT kUsbPnpVerifyIntervalMs = 10000;

// 事件源轮询（v3）：进程集合 / 前台窗口 / 当前时间 → RuleEngine 事件源上下文。
// 1 秒一轮：定时条件按分钟匹配，秒级轮询保证分钟边沿在 1 秒内被识别。
constexpr UINT_PTR kSourcePollTimerId = 0x4850;        // 'HL'+3
constexpr UINT kSourcePollIntervalMs = 1000;
// v1.8.2.1 自适应降频：连续多轮无差异时放宽轮询间隔（CPU/内存优化第 16 轮）。
// 采集贵（进程快照实测 ~7.5ms/次）而大多数时间什么都没变：
//   · 活跃期（有差异或配置有进程/窗口/服务条件且近 3 轮内出现过差异）保持 1s；
//   · 稳定期（连续 10 轮无差异）放宽到 3s；
//   · 空配置（无任何事件源条件）放宽到 5s —— 只剩时间戳刷新，分钟边沿
//     识别仍 <5s，时间窗/定时条件粒度是分钟，不受影响。
constexpr UINT kSourcePollIdleMs = 3000;      // 稳定期间隔
constexpr UINT kSourcePollEmptyMs = 5000;     // 空配置间隔
constexpr int kSourceStableRounds = 10;       // 连续无差异轮数阈值
int g_sourceStableRounds = 0;                 // 连续无差异计数（主线程专用）

HWND g_msgWnd = nullptr;      // 仅消息窗口：承载设备通知与托盘回调
hl::TrayIcon g_tray;
bool g_exiting = false;
// 卸载退出：跳过 shutdownDaemon 的 ConfigManager::save，避免清理后的配置被写回。
bool g_skipSaveOnExit = false;
// 关机拦截（见 WM_QUERYENDSESSION）：只创建一次，shutdownDaemon 里销毁。
bool g_shutdownBlocked = false;
std::wstring g_shutdownReason;

// 把监控暂停状态同步到托盘图标：IPC 会话线程上调用，需 PostMessage 回主线程
// 由 daemonWndProc 在 WM_APP+2 里真正执行 g_tray.setState（NOTIFYICON 必须主线程）。
constexpr UINT kMsgTrayPaused = WM_APP + 2;
void postTrayPaused(bool paused) {
    if (!g_msgWnd) return;
    PostMessageW(g_msgWnd, kMsgTrayPaused, paused ? 1 : 0, 0);
}

// ---------------------------------------------------------------- 唤起主程序

// 托盘链路的诊断痕迹：无论日志开关如何，都写一份到 exe 同级 logs\tray-trace.log。
// 理由：托盘点击失败对用户完全静默（没有提示、没有异常），
// 若诊断也依赖可能被关闭的日志开关，就永远查不出原因。
static void writeLaunchTrace(const std::wstring& text) {
    const std::wstring path = hl::uiprefs::diagPath(L"tray-trace.log");
    std::ofstream ofs(std::filesystem::path(path), std::ios::binary | std::ios::app);
    if (!ofs) return;
    // 时间戳便于对照用户操作时刻
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char ts[64]{};
    snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d.%03d ",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    ofs << ts;
    // 转 UTF-8 落盘，避免宽字符在文本编辑器里显示为乱码
    std::string utf8;
    {
        const int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (len > 1) {
            utf8.resize(static_cast<size_t>(len - 1));
            WideCharToMultiByte(CP_UTF8, 0, text.c_str(), -1, utf8.data(), len, nullptr, nullptr);
        }
    }
    ofs << utf8 << "\n";
}

// 启动同目录下的 WinUI 3 主程序。返回是否成功发起。
//
// 为什么不用裸 CreateProcess：实测 CreateProcess 在本机某些上下文下子进程拿到
// 0x00000005 (ERROR_ACCESS_DENIED) 立刻退出——WinUI 3 初始化需要桌面交互权限，
// 若父进程处在受限上下文（服务/Job Object/无桌面访问），CreateProcess 直启会被拒。
// 走 explorer.exe 中转是绕开该限制的标准做法：由桌面 shell 亲自创建窗口进程，
// 权限与用户正常双击完全一致（这也是很多托盘应用唤起主界面的通用手段）。
bool launchUi() {
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir(exe);
    size_t slash = dir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) dir.resize(slash + 1);
    const std::wstring uiPath = dir + L"PlugOrbit.exe";
    writeLaunchTrace(L"launchUi enter, uiPath=" + uiPath);

    // ShellExecuteExW 会把本进程的环境块原样继承给新 UI。若 daemon 是被
    // 隔离验收脚本带着 HL_CONFIG_DIR / HL_IPC_PIPE 等测试变量拉起的，
    // 用户随后双击托盘开出的 UI 会连上测试管道、读写临时配置目录——
    // 表现为「开了多个实例/数据对不上」。这里显式清掉全部 HL_* 测试变量，
    // 保证 daemon 拉起的 UI 一定是生产环境（daemon 自身启动时再读这些变量）。
    for (const wchar_t* var : { L"HL_CONFIG_DIR", L"HL_IPC_PIPE", L"HL_UI_PAGE",
                                L"HL_UI_TAB", L"HL_UI_ADV", L"HL_UI_MATCHKIND",
                                L"HL_UI_CHAINNEW", L"HL_UI_TOAST", L"HL_NO_AUMID",
                                L"HL_NO_PAUSE", L"HL_NO_SINGLEINSTANCE" }) {
        SetEnvironmentVariableW(var, nullptr);
    }

    if (!std::filesystem::exists(uiPath)) {
        writeLaunchTrace(L"launchUi FAIL: exe not found");
        hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                   L"Main UI executable not found: " + uiPath, L"");
        return false;
    }

    // 方案 A：ShellExecuteW（最通用；父窗口传 nullptr，不能用 HWND_MESSAGE 窗口）
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = uiPath.c_str();
    sei.lpDirectory = dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    const BOOL shellOk = ShellExecuteExW(&sei);
    const DWORD shellErr = shellOk ? 0 : GetLastError();
    writeLaunchTrace(std::wstring(L"launchUi ShellExecuteEx ") + (shellOk ? L"OK" : L"FAILED")
                     + L" err=" + std::to_wstring(shellErr));

    HANDLE hProc = shellOk ? sei.hProcess : nullptr;

    // ShellExecuteEx 返回 TRUE 只表示“shell 接受了请求”，并不保证进程真的起来了。
    // 实测见过返回 OK err=0 却从头到尾没有任何 PlugOrbit.exe 出现的情况：
    // 没有进程、没有崩溃记录、没有日志。所以必须把 hProcess 对应的 PID 记下来，
    // 否则「shell 没起进程」和「进程起来立刻死了」在证据上完全无法区分。
    if (hProc) {
        DWORD childPid = GetProcessId(hProc);
        writeLaunchTrace(L"launchUi shell returned hProcess pid=" + std::to_wstring(childPid));
    } else {
        writeLaunchTrace(L"launchUi shell returned NULL hProcess");
    }

    // 方案 B（回退）：ShellExecute 失败时经 explorer.exe 中转，绕开父进程受限上下文
    if (!hProc) {
        const std::wstring cmd = L"explorer.exe \"" + uiPath + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, const_cast<LPWSTR>(cmd.c_str()), nullptr, nullptr,
                           FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
            writeLaunchTrace(L"launchUi explorer-relay spawned pid=" + std::to_wstring(pi.dwProcessId));
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return true;
        }
        const DWORD e2 = GetLastError();
        writeLaunchTrace(L"launchUi explorer-relay FAILED err=" + std::to_wstring(e2));
        hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                   L"Failed to launch main UI, shell=" + std::to_wstring(shellErr)
                                   + L" relay=" + std::to_wstring(e2), L"");
        return false;
    }

    // 注意：这里绝不能再 WaitForSingleObject 等待子进程退出。
    // UI 正常运行时该等待会占满整整 3 秒，把 daemon 的消息循环一起堵住，
    // 结果就是「点一次托盘要等好几秒才有反应」、连点更是排队堆积。
    // 启动是否成功已由 ShellExecuteEx 的返回值 + 排队本身判定；
    // 若需要观察子进程死因（0xC0000135 缺 DLL / 0xC0000142 初始化失败 /
    // 0x5 访问被拒），用独立的诊断脚本按需取样，不要写进消息处理路径。
    CloseHandle(hProc);
    writeLaunchTrace(L"launchUi dispatched OK");
    return true;
}

// ---------------------------------------------------------------- 事件源快照（v3）

// 事件源采集需求缓存（第 6 轮 A：daemon CPU/内存优化）。
//
// 早期实现每秒无条件做：进程全量快照（Toolhelp32 + 逐进程 OpenProcess 取路径，
// 实测约 7.5 ms/次）+ 整份配置深拷贝 + 为每个进程分配小写化字符串。
// 实测 daemon 空闲 30 s 消耗 CPU 0.50 s（1.665% 单核，其中 78% 在内核态），
// 其中绝大部分来自「配置里根本没用到」的采集。
//
// 现在改为：配置变更时算一次「需要采集什么」，轮询时只采用到的部分。
// 需求用原子指针保存（写入方在配置热重载回调里，读取方是主线程定时器）。
namespace {
std::shared_ptr<const hl::SourceNeeds> g_sourceNeeds =
    std::make_shared<const hl::SourceNeeds>();
std::mutex g_sourceNeedsMutex;

// 重算采集需求（配置变更时调用）。
void refreshSourceNeeds() {
    const hl::Config cfg = hl::ConfigManager::instance().snapshot();
    auto needs = std::make_shared<const hl::SourceNeeds>(hl::ComputeSourceNeeds(cfg));
    std::lock_guard<std::mutex> lk(g_sourceNeedsMutex);
    g_sourceNeeds = std::move(needs);
}

// 取当前采集需求（轮询时调用）。
std::shared_ptr<const hl::SourceNeeds> currentSourceNeeds() {
    std::lock_guard<std::mutex> lk(g_sourceNeedsMutex);
    return g_sourceNeeds;
}
} // namespace

// 采集事件源上下文：进程集合（Toolhelp32 快照，仅保留名称与路径，转小写以便大小写
// 不敏感匹配）、前台窗口（GetForegroundWindow 的标题与类名）、当前时间。
// 每秒一轮；调用方（RuleEngine::updateSourceContext）会做差异比较，无变化不重求值。
// 只取需要的数据：不枚举全部窗口（只关心前台窗口），不读取进程完整命令行。
//
// 第 6 轮 A：按 needs 决定采什么 —— 没有进程条件就不做进程快照（省掉最贵的一步），
// 没有窗口/电源/会话条件就不查对应系统状态。
static hl::SourceContext collectSourceContext() {
    hl::SourceContext ctx;
    ctx.now = std::time(nullptr);

    const auto needs = currentSourceNeeds();

    // 进程：仅当存在进程事件源条件时才采集。
    // v1.8.2.1：路径按需采集——仅当条件 pattern 是路径形态（含 \\ 或 /）或 Regex
    // 模式时才逐进程 OpenProcess+QueryFullProcessImageName（241 进程实测 ~7.5ms/
    // 次）；纯名称 pattern 用 Toolhelp 自带的 szExeFile 匹配即可，零额外系统调用。
    if (needs->processes) {
        // v1.8.2.1 进程采集节拍：进程快照是事件源轮询里最贵的一项（241 进程
        // Toolhelp 快照 ~3-5ms）。窗口/时间每秒变化值得 1s 轮询；进程列表本身
        // 慢变，1s 与 3s 的判定延迟差异对带防抖的进程条件无感知。节拍未到时
        // 复用上一份快照（引擎差异比较判「无变化」，不触发无谓求值；
        // 不能传空列表——会被误判为「所有进程已退出」触发 not_running 条件）。
        constexpr int kProcessPollEveryNRounds = 3;   // 1s 轮询下 = 3s 节拍
        // v1.8.3 内存优化：快照本体持有为 shared_ptr<const>，节拍未到时直接
        // 复用同一份（零拷贝）。旧实现每轮 ctx.processes = g_lastProcesses
        // 深拷贝 241×2 个 wstring；现在拷贝 SourceContext 只拷一个 shared_ptr。
        static std::shared_ptr<const std::vector<hl::ProcessEntry>> g_lastProcesses;
        static int g_processRound = 0;
        const bool beat = (g_processRound++ % kProcessPollEveryNRounds) == 0;
        if (beat || !g_lastProcesses) {
            std::vector<hl::ProcessEntry> procs;
            if (beat) {
                const bool withPaths = needs->processNeedsPath;
                const auto raw = hl::ProcessDetector::snapshotLight(withPaths);
                procs.reserve(raw.size());
                for (auto& p : raw) {
                    hl::ProcessEntry e;
                    e.name = hl::utils::ToLower(p.processName);
                    e.path = hl::utils::ToLower(p.executablePath);
                    procs.push_back(std::move(e));
                }
            }
            g_lastProcesses = std::make_shared<const std::vector<hl::ProcessEntry>>(
                std::move(procs));
        }
        ctx.processes = g_lastProcesses;   // 节拍未到：零拷贝复用上一份快照
    }

    // 前台窗口：标题 + 类名（仅当存在窗口事件源条件）
    if (needs->windows) {
        HWND fg = ::GetForegroundWindow();
        if (fg) {
            wchar_t title[512]{};
            wchar_t cls[256]{};
            const int tn = ::GetWindowTextW(fg, title, 512);
            const int cn = ::GetClassNameW(fg, cls, 256);
            if (tn > 0 || cn > 0) {
                hl::WindowEntry w;
                w.title = tn > 0 ? std::wstring(title, static_cast<size_t>(tn)) : L"";
                w.className = cn > 0 ? std::wstring(cls, static_cast<size_t>(cn)) : L"";
                // v1.8.3：构造时即持有为 shared_ptr<const>（0..1 项，深拷贝成本低，
                // 但统一语义：后续传参/存储全链路零拷贝）。
                ctx.windows = std::make_shared<const std::vector<hl::WindowEntry>>(
                    std::vector<hl::WindowEntry>{std::move(w)});
            }
        }
    }
    // ---- 电源状态（第 4 轮续，审计 1.7）：GetSystemPowerStatus ----
    if (needs->power) {
        SYSTEM_POWER_STATUS ps{};
        if (::GetSystemPowerStatus(&ps)) {
            ctx.power.unknown = false;
            ctx.power.onAcPower = (ps.ACLineStatus == 1);
            const bool has = (ps.BatteryFlag & 128) == 0 && ps.BatteryLifePercent != 255;
            ctx.power.hasBattery = has;
            ctx.power.batteryPercent = has ? static_cast<int>(ps.BatteryLifePercent) : 100;
            ctx.power.charging = (ps.BatteryFlag & 8) != 0;
        }
    }
    // ---- 会话状态（第 4 轮续，审计 1.7）：进程会话/锁屏状态 ----
    if (needs->session) {
        // 当前是否已登录：本进程在用户会话中（DaemonMain 只会在交互会话里运行）→ true；
        // 锁屏状态用 OpenInputDesktop 是否失败来判定（锁屏时输入桌面被切换，无法打开）。
        ctx.session.loggedOn = true;
        HDESK desk = ::OpenInputDesktop(0, FALSE, DESKTOP_READOBJECTS);
        if (desk) {
            bool isDefault = false;
            wchar_t name[128]{};
            DWORD needed = 0;
            if (::GetUserObjectInformationW(desk, UOI_NAME, name, sizeof(name), &needed)) {
                isDefault = _wcsicmp(name, L"Default") == 0;
            }
            ::CloseDesktop(desk);
            // 能打开默认输入桌面 = 未锁屏；否则（被拒/非 Default）视为已锁屏
            ctx.session.locked = !isDefault;
        } else {
            ctx.session.locked = true;
        }
    }
    // ---- 服务状态（第 5 轮续，审计 1.6）：只采集被规则引用的服务名 ----
    // 每秒轮询不为「列出全部服务」付费：服务名清单在配置变更时算好并缓存，
    // 这里只查这些服务的 QueryServiceStatus。无服务规则时零系统调用。
    if (needs->services) {
        // v1.8.3：采集一次构造 shared_ptr<const>（服务数通常 <10，深拷贝成本低，
        // 统一零拷贝语义）。
        auto svc = std::make_shared<hl::ServiceState>();
        svc->running.reserve(needs->serviceNames.size());
        for (const auto& name : needs->serviceNames) {
            const int st = hl::ServiceManager::QueryState(name);
            // 4 = SERVICE_RUNNING；2 = start_pending 视作「正在运行」（启动中）
            svc->running.emplace_back(name, st == 4 || st == 2);
        }
        ctx.services = std::move(svc);
    }
    return ctx;
}

// ---------------------------------------------------------------- 托盘退出标记

// 托盘「退出程序」是用户主动行为；写入标记，避免 UI 看门狗将其误判为崩溃并重启。
// 下次 daemon 正常启动时清除，UI 主动打开主界面时也会清除（见 DaemonLauncher.cs）。
static std::wstring stopMarkerPath() {
    return hl::uiprefs::diagPath(L"daemon.stop-requested");
}

static void markStopRequested() {
    const std::wstring path = stopMarkerPath();
    if (path.empty()) return;
    // 显式转 filesystem::path：libc++ (MinGW/Clang) 的 basic_ofstream 不接受
    // 直接传 std::wstring（MSVC 有扩展重载）。
    std::ofstream ofs(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (ofs) ofs << "1";
}

static void clearStopMarker() {
    const std::wstring path = stopMarkerPath();
    if (!path.empty()) std::filesystem::remove(path);
}

// ---------------------------------------------------------------- IPC 请求处理

// 请求总入口：任务 7 的存活探测 + 任务 8 的数据面
bool handleIpcRequest(const hl::ipc::Message& req, hl::ipc::Message& resp) {
    using namespace hl;
    using namespace hl::ipc;
    if (req.type == msg::kPing) {
        resp.type = msg::kPong;
        resp.payload["echo"] = req.payload["echo"].asString();
        return true;
    }
    if (req.type == msg::kGetStatus) {
        resp.type = msg::kStatus;
        resp.payload["running"] = true;
        resp.payload["clients"] = IpcServer::instance().clientCount();
        resp.payload["monitoring_paused"] =
            StateManager::instance().monitoringPaused() != false;
        resp.payload["rule_count"] = static_cast<int>(
            ConfigManager::instance().snapshot().rules.size());
        return true;
    }
    if (req.type == msg::kQuit) {
        // 卸载/主动退出：按请求决定退出时是否把内存配置写回磁盘。
        g_skipSaveOnExit = !req.payload["save_config"].asBool(true);
        resp.type = msg::kQuitResult;
        resp.payload["ok"] = true;
        if (g_msgWnd) PostMessageW(g_msgWnd, WM_APP + 1, 0, 0);
        return true;
    }
    if (hl::daemonipc::handleDataRequest(req, resp)) return true;
    resp = makeError(msg::kErrorUnknown, "not implemented in daemon", req.messageId);
    return true;
}

// ---------------------------------------------------------------- 窗口过程

LRESULT CALLBACK daemonWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case hl::TrayIcon::WM_TRAY:
        g_tray.handleMessage(msg, wParam, lParam);
        return 0;
    case WM_MEASUREITEM:
    case WM_DRAWITEM:
        // 托盘右键菜单为 owner-draw（颜色跟随主题），由 TrayIcon 绘制
        return g_tray.handleMenuDraw(msg, wParam, lParam) ? TRUE
                                                          : DefWindowProcW(hwnd, msg, wParam, lParam);
    case WM_COMMAND:
        // 托盘菜单项（TrackPopupMenu 以本窗口为目标投递 WM_COMMAND）
        switch (LOWORD(wParam)) {
        case IDM_SHOW:
        case IDM_DEVICE_STATUS:
            if (!launchUi()) {
                // 失败只写日志，不再弹气泡通知（用户要求：daemon 不发通知）
                hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                           L"Failed to launch main UI", L"");
            }
            break;
        case IDM_PAUSE: {
            bool paused = !hl::StateManager::instance().monitoringPaused();
            hl::StateManager::instance().setMonitoringPaused(paused);
            hl::EventDispatcher::instance().setPaused(paused);
            hl::DeviceMonitor::instance().setPaused(paused);
            hl::RuleEngine::instance().setPaused(paused);
            g_tray.setState(paused ? hl::TrayIcon::IconState::Paused
                                   : hl::TrayIcon::IconState::Normal);
            // 托盘暂停/恢复时没有 UI 发起方：必须主动广播，否则已打开的主界面
            // 仍按旧状态显示暂停按钮与状态标签。
            {
                hl::ipc::Message ev;
                ev.type = hl::ipc::msg::kDaemonStatusChanged;
                ev.payload["monitoring_paused"] = paused;
                hl::ipc::IpcServer::instance().broadcast(ev);
            }
            break;
        }
        case IDM_EXIT:
            PostMessageW(hwnd, WM_APP + 1, 0, 0);   // 走主线程统一退出流程
            break;
        default: {
            // 托盘「切换场景」子菜单：IDM_SCENE_BASE + 场景索引
            const UINT cmd = LOWORD(wParam);
            if (cmd >= hl::TrayIcon::kSceneMenuBase &&
                cmd < hl::TrayIcon::kSceneMenuBase + hl::TrayIcon::kSceneMenuMax) {
                const size_t idx = cmd - hl::TrayIcon::kSceneMenuBase;
                const auto cfg = hl::ConfigManager::instance().snapshot();
                if (idx < cfg.scenes.size()) {
                    std::wstring err;
                    if (!hl::daemonipc::applyScene(cfg.scenes[idx].id, err)) {
                        hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                                   L"Failed to apply scene from tray menu", err);
                    }
                }
            }
            break;
        }
        }
        return 0;
    case kMsgTrayPaused:   // IPC 暂停/恢复 → 同步托盘图标（主线程）
        g_tray.setState(wParam ? hl::TrayIcon::IconState::Paused
                               : hl::TrayIcon::IconState::Normal);
        return 0;
    case WM_APP + 1:   // 退出请求（托盘主动退出，不是崩溃）
        markStopRequested();
        g_exiting = true;
        {
            // 通知已连接的 UI 主程序一起退出：先广播退出事件，再让消息循环结束。
            // 必须在 IpcServer::stop()（shutdownDaemon 内）之前发出，否则管道已关。
            hl::ipc::Message ev;
            ev.type = hl::ipc::msg::kDaemonExiting;
            hl::ipc::IpcServer::instance().broadcast(ev);
        }
        PostQuitMessage(0);
        return 0;
    case WM_DEVICECHANGE:
    case WM_DISPLAYCHANGE:
        // 关键：设备到达/移除广播必须转发给 DeviceMonitor。此前 WndProc 里没有
        // 这个分支，handleWindowMessage 零调用方 —— USB/PnP 设备的插入与拔出
        // 广播被整体丢弃，规则永远不触发（只有蓝牙/网络/存储有轮询兜底）。
        return hl::DeviceMonitor::instance().handleWindowMessage(hwnd, msg, wParam, lParam)
            ? 0 : DefWindowProcW(hwnd, msg, wParam, lParam);
    case WM_POWERBROADCAST:
        // 第 4 轮续，审计 1.7：电源状态变化（插电/拔电/电量变化）→ 立即刷新事件源上下文
        if (wParam == PBT_APMPOWERSTATUSCHANGE || wParam == PBT_APMSUSPEND ||
            wParam == PBT_APMRESUMESUSPEND || wParam == PBT_APMRESUMEAUTOMATIC) {
            hl::RuleEngine::instance().updateSourceContext(collectSourceContext());
        }
        return TRUE;
    case WM_WTSSESSION_CHANGE:
        // 第 4 轮续，审计 1.7：会话通知（锁屏/解锁/登录/登出）
        hl::RuleEngine::instance().updateSourceContext(collectSourceContext());
        return 0;
    case WM_QUERYENDSESSION:
    case WM_ENDSESSION:
        // 系统关机/注销：Windows 给所有顶层窗口发 WM_QUERYENDSESSION 并等待应答，
        // 再发 WM_ENDSESSION 收尾。daemon 是后台托盘进程（常驻、可能正执行规则动作），
        // 默认会被系统直接 KillProcess，来不及走 shutdownDaemon（保存配置/关执行历史/
        // 停监控/关管道）。
        // 处理方式：query 时用 ShutdownBlockReasonCreate 声明「正在退出，请稍候」
        // 短暂阻止关机，并置退出标志让消息循环尽快结束；shutdownDaemon 关闭前
        // 调 ShutdownBlockReasonDestroy 解除阻止，系统随后继续关机。
        // 约束：shutdownDaemon 必须在 5 秒关机宽限内完成（实测 ~小几百 ms）。
        if (msg == WM_QUERYENDSESSION && !g_shutdownBlocked) {
            g_shutdownBlocked = true;
            if (!g_shutdownReason.empty()) {
                // 返回 TRUE 表示允许关机；但已置退出标志 + 阻止原因，系统会等
                // 本进程退出（或宽限超时）。宽限期系统主动 KillProcess 时也无法避免。
                ::ShutdownBlockReasonCreate(hwnd, g_shutdownReason.c_str());
            }
            g_exiting = true;
            PostQuitMessage(0);
        } else if (msg == WM_ENDSESSION && wParam) {
            g_exiting = true;
            PostQuitMessage(0);
        }
        return TRUE;
    case WM_TIMER:
        if (wParam == kBluetoothVerifyTimerId) {
            hl::DeviceMonitor::instance().verifyBluetoothStates();
            // 存储校验搭蓝牙定时器的便车：15 秒一轮足够（广播是主通道）
            hl::DeviceMonitor::instance().verifyStorageStates();
            return 0;
        }
        if (wParam == kUsbPnpVerifyTimerId) {
            // USB/PnP 轮询兜底：WM_DEVICECHANGE 在部分集线器/休眠唤醒场景漏报，
            // 差分枚举保证到达/移除最终一致（与蓝牙 15s 校验同一思路）。
            hl::DeviceMonitor::instance().verifyUsbPnpStates();
            return 0;
        }
        if (wParam == kNetworkPollTimerId) {
            hl::DeviceMonitor::instance().verifyNetworkStates();
            return 0;
        }
        if (wParam == kAudioPollTimerId) {
            // 音频端点差分（v1.8.2.1：与网络拆分，5 秒一轮，COM 公寓每轮一对）
            hl::DeviceMonitor::instance().verifyAudioStates();
            return 0;
        }
        if (wParam == kSourcePollTimerId) {
            // 事件源上下文：进程/前台窗口/时间 → 规则引擎（差异比较后才重新求值）
            // v1.8.2.1 自适应降频：非时间性差异（进程/窗口/服务变化）时稳定计数
            // 清零回到 1s；连续 10 轮无差异放宽到 3s；空配置放宽到 5s。
            // 分钟翻转不算差异（节奏固定，不打断慢轮询），分钟边沿由本轮采集保证。
            auto& engine = hl::RuleEngine::instance();
            engine.updateSourceContext(collectSourceContext());
            const bool diff = engine.lastSourceDiffNonTime();
            const auto needs = currentSourceNeeds();
            int& stable = g_sourceStableRounds;
            UINT want = kSourcePollIntervalMs;
            if (needs->empty()) {
                want = kSourcePollEmptyMs;
                stable = 0;
            } else if (diff) {
                stable = 0;                    // 有差异：保持/回到快轮询
            } else if (++stable >= kSourceStableRounds) {
                want = kSourcePollIdleMs;
            }
            // SetTimer 对已存在定时器直接改周期（相位重置无碍）；与当前周期一致时
            // 跳过调用，避免每轮重置相位造成间隔漂移。
            static UINT g_sourceCurInterval = kSourcePollIntervalMs;
            if (want != g_sourceCurInterval) {
                SetTimer(g_msgWnd, kSourcePollTimerId, want, nullptr);
                g_sourceCurInterval = want;
            }
            return 0;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}


// ---------------------------------------------------------------- 装配

bool initDaemon(HINSTANCE hInst) {
    // 改名迁移：旧版注册表 Run 值（HardwareLauncher）一次性搬到新值名（PlugOrbit），
    // 保证改名后开机自启不失效。放在最前，与设置页读写的值保持一致。
    hl::StartupManager::migrateLegacyAutostart();

    // 配置与日志（与老 Application::loadSettings 相同，但不含主题——daemon 无界面）
    std::wstring err;
    hl::ConfigManager::instance().load(err);
    // 值拷贝（快照）：后续 IPC 启动后会并发修改 config_，不能长期持有
    // 指向其内部字段的引用（settings 是 std::wstring/数值成员，改一次就悬垂）。
    const auto settings = hl::ConfigManager::instance().snapshot().settings;
    hl::Logger::instance().initialize(settings.logDirectory, settings.logLevel,
                                      settings.enableLogging, settings.logRetentionDays,
                                      settings.logMaxFileSizeKb);
    // 结构化执行历史：与日志同目录同保留策略（大小上限独立默认 2MB）
    hl::ExecutionHistory::instance().initialize(settings.logDirectory, settings.logRetentionDays, 2048);
    // R4 运行状态持久化：lastResult/executeCount/triggerCount/paused 跨 daemon 重启保留
    // （文件 = 配置目录 runtime-state.json；缺失/损坏按空状态处理，不阻断启动）。
    {
        const std::wstring cfgDir = hl::ConfigManager::configDir();
        hl::StateManager::instance().setPersistDirectory(cfgDir);
        hl::StateManager::instance().loadFromDisk();
    }

    // 仅消息窗口（不显示）：设备通知与托盘回调的宿主
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = daemonWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"PlugOrbitDaemonWnd";
    if (!RegisterClassExW(&wc)) return false;
    g_msgWnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                               nullptr, hInst, nullptr);
    if (!g_msgWnd) return false;

    // 托盘
    if (!g_tray.create(g_msgWnd, hInst, hl::TrayIcon::WM_TRAY)) return false;
    // 单击/双击托盘图标不走右键菜单，而是直接回调 menuHandler_。
    // 不注册这个回调的话，TrayIcon::handleMessage 里 `if (menuHandler_)` 恒为空，
    // 单击/双击会被静默忽略（用户现象：点托盘图标没反应）。
    g_tray.setMenuHandler([](UINT cmd) {
        // 诊断：确认回调真的进来了（否则说明消息未被路由到 handler）
        writeLaunchTrace(L"menuHandler entered, cmd=" + std::to_wstring(cmd));
        if (cmd == IDM_SHOW || cmd == IDM_DEVICE_STATUS) {
            if (!launchUi()) {
                hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                           L"Failed to launch main UI", L"");
            }
        }
    });

    // 延迟任务线程
    hl::Debouncer::instance().start();

    // 规则引擎：配置变化时重建
    hl::ConfigManager::instance().setOnChanged([](const hl::Config& cfg) {
        // 日志开关/等级/目录/保留天数/大小上限统一热更新（设置保存或导入后立即生效，
        // 无需重启 daemon）。此前只更新了等级与大小上限，关掉「启用日志」后仍在写盘。
        hl::Logger::instance().applySettings(cfg.settings);
        // 执行历史目录/保留天数跟随日志设置热更新（大小上限保持独立 2MB）
        hl::ExecutionHistory::instance().applySettings(cfg.settings.logDirectory,
                                                       cfg.settings.logRetentionDays, 2048);
        hl::RuleEngine::instance().initialize(cfg);
        // 监控层设置热更新（投屏/网络发现设备过滤开关等），保存设置后即时生效
        hl::DeviceMonitor::instance().applySettings(cfg.settings);
        // 第 6 轮 A：事件源采集需求随配置重算（只采配置真正用到的数据）
        refreshSourceNeeds();
        // MCP 服务端（v1.7.0）：随设置热更新联动启停。
        // 开关变化 → stop+start（端口/token 变化同样生效）；关闭 → stop。
        // start 内部先 stop 再建监听，重复调用是安全的（幂等）。
        if (cfg.settings.mcpEnabled) {
            hl::mcp::McpServer::instance().start(cfg.settings.mcpPort,
                                                 hl::utils::WideToUtf8(cfg.settings.mcpToken));
        } else {
            hl::mcp::McpServer::instance().stop();
        }
    });
    hl::RuleEngine::instance().initialize(hl::ConfigManager::instance().config());
    // 首轮采集需求必须在第一次轮询之前算好，否则前几秒会按「无需求」采集
    // （表现为进程/窗口条件要等下一次轮询才生效）。
    refreshSourceNeeds();

    // MCP 服务端（v1.7.0）：启动时按已加载配置决定是否监听。
    // 初始 load 不触发 onChanged 回调，这里补一次与回调同逻辑的启动。
    {
        const auto initSettings = hl::ConfigManager::instance().settingsSnapshot();
        if (initSettings.mcpEnabled) {
            hl::mcp::McpServer::instance().start(initSettings.mcpPort,
                                                 hl::utils::WideToUtf8(initSettings.mcpToken));
        }
    }

    // 硬件监控：回调 -> 事件分发 -> 规则引擎（与老 Application 一致的装配）
    hl::EventDispatcher::instance().setHandler([](const hl::DeviceEvent& e) {
        hl::RuleEngine::instance().onDeviceEvent(e);
    });
    hl::DeviceMonitor::instance().initialize(g_msgWnd, settings,
        [](const hl::DeviceEvent& e) {
            hl::EventDispatcher::instance().dispatch(e);
        });

    // 启动时对「已插入/已连接」设备的处理策略（开机自启时设备先于本进程存在，
    // 不会产生任何插入事件）。启动阶段始终扫描一次并建立基线（已取消「启动时立即
    // 检查设备」开关）。策略绑定在自动化规则的具体设备 / 设备组条件上
    // （ConditionNode::startupPolicy，不是设备全局属性）：
    //   Trigger  ：建立快照后，对已满足条件的规则补触发一次（未设置时的默认）
    //   Snapshot ：该规则只建立快照不触发，等后续真实插拔/状态变化再判断
    //   Normal   ：把该设备按到达事件重放，经防抖/复测/去重走完整规则链路
    // 同一设备在不同规则里可以各有策略：初轮 evaluateAll(true) 按每条规则的条件策略
    // 剔除 Snapshot/Normal 设备；Normal 的到达重放只对把它设为 Normal 的规则求值。
    hl::DeviceMonitor::instance().scanInitialDevices();

    {
        const auto cfgSnap = hl::ConfigManager::instance().snapshot();
        std::vector<std::wstring> replayIds;   // 任一启用规则把它设为 Normal 的已连接设备
        bool anyEnabled = false;
        for (const auto& r : cfgSnap.rules) {
            if (r.enabled) { anyEnabled = true; break; }
        }
        const auto devices = hl::DeviceRegistry::instance().list();
        // 对每台已连接设备：只要任一启用规则把它（或它所在分组的 group: 条件）
        // 设为 Normal，就把它加入重放列表；Snapshot/Trigger 不重放。
        for (const auto& d : devices) {
            if (d.state != hl::DeviceState::Connected) continue;
            for (const auto& r : cfgSnap.rules) {
                if (!r.enabled) continue;
                if (hl::ResolveStartupPolicyForRule(r, d.identity.id, cfgSnap.deviceMetas) ==
                    hl::StartupDevicePolicy::Normal) {
                    replayIds.push_back(d.identity.id);
                    break;
                }
            }
        }
        // Normal：按普通到达事件重放（合成事件 synthetic=true，经防抖/复测/去重后
        // 只对设为 Normal 的规则求值）；Trigger：初轮全量求值（按条件策略逐规则剔除
        // Snapshot/Normal 设备，等价于只对 Trigger 规则补触发一次）。
        if (!replayIds.empty()) hl::DeviceMonitor::instance().replayStartupArrivals(replayIds);
        if (anyEnabled) hl::RuleEngine::instance().evaluateAll(true);
    }

    // 蓝牙状态周期校验（含启动前已连接的设备，重新同步蓝牙设备状态）
    SetTimer(g_msgWnd, kBluetoothVerifyTimerId, kBluetoothVerifyIntervalMs, nullptr);

    // 网络状态轮询（网卡插拔 / Wi-Fi SSID 切换 / 睡眠唤醒后的重新同步）
    SetTimer(g_msgWnd, kNetworkPollTimerId, kNetworkPollIntervalMs, nullptr);

    // 音频端点轮询（v1.8.2.1：与网络拆分降频，见 kAudioPollTimerId 注释）
    SetTimer(g_msgWnd, kAudioPollTimerId, kAudioPollIntervalMs, nullptr);

    // USB/PnP 兜底轮询：广播漏报时的最终一致性保证（首轮在启动扫描基线上差分，
    // 不会把启动前已存在设备误报为插入）
    SetTimer(g_msgWnd, kUsbPnpVerifyTimerId, kUsbPnpVerifyIntervalMs, nullptr);

    // 事件源轮询（v3）：进程/前台窗口/时间 → 规则引擎事件源条件（每秒一轮）
    // 首轮立即采集一次，避免启动后 1 秒内事件源规则被误判为未满足。
    hl::RuleEngine::instance().updateSourceContext(collectSourceContext());
    SetTimer(g_msgWnd, kSourcePollTimerId, kSourcePollIntervalMs, nullptr);
    // 第 4 轮续，审计 1.7：注册 WTS 会话通知（锁屏/解锁/登录/登出 → WM_WTSSESSION_CHANGE）
    ::WTSRegisterSessionNotification(g_msgWnd, NOTIFY_FOR_THIS_SESSION);
    // 关机拦截原因（见 WM_QUERYENDSESSION）：用户可读的简短说明。
    g_shutdownReason = L"PlugOrbit is saving configuration and stopping background tasks";

    // IPC 服务端
    auto& ipc = hl::ipc::IpcServer::instance();
    ipc.setRequestHandler(handleIpcRequest);
    if (!ipc.start()) {
        hl::Logger::instance().log(0, hl::EventType::Error, L"", L"",
                                   L"IPC server failed to start", L"");
        return false;
    }
    // 事件推送桥（设备/规则状态/日志 -> UI）；必须在装配完成后调用（单槽回调）
    hl::daemonipc::installEventBridges();

    // IPC 暂停/恢复 → 同步托盘图标（封送到主线程执行）
    hl::daemonipc::setMonitoringPausedCallback(postTrayPaused);

    return true;
}

void shutdownDaemon() {
    if (g_msgWnd) {
        KillTimer(g_msgWnd, kBluetoothVerifyTimerId);
        KillTimer(g_msgWnd, kNetworkPollTimerId);
        KillTimer(g_msgWnd, kAudioPollTimerId);
        KillTimer(g_msgWnd, kUsbPnpVerifyTimerId);
        KillTimer(g_msgWnd, kSourcePollTimerId);
        ::WTSUnRegisterSessionNotification(g_msgWnd);
        // 解除关机阻止（见 WM_QUERYENDSESSION）：必须在保存配置/关监控完成后才调用，
        // 让系统在我们收尾结束后继续关机流程。
        ::ShutdownBlockReasonDestroy(g_msgWnd);
        g_shutdownBlocked = false;
    }
    // 若本次退出不是走 WM_APP+1（例如系统关机），补发一次退出事件，确保 UI 不留孤儿进程。
    // WM_APP+1 路径已广播过，这里再发一次对已断开客户端是幂等的（写失败即跳过）。
    {
        hl::ipc::Message ev;
        ev.type = hl::ipc::msg::kDaemonExiting;
        hl::ipc::IpcServer::instance().broadcast(ev);
    }
    hl::ipc::IpcServer::instance().stop();
    // MCP 服务端：先于配置写盘停止，避免退出窗口内还接受新请求
    hl::mcp::McpServer::instance().stop();
    std::wstring err;
    // 卸载等「不保存退出」路径跳过写盘：清理后的 rules.json 不能被退出流程重建。
    if (!g_skipSaveOnExit) hl::ConfigManager::instance().save(err);
    hl::DeviceMonitor::instance().shutdown();
    hl::EventDispatcher::instance().setHandler(nullptr);
    hl::RuleEngine::instance().shutdown();
    hl::Debouncer::instance().stop();
    g_tray.destroy();
    hl::ExecutionHistory::instance().shutdown();
    hl::Logger::instance().shutdown();
}

} // namespace

// ---------------------------------------------------------------- 崩溃现场诊断
// daemon 是无人值守后台进程：未捕获 C++ 异常 / std::terminate / CRT 非法参数
// 会以 ucrtbase abort (0xc0000409 subcode 7) 直接终止，不留任何日志。
// 终止前把异常类别与调用栈（模块基址 + RVA）追加写入 logs\daemon-crash.log；
// 配合 Release 构建的 PDB/MAP 即可符号化定位具体函数。
void writeCrashNote(const char* kind, const char* detail,
                    void** frames, USHORT count) {
    const std::wstring path = hl::uiprefs::diagPath(L"daemon-crash.log");
    HANDLE h = ::CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;

    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    char line[512];
    int n = std::snprintf(line, sizeof(line),
        "[%04u-%02u-%02u %02u:%02u:%02u.%03u] %s: %s\n",
        st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
        st.wMilliseconds, kind, detail ? detail : "");
    DWORD written = 0;
    ::WriteFile(h, line, static_cast<DWORD>(n), &written, nullptr);

    for (USHORT i = 0; i < count; ++i) {
        HMODULE mod = nullptr;
        if (!::GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                  reinterpret_cast<LPCSTR>(frames[i]), &mod)) continue;
        char modPath[MAX_PATH]{};
        ::GetModuleFileNameA(mod, modPath, MAX_PATH);
        const char* slash = std::strrchr(modPath, '\\');
        const char* base = slash ? slash + 1 : modPath;
        const auto rva = reinterpret_cast<uintptr_t>(frames[i]) -
                         reinterpret_cast<uintptr_t>(mod);
        n = std::snprintf(line, sizeof(line), "  #%02u %s+0x%llx\n",
                          i, base, static_cast<unsigned long long>(rva));
        ::WriteFile(h, line, static_cast<DWORD>(n), &written, nullptr);
    }
    ::WriteFile(h, "\n", 1, &written, nullptr);
    ::CloseHandle(h);
}

void captureCrashStack(const char* kind, const char* detail, USHORT skip = 0) {
    void* frames[32]{};
    const USHORT count = ::RtlCaptureStackBackTrace(skip, 32, frames, nullptr);
    writeCrashNote(kind, detail, frames, count);
}

void installCrashDiagnostics() {
    std::set_terminate([] {
        captureCrashStack("std::terminate",
                          "uncaught C++ exception or joinable std::thread destructor", 1);
        ::abort();
    });
    ::_set_invalid_parameter_handler([](const wchar_t*, const wchar_t*, const wchar_t*,
                                        unsigned int, uintptr_t) {
        captureCrashStack("crt_invalid_parameter", "invalid CRT argument", 1);
        ::abort();
    });
    ::SetUnhandledExceptionFilter([](EXCEPTION_POINTERS* ep) -> LONG {
        void* frames[32]{};
        USHORT count = 0;
        char detail[96]{};
        if (ep && ep->ExceptionRecord) {
            frames[count++] = ep->ExceptionRecord->ExceptionAddress;
            std::snprintf(detail, sizeof(detail), "SEH 0x%08lx",
                          static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode));
        }
        count += ::RtlCaptureStackBackTrace(1, 31, frames + count, nullptr);
        writeCrashNote("unhandled_seh", detail, frames, count);
        return EXCEPTION_EXECUTE_HANDLER;
    });
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    installCrashDiagnostics();
    // daemon 单实例（与 UI 主程序的互斥相互独立；HL_IPC_PIPE 隔离时互斥名带后缀）
    HANDLE mutex = CreateMutexW(nullptr, TRUE, hl::ipc::IpcMutexName().c_str());
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;   // 已有 daemon 在跑，静默退出
    }

    try {
        clearStopMarker();   // 正常启动即撤销上一次的主动退出标记
        if (!initDaemon(hInst)) {
            shutdownDaemon();
            if (mutex) CloseHandle(mutex);
            return 1;
        }

        MSG msg{};
        while (!g_exiting && GetMessageW(&msg, nullptr, 0, 0)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    } catch (const std::exception& e) {
        captureCrashStack("std::exception", e.what(), 1);
        shutdownDaemon();
        if (mutex) CloseHandle(mutex);
        return 1;
    } catch (...) {
        captureCrashStack("unknown_exception", "", 1);
        shutdownDaemon();
        if (mutex) CloseHandle(mutex);
        return 1;
    }

    shutdownDaemon();
    if (mutex) CloseHandle(mutex);
    return 0;
}
