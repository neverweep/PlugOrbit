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

    /// <summary>托盘主动退出标记；看门狗看到它时不再重启 daemon。</summary>
    private static string StopMarkerPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "PlugOrbit", "daemon.stop-requested");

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

        try
        {
            // daemon 是无窗口托盘程序，直接启动；已运行时其单实例互斥会让新进程自行退出
            Process.Start(new ProcessStartInfo
            {
                FileName = DaemonPath,
                UseShellExecute = false,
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
}
