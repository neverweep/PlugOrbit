using System.Runtime.InteropServices;
using PlugOrbit.Services;
using Microsoft.UI;
using Microsoft.UI.Composition.SystemBackdrops;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace PlugOrbit;

/// <summary>
/// 主窗口：Mica 背景 + NavigationView 导航。
/// 导航项 Tag 与页面类名一一对应，选中即导航。
/// </summary>
public sealed partial class MainWindow : Window
{
    [DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadImage(IntPtr hInst, string name, uint type,
        int cx, int cy, uint fuLoad);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr LoadImage(IntPtr hInst, IntPtr name, uint type,
        int cx, int cy, uint fuLoad);

    [DllImport("user32.dll")]
    private static extern IntPtr SendMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    private static extern IntPtr SetClassLongPtr(IntPtr hWnd, int nIndex, IntPtr dwNewLong);

    [DllImport("user32.dll")]
    private static extern bool DestroyIcon(IntPtr hIcon);

    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int index);

    [DllImport("kernel32.dll")]
    private static extern IntPtr GetModuleHandle(string lpModuleName);

    private const uint IMAGE_ICON = 1;
    private const uint LR_LOADFROMFILE = 0x00000010;
    private const uint WM_SETICON = 0x0080;
    private const int SM_CXSMICON = 49;   // 标题栏小图标宽度
    private const int SM_CXICON = 11;     // 标准/任务栏大图标宽度
    private const int GCLP_HICON = -14;
    private const int GCLP_HICONSM = -34;

    /// <summary>加载应用图标供标题栏 / 任务栏 / Alt-Tab 显示。
    /// 三路并举：AppWindow.SetIcon（标题栏）、WM_SETICON（经典路径）、
    /// SetClassLongPtr（类图标兜底）。实测 WinUI 3 窗口上 WM_SETICON 虽然能被
    /// WM_GETICON 读回，但 Explorer 拿到的句柄无效（跨进程 GetIconInfo 失败），
    /// 任务栏因此显示系统默认图标；纯 Win32 窗口同样设置则一切正常——
    /// 类图标是 Explorer 的下一个解析来源，必须补上。</summary>
    /// <summary>类图标句柄必须保持存活：SetClassLongPtr 不复制图标，
    /// 销毁句柄会让类图标失效。存字段防止后续误清理。</summary>
    private IntPtr _clsIconSmall, _clsIconBig;

    /// <summary>exe 内嵌图标资源 ID：dotnet apphost 的默认 GROUP_ICON 固定为
    /// 32512（IDI_APPLICATION），由 ResourceUpdater 原地替换，ID 不变。</summary>
    private static readonly IntPtr[] IconResIds = { (IntPtr)32512, (IntPtr)1 };

