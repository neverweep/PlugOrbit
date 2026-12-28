#include "ProcessLauncher.h"
#include "ProcessDetector.h"
#include "Utils.h"
#include <windows.h>
#include <shellapi.h>
// MSVC 的 <shobjidl_core.h> 与 MinGW 的 <shobjidl.h> 都声明 IApplicationActivationManager；
// 后者（ucrt llvm-mingw 头集）没有 shobjidl_core.h，按工具链择一包含。
#if defined(__MINGW32__)
#include <shobjidl.h>
#else
#include <shobjidl_core.h>
#endif
#include <sstream>
#include <cwchar>
#include <cstdio>
#include <fstream>
#include <vector>
#include <algorithm>

namespace hl {

// 未指定工作目录时以目标 EXE 所在目录为准：
// 原先统一设为 daemon 自身目录，导致第三方程序按相对路径读自己的配置/资源时失败。
static std::wstring resolveWorkDir(const ApplicationConfig& app) {
    if (!app.workingDirectory.empty()) return app.workingDirectory;
    std::wstring dir = app.path;
    if (const wchar_t* slash = std::wcsrchr(dir.c_str(), L'\\')) {
        dir.resize(static_cast<size_t>(slash - dir.c_str()));
        if (!dir.empty()) return dir;
    }
    return utils::GetModuleDir();
}

static LaunchResult buildResult(const PROCESS_INFORMATION& pi) {
    LaunchResult r;
    r.success = true;
    r.pid = pi.dwProcessId;
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pi.dwProcessId);
    if (hProc) {
        FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
        if (GetProcessTimes(hProc, &ftCreate, &ftExit, &ftKernel, &ftUser))
            r.creationTime = ftCreate;
        CloseHandle(hProc);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return r;
}

// ================================================================
// MSIX / WindowsApps 打包应用
//
// 为什么不能直接 CreateProcessW：
//   位于 C:\Program Files\WindowsApps\<包名>\... 的可执行文件由受保护的
//   WindowsApps 目录 ACL 管控，CreateProcessW / ShellExecuteExW 都会返回
//   ERROR_ACCESS_DENIED(5) —— 这是 Windows 有意为之（打包应用必须带包身份）。
// 正确做法：
//   用 IApplicationActivationManager::ActivateApplication(AUMID) 激活
//   （与开始菜单点击、Windows「启动」项走的是同一条打包应用激活链路），
//   它返回应用本体的 PID，在本机实测即 Twinkle Tray 主进程。
// AUMID 计算：
//   {PackageFamilyName}!{Application Id}。InstallLocation 路径末段目录名
//   即 PackageFamilyName（<Name>_<PublisherId>），Application Id 来自包内
//   AppxManifest.xml 的 <Application Id="...">。
// ================================================================

bool ProcessLauncher::IsMsixPackagedPath(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring lower = utils::ToLower(path);
    // WindowsApps 目录是打包应用的统一安装位置（UWP/MSIX/Store 应用）
    return lower.find(L"\\windowsapps\\") != std::wstring::npos;
}

// 从包内 AppxManifest.xml 里解析 Application Id（例如 TwinkleTray）。
// 不引入 XML 依赖，直接找第一个带 Id 的 <Application 元素；找不到返回空串。
static std::wstring readApplicationIdFromManifest(const std::wstring& manifestPath) {
    std::ifstream in(utils::WideToUtf8(manifestPath), std::ios::binary);
    if (!in.is_open()) return {};
    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    // 只关心 <Application 后面的 Id="..."（属性顺序不固定，故按词法扫）
    auto pos = text.find("<Application");
    while (pos != std::string::npos) {
        // 必须是一整个标签名（不是 <Applications）
        const char after = pos + 12 < text.size() ? text[pos + 12] : ' ';
        if (after == ' ' || after == '\t' || after == '\r' || after == '\n' || after == '>') {
            auto idPos = text.find("Id=\"", pos);
            if (idPos != std::string::npos && idPos - pos < 512) {
                auto quoteStart = idPos + 4;
                auto quoteEnd = text.find('"', quoteStart);
                if (quoteEnd != std::string::npos)
                    return utils::Utf8ToWide(text.substr(quoteStart, quoteEnd - quoteStart));
            }
        }
        pos = text.find("<Application", pos + 1);
    }
    return {};
}

// WindowsApps 下的目录名是「包全名」PackageFullName：
//   <Name>_<Version>_<Architecture>__<PublisherId>
//   例：38002AlexanderFrangos.TwinkleTray_2025.11225.11438.0_x64__m7qx9dzpwqaze
// 而 AUMID 里需要的是「包族名」PackageFamilyName：
//   <Name>_<PublisherId>（去掉了版本、架构与中间的占位下划线）
// 例：38002AlexanderFrangos.TwinkleTray_m7qx9dzpwqaze
// 直接拿目录名当包族名会拼出非法 AUMID，ActivateApplication 返回 E_INVALIDARG。
static std::wstring packageFamilyFromFullName(const std::wstring& fullName) {
    const auto first = fullName.find(L'_');
    if (first == std::wstring::npos) return {};
    const auto last = fullName.rfind(L'_');
    if (last == std::wstring::npos || last <= first) return fullName; // 已是族名形态，按原样使用
    const std::wstring name = fullName.substr(0, first);
    const std::wstring publisherId = fullName.substr(last + 1);
    if (name.empty() || publisherId.empty()) return {};
    return name + L"_" + publisherId;
}

std::wstring ProcessLauncher::ResolveMsixAumid(const std::wstring& exePath) {
    if (!IsMsixPackagedPath(exePath)) return {};
    // 路径形如 ...\WindowsApps\<PackageFullName>\<sub>\<exe>
    // 取 WindowsApps 之后的第一个目录名（包全名），再折算成包族名。
    const std::wstring lower = utils::ToLower(exePath);
    auto idx = lower.find(L"\\windowsapps\\");
    if (idx == std::wstring::npos) return {};
    const size_t start = idx + 13;   // 跳过 "\windowsapps\"（1+11+1 个字符）
    auto end = exePath.find(L'\\', start);
    if (end == std::wstring::npos) return {};
    const std::wstring family = packageFamilyFromFullName(exePath.substr(start, end - start));
    if (family.empty()) return {};

    const std::wstring installDir = exePath.substr(0, end);
    const std::wstring manifest = installDir + L"\\AppxManifest.xml";
    if (!utils::FileExists(manifest)) return {};
    const std::wstring appId = readApplicationIdFromManifest(manifest);
    if (appId.empty()) return {};
    return family + L"!" + appId;
}

// 激活 MSIX 应用。pExpectedExe 仅用于确认激活成功后能读到对应进程。
static LaunchResult activateMsix(const std::wstring& aumid, const std::wstring& expectedExe) {
    LaunchResult r;
    if (aumid.empty()) {
        r.error = L"Cannot derive MSIX app AUMID (failed to read AppxManifest.xml)";
        return r;
    }

    // 调用线程可能已经初始化过 COM（返回 S_FALSE 或 RPC_E_CHANGED_MODE）。
    // 这两种情况都不需要再 CoUninitialize，沿用现有套间即可 CoCreateInstance；
    // 只有 S_OK（本次真正初始化）才配一次 CoUninitialize。
    const HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = (initHr == S_OK);

    // 显式写出 CLSID/IID（不依赖 uuid.lib 链接，MinGW 与 MSVC 都能编过）。
    static const CLSID kClsidAAM = {0x45BA127D, 0x10A8, 0x46EA,
                                    {0x8A, 0xB7, 0x56, 0xEA, 0x90, 0x78, 0x94, 0x3C}};
    static const IID kIidAAM = {0x2e941141, 0x7f97, 0x4756,
                                {0xba, 0x1d, 0x9d, 0xec, 0xde, 0x89, 0x4a, 0x3d}};
    IApplicationActivationManager* mgr = nullptr;
    HRESULT hr = CoCreateInstance(kClsidAAM, nullptr,
                                  CLSCTX_LOCAL_SERVER, kIidAAM,
                                  reinterpret_cast<void**>(&mgr));
    if (FAILED(hr) || !mgr) {
        if (weInited) CoUninitialize();
        r.error = L"Failed to create app activation manager (HRESULT=0x" +
                  [&] { wchar_t b[16]; swprintf_s(b, L"%08X", (unsigned)hr); return std::wstring(b); }() + L"）";
        return r;
    }

    DWORD pid = 0;
    // AO_NONE：默认激活。若应用已在运行，激活器会返回已有实例的 PID。
    hr = mgr->ActivateApplication(aumid.c_str(), nullptr, AO_NONE, &pid);
    mgr->Release();
    if (weInited) CoUninitialize();

    if (FAILED(hr) || pid == 0) {
        // 错误信息里带上实际使用的 AUMID，便于回看日志时直接和 Get-StartApps 对照。
        wchar_t buf[16];
        swprintf_s(buf, L"%08X", (unsigned)hr);
        r.error = L"MSIX app activation failed (HRESULT=0x" + std::wstring(buf) +
                  L"，AUMID=" + aumid + L"）";
        return r;
    }

    // 用返回的 PID 读取 exe 路径与创建时间（归属登记需要）。
    // 实测 Twinkle Tray 返回的就是其主进程 PID；若个别应用返回代理宿主 PID，
    // 则以「进程表里出现的第一个匹配路径」修正，保证归属表记录真实实例。
    DWORD finalPid = pid;
    std::wstring imagePath;
    auto queryPid = [&](DWORD p, std::wstring& path, FILETIME& ct) -> bool {
        HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, p);
        if (!h) return false;
        wchar_t image[MAX_PATH * 2]{};
        DWORD len = MAX_PATH * 2;
        const bool ok = QueryFullProcessImageNameW(h, 0, image, &len) != 0;
        FILETIME fc{}, fe{}, fk{}, fu{};
        if (GetProcessTimes(h, &fc, &fe, &fk, &fu)) ct = fc;
        CloseHandle(h);
        if (ok) path = image;
        return ok;
    };

