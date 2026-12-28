namespace PlugOrbit.Services;

/// <summary>
/// 全局数据源门面：启动时优先连接 daemon（IPC），不可达则主动唤起 daemon 再连；
/// 仍不可达才回退演示源。页面统一通过 <see cref="Shared"/> 取数，不感知具体实现。
/// </summary>
public static class LauncherServiceProvider
{
    private static readonly object _watchdogLock = new();
    private static System.Threading.Timer? _watchdog;
    private static bool _watchdogBusy;

    public static ILauncherService Shared { get; private set; } = DemoLauncherService.Instance;

    private static bool _daemonExiting;

    /// <summary>daemon 已主动要求退出：UI 正在收尾，看门狗不得再拉起任何后台服务。</summary>
    public static bool IsDaemonExiting => _daemonExiting;

    /// <summary>
    /// 收到 daemon 主动退出（托盘「退出程序」）时调用：标记后停掉看门狗、
    /// 再通知 Interop 层退出主程序。由启动装配时订阅 daemon.exiting 触发；
    /// 入口幂等，重复到达不会重复退出。
    /// </summary>
    public static void NotifyDaemonExiting()
    {
        if (_daemonExiting) return;
        _daemonExiting = true;
        StopWatchdog();
        // 订阅者是 App/MainWindow（窗口对象必须在其创建线程即 UI 线程上关闭/退出）：
        // 事件监听线程调用本方法时，必须把退出动作封送回 UI 线程。
        RunOnUi(() =>
        {
            try { DaemonExited?.Invoke(); }
            catch { /* App 退出回调异常不抛出 */ }
        });
    }

    /// <summary>UI 进程需要整体退出（托盘退出联动）：App/MainWindow 订阅后关闭窗口并退出。</summary>
    public static event System.Action? DaemonExited;

    /// <summary>
    /// 卸载流程专用：先占位「退出中」并停看门狗，使随后 daemon 的 daemon.exiting
    /// 推送不再触发 <see cref="DaemonExited"/> 自动退出（否则当前离线界面打断清理），
    /// 由卸载流程自行完成清理后再退出界面。
    /// </summary>
    public static void BeginUninstallShutdown()
    {
        _daemonExiting = true;
        System.Threading.Thread.MemoryBarrier();
        StopWatchdog();
    }

    /// <summary>停止看门狗定时器（UI 退出收尾、避免再拉起 daemon）。</summary>
    public static void StopWatchdog()
    {
        lock (_watchdogLock)
        {
            var t = _watchdog;
            _watchdog = null;
            try { t?.Dispose(); } catch { /* 定时器取消异常忽略 */ }
        }
    }

    /// <summary>UI 线程调度器：页面订阅 StateChanged 后直接读写控件，服务层必须把回调
    /// 封送回 UI 线程（事件监听线程 / 定时器线程触发时不能直接调用）。</summary>
    public static Microsoft.UI.Dispatching.DispatcherQueue? UiQueue { get; set; }

    /// <summary>把回调投递到 UI 线程；未设置调度器（单元测试等场景）时直接执行。</summary>
    public static void RunOnUi(System.Action action)
    {
        var q = UiQueue;
        if (q is null) { action(); return; }
        q.TryEnqueue(() =>
        {
            try { action(); } catch { /* 回调异常不得拖垮 UI 队列 */ }
        });
    }

    /// <summary>IPC 数据源实例（连接成功时与 Shared 相同，否则为 null）。</summary>
    public static IpcLauncherService? Ipc { get; private set; }

    /// <summary>是否已连接 daemon（演示源运行时为 false）。</summary>
    public static bool UsingDaemon => Ipc is not null && Ipc.DaemonConnected;

    /// <summary>启动流程日志（诊断「为什么看到演示数据」）。</summary>
    public static string StartupTrace { get; private set; } = "";

