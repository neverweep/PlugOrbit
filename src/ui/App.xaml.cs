using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Linq;

namespace PlugOrbit;

/// <summary>应用入口（对照 WinUI-Gallery 的 App 范式）。</summary>
public partial class App : Application
{
    private Window? _window;

    /// <summary>
    /// 单实例互斥体。命名用 Global 前缀会跨会话共享（远程桌面/多用户下会互相踢），
    /// 这里用 Local，只保证当前用户会话内唯一，符合桌面应用的语义。
    /// </summary>
    private static Mutex? _instanceMutex;

    /// <summary>激活已运行实例时用的窗口类名（MainWindow 的 Title 固定为 PlugOrbit）。</summary>
    private const string WindowTitle = "PlugOrbit";

    public App()
    {
        // 最早的托管执行点：XAML 生成的 Main 第一件事就是 new App()。
        // 在这里落一个标记，才能区分「进程根本没被创建」与「进程起来了但初始化失败」——
        // 不留下这个证据，两种完全不同的故障看起来一模一样（都是“点了没反应”）。
        MarkEntry();

        InitializeComponent();
        UnhandledException += App_UnhandledException;
    }

    /// <summary>写入启动标记（供无人值守诊断使用）。任何异常都必须吞掉，不能影响启动。</summary>
    private static void MarkEntry()
    {
        try
        {
            var dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                   "PlugOrbit");
            Directory.CreateDirectory(dir);
            File.AppendAllText(Path.Combine(dir, "ui-entry.log"),
                               $"[{DateTime.Now:HH:mm:ss.fff}] App ctor pid={Environment.ProcessId}\n");
        }
        catch { }
    }

    /// <summary>
    /// 发声单实例检测。已有实例时把它的主窗口激活到前台并返回 true，
    /// 调用方应立即退出、不再创建窗口。
    ///
    /// 为什么必须有这层保护：托盘单击/双击、右键菜单「显示主窗口」、双击 exe、
    /// 开始菜单快捷方式都各自独立会启动一个进程。没有互斥体时，
    /// 用户连点两下托盘就得到两个主窗口（实测连点 5 次开出 6 个进程），
    /// 每个窗口各持一条 IPC 连接、各自轮询设备，既浪费内存也互相干扰。
    ///
    /// takeover 参数用于「重启交接」：提权/降权重启时新实例可能先于旧实例
    /// 完全退出而启动，此时互斥体仍被旧实例持有。见到 takeover 标记就改为
    /// 等待互斥体释放（最长 10 秒）而不是激活旧窗口后退出 —— 否则新旧实例
    /// 互相退出，应用整个消失。
    /// </summary>
    private static bool ActivateExistingInstance(bool takeover)
    {
        _instanceMutex = new Mutex(initiallyOwned: true, @"Local\PlugOrbit.SingleInstance", out var createdNew);

        if (!createdNew && takeover)
        {
            var deadline = Environment.TickCount64 + 10_000;
            while (!createdNew && Environment.TickCount64 < deadline)
            {
                try
                {
                    createdNew = _instanceMutex.WaitOne(200);
                }
                catch (AbandonedMutexException)
                {
                    // 旧实例异常退出未释放：互斥体所有权已转移给本次等待，视为拿到
                    createdNew = true;
                }
            }
        }

        if (createdNew) return false;

        // 已有实例：找到它的窗口并激活。用枚举找同名顶层窗口（含隐藏窗口：
        // 自启动实例静默托盘），而不是 Process.MainWindowHandle —— 后者对已
        // 最小化的窗口也可能返回 0。
        var existing = FindExistingWindow();
        if (existing != IntPtr.Zero)
        {
            // 隐藏窗口（--minimized 自启动）不能跨进程 ShowWindow：那只会出
            // 「幽灵任务栏按钮」，XAML 内容不渲染。投递注册消息让第一实例自己
            // AppWindow.Show()；可见但最小化的窗口仍走 ShowWindow 还原。
            MainWindow.RequestShow(existing);
            BringToForeground(existing);
        }

        _instanceMutex.Dispose();
        _instanceMutex = null;
        return true;
    }

    [DllImport("shell32.dll")]
    private static extern int SetCurrentProcessExplicitAppUserModelID(
        [MarshalAs(UnmanagedType.LPWStr)] string appId);

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr hWnd, int nCmdShow);

    [DllImport("user32.dll")]
    private static extern bool IsIconic(IntPtr hWnd);

    private delegate bool EnumWindowsProc(IntPtr hWnd, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowsProc cb, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr hWnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowTextLength(IntPtr hWnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowText(IntPtr hWnd, System.Text.StringBuilder sb, int maxCount);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint pid);

    /// <summary>找到属于另一个 PlugOrbit 进程的顶层窗口（含隐藏窗口：自启动实例静默托盘）。</summary>
    private static IntPtr FindExistingWindow()
    {
        var selfPid = (uint)Environment.ProcessId;
        IntPtr found = IntPtr.Zero;

        EnumWindows((h, _) =>
        {
            // 不要求可见：自启动实例的窗口是隐藏的（--minimized），托盘唤起要找到它

            var len = GetWindowTextLength(h);
            if (len <= 0) return true;

            var sb = new System.Text.StringBuilder(len + 1);
            GetWindowText(h, sb, sb.Capacity);
            if (!sb.ToString().Equals(WindowTitle, StringComparison.Ordinal)) return true;

            GetWindowThreadProcessId(h, out var pid);
            // 排除自己（理论上本进程此时还没窗口，但不要假设）
            if (pid == selfPid) return true;

            found = h;
            return false;   // 找到即停
        }, IntPtr.Zero);

        return found;
    }

    /// <summary>把可见实例提到前台：最小化的先还原，再强制抢焦点。
    /// 隐藏窗口的真正显示由 MainWindow.RequestShow 的注册消息完成。</summary>
    private static void BringToForeground(IntPtr hWnd)
    {
        const int SW_RESTORE = 9;
        if (IsIconic(hWnd)) ShowWindow(hWnd, SW_RESTORE);
        SetForegroundWindow(hWnd);
    }

    private void App_UnhandledException(object sender, Microsoft.UI.Xaml.UnhandledExceptionEventArgs e)
    {
        // 记录 XAML/运行时异常到文件，便于无人值守环境下定位崩溃
        try
        {
            var log = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                                   "PlugOrbit", "ui-crash.log");
            Directory.CreateDirectory(Path.GetDirectoryName(log)!);
            File.AppendAllText(log, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] {e.Exception}\n");
        }
        catch { }

        // ---------------------------------------------------------- 可恢复异常：不杀进程
        //
        // 这一条是被实测逼出来的：给 IPC 请求加了 5 秒超时之后，
        // 「daemon 不回应」不再表现为界面卡死，而是超时异常从 DispatcherQueue 回调里逸出，
        // 被 WinRT 包成 stowed exception（事件日志 0xc000027b / combase.dll 800705b4），
        // 进程直接被杀 —— 比原来的卡死更糟。
        //
        // 判据刻意保守，只放行「外部依赖暂时不可用」这一族：
        // 它们由后台服务/管道状态引起，重试可自愈，页面刷新失败也不该终结整个程序。
        // 真正的编程错误（NullReference、InvalidCast、XamlParse…）一律不拦，
        // 否则就把「崩溃」变成了「静默错乱」，那是另一种更坏的失败方式。
        if (IsTransient(e.Exception))
        {
            Helpers.Diag.Log("未处理异常已拦截（外部依赖不可用）：" + e.Exception.GetType().Name
                             + ": " + e.Exception.Message);
            e.Handled = true;
            return;
        }

        e.Handled = false;
    }

    /// <summary>
    /// 判断异常是否属于「外部依赖暂时不可用，可重试自愈」。
    ///
    /// 会沿 InnerException 链逐层查：WinRT 的 stowed exception 会把真实原因裹个两三层，
    /// 只看最外层会漏判（外层往往只是 COMException 或 plain Exception）。
    /// </summary>
    private static bool IsTransient(Exception? ex)
    {
        for (var e = ex; e is not null; e = e.InnerException)
        {
            switch (e)
            {
                // IPC 自己的超时：daemon 没在期限内回应
                case TimeoutException:
                // 管道断开 / daemon 重启过程中
                case IOException:
                // 管道已关闭、句柄失效（IOException 的子类，显式列出以防被上层替换）
                case ObjectDisposedException:
                    return true;
                // COM/WinRT 层：只认「对端不可达」这一组 HRESULT，
                // 不对整个 COMException 放行 —— 否则 COM 层的编程错误也会被吞掉。
                // 命中时立刻返回 true；未命中不能 return false 截断 InnerException 链，
                // 否则外层包装 COMException + 内层 TimeoutException 会被误判为不可恢复。
                case System.Runtime.InteropServices.COMException com
                    when IsTransientHResult(com.HResult):
                    return true;
            }
        }
        return false;
    }

    /// <summary>
    /// 「对端不可达」类 HRESULT 白名单。
    /// 0x800706BA RPC_S_SERVER_UNAVAILABLE、0x800706BE RPC_S_CALL_FAILED、
    /// 0x800706BF RPC_S_CALL_FAILED_DNE、0x8007006D ERROR_PIPE_NOT_CONNECTED、
    /// 0x800700E8 ERROR_NO_DATA、0x800705B4 ERROR_TIMEOUT（实测就是这个值）。
    /// </summary>
    private static bool IsTransientHResult(int hr) => hr switch
    {
        unchecked((int)0x800706BA) => true,
        unchecked((int)0x800706BE) => true,
        unchecked((int)0x800706BF) => true,
        unchecked((int)0x8007006D) => true,
        unchecked((int)0x800700E8) => true,
        unchecked((int)0x800705B4) => true,
        _ => false,
    };

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        var log = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                               "PlugOrbit", "ui-crash.log");
        Directory.CreateDirectory(Path.GetDirectoryName(log)!);
        void Trace(string m)
        {
            // 必须吞异常：多个实例并发启动时 AppendAllText 会因文件被占用抛 IOException，
            // 而 OnLaunched 里任何未处理异常都会让整个应用起不来。
            // 实测日志里已有这种记录（ui-crash.log 中 15:12:18 的 IOException），
            // 于是「启动被自己的诊断代码搞挂」成了真实存在的失败方式。
            try { File.AppendAllText(log, $"[{DateTime.Now:HH:mm:ss}] {m}\n"); }
            catch { }
        }

        // 显式设置 AppUserModelID：非打包 WinUI 3 应用若未设置，任务栏可能继承启动器
        // （资源管理器 / 终端 / 提权帮助程序）的分组与默认图标，导致任务栏图标变默认。
        // 实测发现显式 AUMID 且无对应快捷方式注册时，任务栏反而忽略窗口图标显示
        // 系统默认图标（HL_NO_AUMID=1 可禁用以定位该问题）。
        if (Environment.GetEnvironmentVariable("HL_NO_AUMID") != "1")
        {
            try { SetCurrentProcessExplicitAppUserModelID("PlugOrbit.DesktopApp"); } catch { }
        }

        // 单实例检查必须发生在创建任何窗口 / 建立 IPC 连接之前：
        // 否则第二个实例已经把服务连上、看门狗跑起来，再退出会留下半初始化状态。
        // takeover 标记由提权/降权重启的旧实例留下，指示本实例是「交接来的新实例」。
        var takeover = Elevation.ConsumeTakeoverMarker();
        try
        {
            if (ActivateExistingInstance(takeover))
            {
                Trace("another instance already running; activated it and exiting");
                Environment.Exit(0);
                return;
            }
            Trace("single-instance mutex acquired" + (takeover ? " (takeover)" : ""));
        }
        catch (Exception ex)
        {
            // 互斥体本身出问题不应阻止应用启动，但必须留下证据
            Trace("single-instance check failed: " + ex.Message);
        }

        // 提权重启来的实例带注册参数：此刻已持有管理员令牌，注册免 UAC 任务不再弹 UAC
        try
        {
            Elevation.RegisterIfRequested();
        }
        catch (Exception ex)
        {
            Trace("register elevation task failed: " + ex.Message);
        }

        // 「以管理员运行」开关已开启（免 UAC 任务存在且指向当前 exe）而本实例是
        // 标准权限启动（双击 exe / 开机自启动 / 任务栏）：经计划任务免 UAC 提权重启。
        // 排除交接来的实例 —— 若交接后仍未提权说明任务配置异常，重试会无限循环。
        if (!takeover && Elevation.ShouldAutoElevate())
        {
            Elevation.BeginTakeover();
            if (Elevation.RunElevationTask())
            {
                Trace("relaunching elevated via scheduled task; exiting");
                Environment.Exit(0);
                return;
            }
            Trace("elevation task run failed; continuing unelevated");
        }

        try
        {
            Trace("OnLaunched start");
            L10n.ApplyLanguageOverride();
            Trace("language ok");
            // 服务层的 StateChanged 由后台线程（事件监听/看门狗）触发，
            // 必须封送到 UI 线程再回调页面，否则页面里读控件会跨线程失败。
            // Application 没有 DispatcherQueue 属性，取当前（UI）线程的调度器。
            LauncherServiceProvider.UiQueue = Microsoft.UI.Dispatching.DispatcherQueue.GetForCurrentThread();
            LauncherServiceProvider.Initialize();
            Trace("service ok");
            _window = new MainWindow();
            Trace("window created");
            // 自启动（--minimized）：先激活完成窗口初始化，再立即隐藏进托盘。
            // 开机自启不应弹主窗口打扰用户；从托盘图标或手动双击 exe 打开时正常显示。
            if (Environment.GetCommandLineArgs().Any(
                    a => a.Equals("--minimized", StringComparison.OrdinalIgnoreCase)))
            {
                ((MainWindow)_window).StartMinimized();
                Trace("started minimized (tray)");
            }
            else
            {
                _window.Activate();
            }
            Trace("activated");

            // 托盘「退出程序」联动：daemon 广播 daemon.exiting → UI 关闭主窗口并退出，
            // 且看门狗已停（不再拉起 daemon）。事件可能在后台线程到达，已由服务层
            // 封送到 UI 线程；这里直接关窗即可。
            LauncherServiceProvider.DaemonExited += () =>
            {
                try
                {
                    Trace("daemon exiting; closing UI");
                    if (_window is null) { Environment.Exit(0); return; }
                    try { _window.Close(); } catch { /* 关窗异常仍继续退出 */ }
                    // 窗口关闭后不等待消息循环自然退出：直接结束进程，确保不留孤儿。
                    Environment.Exit(0);
                }
                catch
                {
                    Environment.Exit(0);
                }
            };

            // 订阅当前数据源的 DaemonExiting：统一经服务提供入口触发收尾流程。
            LauncherServiceProvider.Shared.DaemonExiting += LauncherServiceProvider.NotifyDaemonExiting;

            LauncherServiceProvider.StartWatchdog();
            Trace("watchdog started");
            // UI 已提权而 daemon 还是此前标准权限实例留下的：重启 daemon 以继承
            // 管理员令牌，规则触发的服务启停才能真正免 UAC。
            Elevation.EnsureDaemonElevated(m => Trace(m));
        }
        catch (Exception ex)
        {
            Trace("EXCEPTION: " + ex);
            throw;
        }
    }
}