    FILETIME ct{};
    bool pathOk = queryPid(pid, imagePath, ct);
    bool pathMatches = pathOk && utils::ToLower(imagePath) == utils::ToLower(expectedExe);
    if (!pathMatches) {
        // 激活器返回的 PID 可能是代理宿主（读到路径但不等同应用本体），
        // 也可能暂时读不到：短轮询进程表找真实实例。
        for (int i = 0; i < 20 && !pathMatches; ++i) {
            Sleep(50);
            auto found = ProcessDetector::findByPath(expectedExe);
            if (!found.empty()) {
                finalPid = found.front().pid;
                imagePath = found.front().executablePath;
                ct = found.front().creationTime;
                pathMatches = true;
            }
        }
    }

    r.success = true;
    r.viaMsixActivation = true;
    r.pid = finalPid;
    r.creationTime = ct;
    return r;
}

bool ProcessLauncher::waitForExit(DWORD pid, int timeoutMs, HANDLE cancelEvent) {
    if (pid == 0) return true;
    const int budget = std::max(0, std::min(600000, timeoutMs));   // 上限 10 分钟，同 Wait 步骤
    // 0x00100000 = PROCESS_SYNCHRONIZE（WIN32_LEAN_AND_MEAN + WINVER 组合下该宏
    // 在部分 SDK 头里被条件编译裁掉，直接用数值定义，MinGW/MSVC 双工具链可用）。
    // 权限不足打不开句柄时不视为失败（例如已提升进程），按「无法等待=不阻塞后续动作」处理。
    constexpr DWORD kProcessSynchronize = 0x00100000L;
    HANDLE h = OpenProcess(kProcessSynchronize | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return true;
    int remain = budget;
    bool exited = false;
    while (remain > 0) {
        const DWORD slice = static_cast<DWORD>(std::min(remain, 100));
        const DWORD wr = ::WaitForSingleObject(h, slice);
        if (wr == WAIT_OBJECT_0) { exited = true; break; }
        if (cancelEvent && ::WaitForSingleObject(cancelEvent, 0) == WAIT_OBJECT_0) break;
        // 配置热重载代次校验在调用方（RuleEngine）循环内做，这里只管时间与取消。
        remain -= static_cast<int>(slice);
    }
    CloseHandle(h);
    return exited;
}

LaunchResult ProcessLauncher::launch(const ApplicationConfig& app) {
    LaunchResult r;
    if (app.path.empty() || !utils::FileExists(app.path)) {
        r.error = L"EXE not found: " + app.path;
        return r;
    }
    if (app.runAsAdmin) return launchElevated(app);

    // MSIX/WindowsApps 打包应用：直接 CreateProcess 必被 ACL 拒绝（错误 5），
    // 走官方激活接口（与「开始菜单/启动项」同一链路）。
    if (IsMsixPackagedPath(app.path)) {
        const std::wstring aumid = ResolveMsixAumid(app.path);
        LaunchResult mr = activateMsix(aumid, app.path);
        if (!mr.success) {
            // 记录更明确的错误，便于日志区分「权限拒绝」与「激活失败」
            mr.error = std::wstring(L"MSIX app launch failed: ") + mr.error;
        }
        return mr;
    }

    // 构造命令行：程序路径始终加引号，参数原样附加（由配置保证正确转义）
    std::wstring cmdLine = utils::QuoteArgument(app.path);
    if (!app.arguments.empty()) cmdLine += L" " + app.arguments;

    std::wstring workDir = resolveWorkDir(app);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (app.minimize || app.hidden) {
        si.dwFlags |= STARTF_USESHOWWINDOW;
        si.wShowWindow = app.hidden ? SW_HIDE : SW_MINIMIZE;
    }
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back(L'\0');
    BOOL ok = CreateProcessW(
        app.path.c_str(),
        cmd.data(),
        nullptr, nullptr, FALSE,
        CREATE_NEW_PROCESS_GROUP,
        nullptr,
        workDir.c_str(),
        &si, &pi);
    if (!ok) {
        r.error = utils::ErrorToString(GetLastError());
        return r;
    }
    return buildResult(pi);
}

std::wstring ProcessLauncher::BuildElevatedParameters(const ApplicationConfig& app) {
    return app.arguments;
}

LaunchResult ProcessLauncher::launchElevated(const ApplicationConfig& app) {
    LaunchResult r;
    if (!utils::FileExists(app.path)) {
        r.error = L"EXE not found: " + app.path;
        return r;
    }
    // runas 提升启动同样受 WindowsApps ACL 限制，但 MSIX 应用通常不应提权；
    // 保留显式错误提示，避免用户看到笼统的「拒绝访问」。
    if (IsMsixPackagedPath(app.path)) {
        r.error = L"MSIX apps cannot be launched elevated directly; uncheck \"Run as administrator\" in the rule";
        return r;
    }
    // ShellExecuteExW 的 lpFile 已是 EXE 路径，lpParameters 只能放参数本身。
    // 原先照搬 CreateProcessW 的命令行拼法（把 QuoteArgument(app.path) 也塞进
    // lpParameters），会让提权启动的程序收到一个重复的 argv[1]=自身路径：
    // 对按 argv[1] 分派子命令的 EXE（脚本宿主、CLI 工具等）会直接跑偏。
    const std::wstring params = BuildElevatedParameters(app);
    std::wstring verb = L"runas";
    // 必须先保存到具名变量：原实现直接对 GetModuleDir() 的临时串取 c_str()，
    // 该临时对象在表达式结束即析构，sei.lpDirectory 成为悬空指针。
    std::wstring workDir = resolveWorkDir(app);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = verb.c_str();
    sei.lpFile = app.path.c_str();
    sei.lpParameters = params.c_str();
    sei.lpDirectory = workDir.c_str();
    sei.nShow = app.hidden ? SW_HIDE : (app.minimize ? SW_MINIMIZE : SW_SHOWNORMAL);
    if (!ShellExecuteExW(&sei)) {
        r.error = utils::ErrorToString(GetLastError());
        return r;
    }
    if (sei.hProcess) {
        DWORD pid = GetProcessId(sei.hProcess);
        FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
        GetProcessTimes(sei.hProcess, &ftCreate, &ftExit, &ftKernel, &ftUser);
        CloseHandle(sei.hProcess);
        r.success = true;
        r.pid = pid;
        r.creationTime = ftCreate;
    } else {
        r.success = true; // runas 启动成功但拿不到句柄（如已提升的进程）
    }
    return r;
}

bool ProcessLauncher::activateWindow(DWORD pid) {
    struct EnumData { DWORD pid; HWND found; } data{pid, nullptr};
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* d = reinterpret_cast<EnumData*>(lParam);
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid == d->pid && IsWindowVisible(hwnd)) {
            d->found = hwnd;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&data);
    if (!data.found) return false;
    if (IsIconic(data.found)) ShowWindow(data.found, SW_RESTORE);
    SetForegroundWindow(data.found);
    return true;
}

} // namespace hl
