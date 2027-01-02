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

// Windows 路径统一为反斜杠：JSON 导入/跨工具生成的配置可能用正斜杠，
// 若不归一化会让 MSIX 识别、FileExists 与进程路径比对全部失效。
static std::wstring normalizeSeparators(const std::wstring& p) {
    std::wstring out = p;
    for (wchar_t& ch : out) {
        if (ch == L'/') ch = L'\\';
    }
    return out;
}

bool ProcessLauncher::IsMsixPackagedPath(const std::wstring& path) {
    if (path.empty()) return false;
    const std::wstring lower = utils::ToLower(normalizeSeparators(path));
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

// MSIX 应用更新后 WindowsApps 下的版本目录会被整体替换（如 ..._2025.11225... → ..._2026.0101...），
// 规则里保存的旧路径随之失效。按「包族名 + 包内相对 exe 路径」定位当前已安装的最新版本，
// 让 AUMID 激活与进程归属登记都不受版本目录漂移影响。
// 优先使用系统官方 GetPackagesByPackageFamily（无需 WindowsApps 目录列举权限），
// 失败时回退扫描 %ProgramFiles%\WindowsApps\<family>_*。
static std::wstring locateCurrentMsixExe(const std::wstring& rawStoredPath) {
    const std::wstring storedPath = normalizeSeparators(rawStoredPath);
    const std::wstring lower = utils::ToLower(storedPath);
    auto idx = lower.find(L"\\windowsapps\\");
    if (idx == std::wstring::npos) return {};
    const size_t start = idx + 13;   // 跳过 "\windowsapps\"
    auto slash = storedPath.find(L'\\', start);
    if (slash == std::wstring::npos) return {};
    const std::wstring family = packageFamilyFromFullName(storedPath.substr(start, slash - start));
    const std::wstring relExe = storedPath.substr(slash + 1);
    if (family.empty() || relExe.empty()) return {};
    const std::wstring lowerFamily = utils::ToLower(family);

    std::wstring programFiles;
    {
        wchar_t buf[MAX_PATH]{};
        if (!GetEnvironmentVariableW(L"ProgramFiles", buf, MAX_PATH)) return {};
        programFiles = buf;
    }
    const std::wstring root = programFiles + L"\\WindowsApps";

    std::vector<std::wstring> fullNames;
    // kernel32 导出，动态获取避免引入额外链接库；老系统缺失时走目录扫描回退。
    using GetPackagesFn = DWORD (WINAPI *)(LPCWSTR, UINT32*, PWSTR*, UINT32*, WCHAR*);
    auto getPackages = reinterpret_cast<GetPackagesFn>(
        GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetPackagesByPackageFamily"));
    if (getPackages) {
        UINT32 count = 0, bufLen = 0;
        // 首次探测（count/buffer 为 nullptr）按约定返回 ERROR_INSUFFICIENT_BUFFER
        const DWORD probe = getPackages(family.c_str(), &count, nullptr, &bufLen, nullptr);
        if ((probe == ERROR_SUCCESS || probe == ERROR_INSUFFICIENT_BUFFER) && count > 0 && bufLen > 0) {
            std::vector<WCHAR> buffer(bufLen);
            std::vector<PWSTR> ptrs(count);
            if (getPackages(family.c_str(), &count, ptrs.data(), &bufLen, buffer.data()) == ERROR_SUCCESS) {
                for (UINT32 i = 0; i < count; ++i) {
                    if (ptrs[i]) fullNames.emplace_back(ptrs[i]);
                }
            }
        }
    }
    // 目录扫描作为补充（API 不可用时也能定位）
    {
        const std::wstring pattern = root + L"\\" + family + L"_*";
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                    fullNames.emplace_back(fd.cFileName);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    std::wstring best, bestFullName;
    for (const auto& fullName : fullNames) {
        // 排除同名前缀的其他包族（如 Foo.Bar_... 与 Foo.Bar2_...）
        if (utils::ToLower(packageFamilyFromFullName(fullName)) != lowerFamily) continue;
        const std::wstring candidate = root + L"\\" + fullName + L"\\" + relExe;
        if (!utils::FileExists(candidate)) continue;
        // 包名中的版本段定宽，字典序即可比较新旧；取最高版本
        if (utils::ToLower(fullName) > utils::ToLower(bestFullName)) {
            bestFullName = fullName;
            best = candidate;
        }
    }
    return best;
}

std::wstring ProcessLauncher::ResolveMsixAumid(const std::wstring& rawExePath) {
    if (!IsMsixPackagedPath(rawExePath)) return {};
    // 路径形如 ...\WindowsApps\<PackageFullName>\<sub>\<exe>
    // 取 WindowsApps 之后的第一个目录名（包全名），再折算成包族名。
    const std::wstring exePath = normalizeSeparators(rawExePath);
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

// ================================================================
// 分离启动（经 PlugOrbit.Spawn.exe 秒退中间进程）
//
// 为什么不直接 CreateProcessW：任务管理器「进程」页按进程树分组，
// daemon 直接启动的程序（无论有没有窗口）都会嵌套在 PlugOrbit 组下、
// 内存计入组合计。经 Spawn.exe 拉起后 Spawn 立即退出，目标的父链
// 指向已死进程，任务管理器将其显示为独立应用、内存单独计。
//
// 参数经 Base64(UTF-16LE) 命令行包传递，完全规避引号转义与环境块构造；
// 结果经匿名管道单行回传：
//   OK <pid> <creationTimeHigh> <creationTimeLow>  /  ERR <gle>
// ================================================================

// 创建匿名管道（读端自用，写端可继承给 Spawn 的 stdout）。
static bool makePipe(HANDLE& readEnd, HANDLE& writeEnd) {
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0)) return false;
    // 读端不参与继承，避免意外传给目标进程
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    return true;
}

// Spawn.exe 路径：与 daemon 同目录；缺失（旧包）返回空串走直接启动回退。
static std::wstring spawnExePath() {
    std::wstring dir = utils::GetModuleDir();
    if (dir.empty()) return {};
    const std::wstring p = dir + L"\\PlugOrbit.Spawn.exe";
    return utils::FileExists(p) ? p : std::wstring{};
}

static LaunchResult launchDirect(const ApplicationConfig& app);

// 把 4 段参数编码成 Base64(UTF-16LE)，经命令行安全传给 Spawn。
// 相比自定义环境块：不需要构造 lpEnvironment（Windows 对含特殊项的块会报
// ERROR_INVALID_PARAMETER），Spawn 自然继承 daemon 完整环境，且规避多级引号转义。
static std::string encodeSpawnPayload(const std::wstring& workDir, const std::wstring& show,
                                      const std::wstring& exe, const std::wstring& args) {
    std::wstring flat = workDir;
    flat.push_back(L'\0');
    flat += show;
    flat.push_back(L'\0');
    flat += exe;
    flat.push_back(L'\0');
    flat += args;
    flat.push_back(L'\0');
    std::string bytes;
    bytes.reserve(flat.size() * 2);
    for (wchar_t ch : flat) {
        bytes.push_back(static_cast<char>(ch & 0xFF));
        bytes.push_back(static_cast<char>((ch >> 8) & 0xFF));
    }
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (size_t i = 0; i < bytes.size(); i += 3) {
        const unsigned b0 = static_cast<unsigned char>(bytes[i]);
        const unsigned b1 = i + 1 < bytes.size() ? static_cast<unsigned char>(bytes[i + 1]) : 0;
        const unsigned b2 = i + 2 < bytes.size() ? static_cast<unsigned char>(bytes[i + 2]) : 0;
        const unsigned acc = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTable[(acc >> 18) & 0x3F]);
        out.push_back(kTable[(acc >> 12) & 0x3F]);
        out.push_back(i + 1 < bytes.size() ? kTable[(acc >> 6) & 0x3F] : '=');
        out.push_back(i + 2 < bytes.size() ? kTable[acc & 0x3F] : '=');
    }
    return out;
}

static LaunchResult launchViaSpawn(const std::wstring& spawnExe, const ApplicationConfig& app) {
    LaunchResult r;
    const std::string payload = encodeSpawnPayload(
        resolveWorkDir(app),
        app.hidden ? L"2" : app.minimize ? L"1" : L"0",
        app.path,
        app.arguments);
    // CreateProcessW 命令行上限 32767 字符，留足余量；超长直接回退直启
    if (payload.size() > 28000) return launchDirect(app);
    const std::wstring cmdLine = utils::QuoteArgument(spawnExe) + L" " +
        std::wstring(payload.begin(), payload.end());

    HANDLE outRead = nullptr, outWrite = nullptr;
    if (!makePipe(outRead, outWrite)) {
        r.error = L"CreatePipe failed: " + utils::ErrorToString(GetLastError());
        return r;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = outWrite;
    si.hStdError = outWrite;
    si.hStdInput = nullptr;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back(L'\0');
    // lpEnvironment = nullptr：Spawn 与 daemon 环境完全一致
    const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(outWrite);   // 立即关写端：Spawn 退出后管道自然 EOF
    if (!ok) {
        CloseHandle(outRead);
        r.error = utils::ErrorToString(GetLastError());
        return r;
    }
    CloseHandle(pi.hThread);

    // 上限 3s：正常情况 Spawn 创建目标后毫秒级退出；超时视为异常。
    if (WaitForSingleObject(pi.hProcess, 3000) != WAIT_OBJECT_0) {
        // Spawn 可能已成功创建目标但卡在退出（句柄/杀软干扰）：
        // 先按路径 + 创建时间认领刚起来的实例，避免 launchDirect 双开。
        FILETIME now{};
        GetSystemTimeAsFileTime(&now);
        ULARGE_INTEGER nowU{}, ctU{};
        nowU.LowPart = now.dwLowDateTime;
        nowU.HighPart = now.dwHighDateTime;
        const std::wstring wantPath = utils::ToLower(app.path);
        for (const auto& snap : ProcessDetector::findByPath(app.path)) {
            if (utils::ToLower(snap.executablePath) != wantPath) continue;
            ctU.LowPart = snap.creationTime.dwLowDateTime;
            ctU.HighPart = snap.creationTime.dwHighDateTime;
            if (nowU.QuadPart >= ctU.QuadPart && nowU.QuadPart - ctU.QuadPart <= 100000000ULL) {
                r.success = true;
                r.pid = snap.pid;
                r.creationTime = snap.creationTime;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 1000);
                CloseHandle(pi.hProcess);
                CloseHandle(outRead);
                return r;
            }
        }
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 1000);
        CloseHandle(pi.hProcess);
        CloseHandle(outRead);
        return launchDirect(app);
    }

    // 读回单行结果（进程已退出，写端已关，ReadFile 到 EOF）
    std::string line;
    char buf[256]{};
    DWORD n = 0;
    while (ReadFile(outRead, buf, sizeof(buf), &n, nullptr) && n > 0) {
        line.append(buf, n);
        if (line.size() > 4096) break;
        if (line.find('\n') != std::string::npos) break;
    }
    CloseHandle(outRead);
    CloseHandle(pi.hProcess);

    unsigned pid = 0, ftHigh = 0, ftLow = 0, gle = 0;
    if (sscanf_s(line.c_str(), "OK %u %u %u", &pid, &ftHigh, &ftLow) == 3 && pid != 0) {
        r.success = true;
        r.pid = pid;
        r.creationTime.dwHighDateTime = ftHigh;
        r.creationTime.dwLowDateTime = ftLow;
        return r;
    }
    if (sscanf_s(line.c_str(), "ERR %u", &gle) == 1) {
        r.error = L"Spawn: " + utils::ErrorToString(gle);
        return r;
    }
    r.error = L"Spawn: malformed output";
    return r;
}