    private void SetWindowIcon()
    {
        try
        {
            var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
            var hInst = GetModuleHandle(string.Empty);
            int small = GetSystemMetrics(SM_CXSMICON);
            int big = GetSystemMetrics(SM_CXICON);

            // 1) AppWindow.SetIcon —— WindowsAppSDK 推荐路径（标题栏 + 任务栏）
            var iconPath = Path.Combine(AppContext.BaseDirectory, "PlugOrbit.ico");
            if (File.Exists(iconPath))
                AppWindow.SetIcon(iconPath);

            // 2) 从 exe 内嵌资源加载 GROUP_ICON（32512 → 兼容 1），失败再按路径加载 ico 文件
            IntPtr hSmall = IntPtr.Zero, hBig = IntPtr.Zero;
            foreach (var id in IconResIds)
            {
                hSmall = LoadImage(hInst, id, IMAGE_ICON, small, small, 0);
                hBig = LoadImage(hInst, id, IMAGE_ICON, big, big, 0);
                if (hSmall != IntPtr.Zero && hBig != IntPtr.Zero) break;
            }
            if (File.Exists(iconPath))
            {
                if (hSmall == IntPtr.Zero)
                    hSmall = LoadImage(IntPtr.Zero, iconPath, IMAGE_ICON, small, small, LR_LOADFROMFILE);
                if (hBig == IntPtr.Zero)
                    hBig = LoadImage(IntPtr.Zero, iconPath, IMAGE_ICON, big, big, LR_LOADFROMFILE);
            }

            // 3) 经典 WM_SETICON —— 标题栏 / Alt-Tab（SendMessage 会复制，可释放）
            if (hSmall != IntPtr.Zero)
            {
                SendMessage(hwnd, WM_SETICON, (IntPtr)0, hSmall);
                DestroyIcon(hSmall);
            }
            if (hBig != IntPtr.Zero)
            {
                SendMessage(hwnd, WM_SETICON, (IntPtr)1, hBig);
                DestroyIcon(hBig);
            }

            // 4) 类图标兜底 —— Explorer 在 WM_GETICON 拿不到有效句柄时的下一个解析来源。
            //    SetClassLongPtr 不复制句柄：必须保持存活（存字段），不能 DestroyIcon。
            if (_clsIconSmall == IntPtr.Zero)
                _clsIconSmall = LoadImage(hInst, (IntPtr)32512, IMAGE_ICON, small, small, 0);
            if (_clsIconBig == IntPtr.Zero)
                _clsIconBig = LoadImage(hInst, (IntPtr)32512, IMAGE_ICON, big, big, 0);
            if (File.Exists(iconPath))
            {
                if (_clsIconSmall == IntPtr.Zero)
                    _clsIconSmall = LoadImage(IntPtr.Zero, iconPath, IMAGE_ICON, small, small, LR_LOADFROMFILE);
                if (_clsIconBig == IntPtr.Zero)
                    _clsIconBig = LoadImage(IntPtr.Zero, iconPath, IMAGE_ICON, big, big, LR_LOADFROMFILE);
            }
            if (_clsIconSmall != IntPtr.Zero)
                SetClassLongPtr(hwnd, GCLP_HICONSM, _clsIconSmall);
            if (_clsIconBig != IntPtr.Zero)
                SetClassLongPtr(hwnd, GCLP_HICON, _clsIconBig);
        }
        catch
        {
            // 图标缺失只影响观感，不阻断启动
        }
    }

    /// <summary>全局引用：设置页等需要调用主窗口能力（如主题即时预览）。</summary>
    public static MainWindow? Instance { get; private set; }

    // ---------------------------------------------------------------- 托盘唤起
    // 自启动窗口经 AppWindow.Hide() 隐藏后，跨进程用 ShowWindow(SW_SHOW) 只会产生
    // 「幽灵任务栏按钮」（按钮出现但 XAML 内容不渲染）。正确做法：第二实例投递
    // 注册消息，本实例在子类化窗口过程里收到后由自己调用 AppWindow.Show()。
    private const string ShowMessageName = "PlugOrbit.ShowMainWindow";

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint RegisterWindowMessage(string lpString);

