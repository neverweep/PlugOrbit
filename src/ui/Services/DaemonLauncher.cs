using System.Diagnostics;

namespace PlugOrbit.Services;

/// <summary>
/// daemon 进程管理：主界面启动时若 IPC 探测失败，主动拉起同目录的
/// PlugOrbit.Daemon.exe 并等待其管道就绪，用户无感知。
/// daemon 自带单实例互斥，重复调用安全。
/// </summary>
public static class DaemonLauncher
{
    private const int MaxWaitMs = 8000;      // daemon 冷启动 + 初始设备扫描的宽限
    private const int ProbeIntervalMs = 300;

    /// <summary>daemon 可执行文件路径（与主程序同目录）。</summary>
    public static string DaemonPath =>
        Path.Combine(AppContext.BaseDirectory, "PlugOrbit.Daemon.exe");

    /// <summary>托盘主动退出标记（exe 同级 logs\daemon.stop-requested）；看门狗看到它时不再重启 daemon。</summary>
    private static string StopMarkerPath => AppPaths.DiagPath("daemon.stop-requested");

    /// <summary>用户主动打开主界面：撤销托盘退出标记，允许重新拉起 daemon。</summary>
    public static void ClearStopMarker()
    {
        try
        {
            if (File.Exists(StopMarkerPath)) File.Delete(StopMarkerPath);
        }
        catch { /* 标记清理失败不影响启动流程 */ }
    }

    public static bool IsStopRequested()
    {
        try { return File.Exists(StopMarkerPath); }
        catch { return false; }
    }

    /// <summary>确保 daemon 在运行：未运行则拉起，返回时管道一定可达（或超时失败）。</summary>
    public static bool EnsureRunning()
    {
        if (!File.Exists(DaemonPath)) return false;

        // daemon 已在运行时直接返回，避免每次打开主界面都额外拉起 cmd 中间进程
        {
            var probe = new IpcLauncherService();
            if (probe.TryConnect()) return true;
        }

        try
        {
            // 经 cmd start 秒退中间层拉起：daemon 的父进程（cmd）立刻退出，
            // 进程树父链断裂 → 任务管理器把 daemon 显示为独立应用，
            // 其内存不再计入 PlugOrbit 主进程的分组合计。
            // 已运行时 daemon 自带单实例互斥，重复调用安全。
            Process.Start(new ProcessStartInfo
            {
                FileName = "cmd.exe",
                Arguments = "/c start \"\" " + QuotePath(DaemonPath),
                UseShellExecute = false,
                CreateNoWindow = true,
                WorkingDirectory = Path.GetDirectoryName(DaemonPath),
            });
        }
        catch
        {
            // 启动失败（权限/杀软拦截）交由上层回退演示源
            return false;
        }

        // 等待管道就绪（探测即连接，连上就立即释放，正式连接交给调用方）
        var deadline = Environment.TickCount64 + MaxWaitMs;
        while (Environment.TickCount64 < deadline)
        {
            var probe = new IpcLauncherService();
            if (probe.TryConnect()) return true;
            Thread.Sleep(ProbeIntervalMs);
        }
        return false;
    }

    /// <summary>路径加引号（cmd start 的 start 命令要求第一个引号参数是窗口标题，故前补空标题）。</summary>
    private static string QuotePath(string path) => "\"" + path + "\"";
}