    /// <summary>App 启动时调用：探测 daemon → 唤起 → 重连，决定最终数据源。</summary>
    public static void Initialize()
    {
        var trace = new System.Text.StringBuilder();

        // 用户主动打开主界面即视为“需要后台服务”，撤销托盘退出标记。
        DaemonLauncher.ClearStopMarker();

        var ipc = new IpcLauncherService();
        if (ipc.TryConnect())
        {
            trace.Append("daemon 已在运行，直接接入。");
            Adopt(ipc, trace);
            return;
        }

        // daemon 未运行：主动唤起同目录 PlugOrbit.Daemon.exe
        trace.Append("daemon 未运行，尝试唤起… ");
        if (DaemonLauncher.EnsureRunning())
        {
            ipc = new IpcLauncherService();
            if (ipc.TryConnect())
            {
                trace.Append("唤起成功，已接入。");
                Adopt(ipc, trace);
                return;
            }
            trace.Append("唤起后管道仍未就绪。");
        }
        else
        {
            trace.Append("唤起失败（找不到 daemon 或启动被拦截）。");
        }

        Ipc = null;
        Shared = DemoLauncherService.Instance;
        trace.Append("回退演示数据源。");
        StartupTrace = trace.ToString();
    }

    /// <summary>启动后台守护：进程崩溃/管道断开时尝试恢复，托盘主动退出时不重启。</summary>
    public static void StartWatchdog()
    {
        if (_watchdog is not null) return;
        _watchdog = new System.Threading.Timer(_ => OnWatchdogTick(), null, 5000, 3000);
    }

    private static void OnWatchdogTick()
    {
        if (_watchdogBusy) return;
        lock (_watchdogLock)
        {
            if (_watchdogBusy) return;
            _watchdogBusy = true;
        }
        try
        {
            if (_daemonExiting) return;
            var ipc = Ipc;
            if (ipc is not null && ipc.ResyncIfNeeded()) return;
            if (ipc is not null && ipc.Ping()) return;   // daemon 存活且无需重同步

            if (_daemonExiting) return;   // Ping 期间可能已收到退出通知
            if (DaemonLauncher.IsStopRequested()) return;
            if (ipc is not null && ipc.DaemonConnected) return;

            // 崩溃或管道僵死：重新拉起并接入，随后拉全量快照。
            if (!DaemonLauncher.EnsureRunning()) return;
            var fresh = new IpcLauncherService();
            if (!fresh.TryConnect()) return;
            var trace = new System.Text.StringBuilder(StartupTrace);
            trace.Append("看门狗已恢复 daemon 连接。");
            Adopt(fresh, trace);
            fresh.ResyncIfNeeded();
        }
        catch
        {
            // 守护线程不得把异常抛给定时器线程；下一次 tick 再试。
        }
        finally
        {
            _watchdogBusy = false;
        }
    }

    private static void Adopt(IpcLauncherService ipc, System.Text.StringBuilder trace)
    {
        // 释放被替换实例的管道与事件线程，避免看门狗每次恢复都泄漏两条管道。
        var old = Ipc;
        if (!ReferenceEquals(old, ipc)) old?.MarkDisconnected();
        Ipc = ipc;
        Shared = ipc;
        StartupTrace = trace.ToString();
        RegisterDeviceNameResolver(ipc);
    }

    /// <summary>
    /// 注册 设备Id → 显示名 解析器：条件树/规则列表把裸 DeviceId 渲染成友好名称。
    /// 走 IpcLauncherService 的版本化字典缓存（O(1)），别名优先，其次 FriendlyName，
    /// 再次 Description；找不到设备返回 null，由 RuleDisplay 回退裸 Id。
    /// </summary>
    private static void RegisterDeviceNameResolver(IpcLauncherService ipc)
    {
        RuleDisplay.DeviceNameResolver = deviceId =>
        {
            try { return ipc.ResolveDeviceName(deviceId); }
            catch { return null; }    // 解析失败一律回退裸 Id，不影响条件展示
        };
    }
}