    [DllImport("user32.dll")]
    private static extern bool PostMessage(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [DllImport("comctl32.dll")]
    private static extern bool SetWindowSubclass(IntPtr hWnd, SubclassProc pfnSubclass,
        uint uIdSubclass, IntPtr dwRefData);

    [DllImport("comctl32.dll")]
    private static extern IntPtr DefSubclassProc(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    private delegate IntPtr SubclassProc(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam,
        uint uIdSubclass, IntPtr dwRefData);

    /// <summary>注册消息 ID（RegisterWindowMessage 对同一字符串全系统返回同一值，
    /// 第二实例用它 PostMessage，本实例用它识别）。</summary>
    public static readonly uint ShowMainWindowMessage =
        string.IsNullOrEmpty(ShowMessageName) ? 0 : RegisterWindowMessageSafe(ShowMessageName);

    private static uint RegisterWindowMessageSafe(string name)
    {
        try { return RegisterWindowMessage(name); }
        catch { return 0; }
    }

    /// <summary>必须持有委托引用，防止子类化回调被 GC 回收后崩溃。</summary>
    private SubclassProc _subclassProc = default!;
    private const uint SubclassId = 0x504F;   // 'PO'

    private void InstallShowWindowHook()
    {
        var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
        _subclassProc = WndProcHook;   // 先赋值再注册，避免初始化顺序竞态
        SetWindowSubclass(hwnd, _subclassProc, SubclassId, IntPtr.Zero);
    }

    /// <summary>供其它进程请求显示主窗口：PostMessage(hwnd, ShowMainWindowMessage)。</summary>
    public static void RequestShow(IntPtr hWnd)
    {
        if (ShowMainWindowMessage != 0)
            PostMessage(hWnd, ShowMainWindowMessage, IntPtr.Zero, IntPtr.Zero);
    }

    private IntPtr WndProcHook(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam,
        uint uIdSubclass, IntPtr dwRefData)
    {
        if (msg == ShowMainWindowMessage && ShowMainWindowMessage != 0)
        {
            // 硬件消息线程不是 UI 线程操作点：显示窗口必须回 UI 线程执行
            DispatcherQueue?.TryEnqueue(() =>
            {
                try
                {
                    AppWindow.Show();
                    Activate();
                }
                catch { /* 窗口已销毁等场景静默 */ }
            });
            return IntPtr.Zero;
        }
        return DefSubclassProc(hWnd, msg, wParam, lParam);
    }

    /// <summary>
    /// 自启动静默模式：先激活完成 WinUI 初始化（内容加载、图标、导航就绪），
    /// 再立即隐藏窗口。托盘图标唤起时经 ShowWindow(SW_SHOW) 恢复显示。
    /// </summary>
    public void StartMinimized()
    {
        Activate();
        AppWindow.Hide();
    }

    public MainWindow()
    {
        InitializeComponent();
        Instance = this;

        Title = L10n.T("WindowTitle", "PlugOrbit");
        // 启动时恢复已保存的主题：此前只有设置页即时预览时调用 ApplyTheme，
        // 下次启动从未读回 daemon 配置，导致浅色设置重启后又退回系统深色。
        try
        {
            ApplyTheme(LauncherServiceProvider.Shared.GetSettings().Theme);
        }
        catch (Exception ex)
        {
            Helpers.Diag.Log("读取主题设置失败，使用系统默认：" + ex.Message);
        }

        // 非打包 WinUI 3 无法切换 MRT 语言上下文，改由 L10n 在可视化树就绪后
        // 翻译静态 XAML 文案；页面导航时同样对新页面应用一次。
        // NavigationView 菜单项在 ContentControl 模板之外，可视化树遍历覆盖不到，显式翻译
        foreach (var item in NavView.MenuItems.Concat(NavView.FooterMenuItems))
        {
            if (item is ContentControl navItem && navItem.Content is string navText)
                navItem.Content = L10n.Translate(navText);
        }
        ContentFrame.Navigated += (_, e) =>
        {
            if (e.Content is FrameworkElement page)
                page.Loaded += (_, _) => L10n.ApplyToPage(page);
        };

        // 任务栏 / 标题栏图标：非打包应用需显式按路径加载 ico（exe 旁的 PlugOrbit.ico）
        SetWindowIcon();
        LoadTitleBarIcon();
        // 托盘唤起：其它实例经注册消息请求显示本窗口（AppWindow.Hide 后跨进程
        // ShowWindow 只出幽灵任务栏按钮，必须由本进程 AppWindow.Show）
        InstallShowWindowHook();
        // 首次激活后再重发一次（构造期发送会被 DWM 忽略，标题栏不显示）
        Activated += (s, e) =>
        {
            if (!_iconReapplied)
            {
                _iconReapplied = true;
                SetWindowIcon();
                L10n.ApplyTo(Content as DependencyObject);
            }
        };

        // Mica 背景（Windows 11；不支持时由系统自动回退）
        if (MicaController.IsSupported())
        {
            SystemBackdrop = new MicaBackdrop { Kind = MicaKind.BaseAlt };
        }

        // 任务书：默认窗口 1200×800，最小 1000×650（逻辑像素）。
        // AppWindow 尺寸 API 使用物理像素，需按窗口实际 DPI 换算，
        // 否则在 125%/150% DPI 下逻辑尺寸偏小、内容被挤压。
        float scale = 1.0f;
        try
        {
            var hwnd = WinRT.Interop.WindowNative.GetWindowHandle(this);
            uint dpi = GetDpiForWindow(hwnd);
            if (dpi > 0) scale = dpi / 96f;
        }
        catch { /* 取不到 DPI 时按 100% 处理 */ }

        int Px(int logical) => (int)Math.Round(logical * scale);
        if (AppWindow.Presenter is OverlappedPresenter presenter)
        {
            presenter.PreferredMinimumWidth = Px(1000);
            presenter.PreferredMinimumHeight = Px(650);
        }
        AppWindow.Resize(new SizeInt32(Px(1200), Px(800)));

        // 默认落点：总览页（构造阶段设置，SelectionChanged 会驱动导航）
        NavView.SelectedItem = NavView.MenuItems[0];
    }

    /// <summary>
    /// 自绘标题栏（ExtendsContentIntoTitleBar）里不显示系统图标，必须自画。
    /// XAML 的 ms-appx:/Images/appicon.png 对非打包应用解析失败（图片静默空白），
    /// 改为按文件路径加载 exe 旁的高清 PNG，缺失时回退 ico。
    /// </summary>
    private void LoadTitleBarIcon()
    {
        try
        {
            var baseDir = AppContext.BaseDirectory;
            var pngPath = Path.Combine(baseDir, "PlugOrbit_256.png");
            var icoPath = Path.Combine(baseDir, "PlugOrbit.ico");
            var iconPath = File.Exists(pngPath) ? pngPath : icoPath;
            if (!File.Exists(iconPath)) return;
            AppTitleIcon.Source = new Microsoft.UI.Xaml.Media.Imaging.BitmapImage(new Uri(iconPath));
        }
        catch
        {
            // 图标缺失只影响观感，不阻断启动
        }
    }

    /// <summary>主题即时预览：system / light / dark（对齐 C++ ThemeManager）。</summary>
    public void ApplyTheme(string theme)
    {
        if (Content is FrameworkElement root)
        {
            root.RequestedTheme = theme switch
            {
                "dark" => ElementTheme.Dark,
                "light" => ElementTheme.Light,
                _ => ElementTheme.Default,
            };
        }
    }

    /// <summary>
    /// 首次激活后重发窗口图标：构造期发送的 WM_SETICON 在窗口尚未显示时
    /// 会被 DWM 忽略（实测标题栏无图标），激活后再发一次才能生效。
    /// </summary>
    private bool _iconReapplied;

    private void AppTitleBar_Loaded(object sender, RoutedEventArgs e)
    {
        // 扩展内容到标题栏，并设置拖拽区域
        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);
    }

    /// <summary>
    /// NavigationView 加载完成后显式驱动首次导航。
    /// 构造函数里设置 SelectedItem 时控件模板尚未就绪，SelectionChanged 不一定触发，
    /// 导致 Frame 空白。这里兜底一次；HL_UI_PAGE 测试钩子仅用于逐页截图验收。
    /// </summary>
    private void NavView_Loaded(object sender, RoutedEventArgs e)
    {
        var pageTag = Environment.GetEnvironmentVariable("HL_UI_PAGE");
        if (!string.IsNullOrWhiteSpace(pageTag))
        {
            NavigateTo(pageTag);
            return;
        }
        // 默认进入概览页
        if (NavView.SelectedItem is NavigationViewItem current && current.Tag is string tag)
        {
            NavigateTo(tag);
        }
        else
        {
            ContentFrame.Navigate(typeof(OverviewPage));
        }
    }

    private void NavView_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (_syncingSelection) return;
        if (args.SelectedItem is NavigationViewItem item && item.Tag is string tag)
        {
            NavigateToPage(tag);
        }
    }

