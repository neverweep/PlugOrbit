#pragma once
// 程序启动：CreateProcessW，正确处理 Unicode 路径与命令行转义。
#include "Types.h"
#include <optional>

namespace hl {

struct LaunchResult {
    bool success = false;
    DWORD pid = 0;
    FILETIME creationTime{};
    std::wstring error;
    // 走 MSIX/商店应用激活接口启动时为 true：调用方不要用 PID 直接判归属，
    // 应以「exe 路径是否已出现在进程表」来确认（激活器返回的 PID 可能是
    // 桌面代理进程而非应用本体，实测 Twinkle Tray 会返回启动器宿主 PID）。
    bool viaMsixActivation = false;
};

class ProcessLauncher {
public:
    // 启动程序。返回 PID 与创建时间用于进程归属登记。
    static LaunchResult launch(const ApplicationConfig& app);

    // 等待指定进程退出（waitForProcess 条目语义：等待退出后再执行后续动作）。
    // 分片等待（100ms/片），每片检查 cancelEvent（daemon 退出时置位）。
    // 返回 true=进程已退出（或句柄打不开，无法等待，不阻塞）；false=超时或被取消。
    static bool waitForExit(DWORD pid, int timeoutMs, HANDLE cancelEvent);

    // 是否为 MSIX/WindowsApps 打包应用路径（位于受保护的 WindowsApps 目录）。
    static bool IsMsixPackagedPath(const std::wstring& path);

    // 由 MSIX 打包应用 exe 路径推导其 AUMID（通过 AppxManifest.xml 中的
    // Application Id 计算）。失败返回空串。供无法直接 CreateProcessW 的
    // WindowsApps 应用走 IApplicationActivationManager 激活。
    static std::wstring ResolveMsixAumid(const std::wstring& exePath);

    // 提升权限启动（ShellExecuteEx runas）
    static LaunchResult launchElevated(const ApplicationConfig& app);

    // ShellExecuteExW 的 lpParameters 串：只含参数，不含 EXE 路径（lpFile 已承载）。
    static std::wstring BuildElevatedParameters(const ApplicationConfig& app);

    // 激活已运行程序的窗口
    static bool activateWindow(DWORD pid);
};

} // namespace hl