// 原直接启动路径（Spawn 缺失时的回退，行为与历史版本一致）。
static LaunchResult launchDirect(const ApplicationConfig& app) {
    LaunchResult r;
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

LaunchResult ProcessLauncher::launch(const ApplicationConfig& app) {
    LaunchResult r;
    if (app.path.empty()) {
        r.error = L"EXE not found: " + app.path;
        return r;
    }

    // MSIX 应用升级会替换整个版本目录，规则里存的路径随之失效：
    // 按包族名 + 包内相对路径解析当前已安装版本，再走 AUMID 激活。
    ApplicationConfig effective = app;
    effective.path = normalizeSeparators(app.path);
    if (IsMsixPackagedPath(effective.path) && !utils::FileExists(effective.path)) {
        const std::wstring relocated = locateCurrentMsixExe(app.path);
        if (!relocated.empty()) effective.path = relocated;
    }
    if (!utils::FileExists(effective.path)) {
        // 报错保留用户配置的原始路径，便于定位哪条规则需要更新
        r.error = L"EXE not found: " + app.path;
        return r;
    }
    if (effective.runAsAdmin) return launchElevated(effective);

    // MSIX/WindowsApps 打包应用：直接 CreateProcess 必被 ACL 拒绝（错误 5），
    // 走官方激活接口（与「开始菜单/启动项」同一链路）。
    if (IsMsixPackagedPath(effective.path)) {
        const std::wstring aumid = ResolveMsixAumid(effective.path);
        LaunchResult mr = activateMsix(aumid, effective.path);
        if (!mr.success) {
            // 记录更明确的错误，便于日志区分「权限拒绝」与「激活失败」
            mr.error = std::wstring(L"MSIX app launch failed: ") + mr.error;
        }
        return mr;
    }

    // 常规程序：经 Spawn.exe 分离启动（父链断裂 → 任务管理器独立显示、
    // 内存不并入 PlugOrbit 组）。Spawn 缺失（旧包/绿色部署）时回退直启。
    const std::wstring spawn = spawnExePath();
    if (!spawn.empty()) return launchViaSpawn(spawn, effective);
    return launchDirect(effective);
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