    /// <summary>避免在 NavigateTo 中同步 SelectedItem 时再次触发 SelectionChanged。</summary>
    private bool _syncingSelection;

    /// <summary>
    /// 供各页「快捷操作」调用的导航入口：按页面 Tag 同步选中项并直接导航。
    /// 注意：不能只设置 SelectedItem 再等 SelectionChanged 驱动，因为对已选中的项
    /// 再次赋值不会触发事件，会导致 Frame 空白；因此这里始终显式调用 NavigateToPage。
    /// </summary>
    public void NavigateTo(string pageTag)
    {
        var item = NavView.MenuItems.OfType<NavigationViewItem>()
            .Concat(NavView.FooterMenuItems.OfType<NavigationViewItem>())
            .FirstOrDefault(i => i.Tag is string t && t == pageTag);
        if (item is not null && !ReferenceEquals(NavView.SelectedItem, item))
        {
            _syncingSelection = true;
            NavView.SelectedItem = item;
            _syncingSelection = false;
        }
        NavigateToPage(pageTag);
    }

    /// <summary>真正执行 Frame 导航；已在目标页时跳过，避免重复构造页面。</summary>
    private void NavigateToPage(string pageTag)
    {
        var pageType = Type.GetType($"PlugOrbit.{pageTag}", throwOnError: false)
                      ?? Type.GetType($"PlugOrbit.{pageTag}, PlugOrbit", throwOnError: false);
        if (pageType is not null && ContentFrame.CurrentSourcePageType != pageType)
        {
            ContentFrame.Navigate(pageType);
        }
    }
}
