using System.Reflection;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;

namespace PlugOrbit;

/// <summary>
/// 关于页：展示版本与架构信息，并实时显示 Daemon 连接状态。
/// </summary>
public sealed partial class AboutPage : Page
{
    private readonly ILauncherService _service;

    public AboutPage()
    {
        InitializeComponent();
        _service = LauncherServiceProvider.Shared;
        // 版本号从程序集读取，避免 XAML 硬编码与 CMake / manifest / rc 不同步；
        // 「版本 」前缀取自双语资源，英文界面显示「Version 」。
        var ver = Assembly.GetExecutingAssembly().GetName().Version;
        TxtVersion.Text = L10n.T("版本 ") + (ver is null ? "1.0.3" : ver.ToString(3));
        LoadAppIcon();
        UpdateStatus();
        _service.StateChanged += OnStateChanged;
        Loaded += AboutPage_Loaded;
        Unloaded += AboutPage_Unloaded;
    }

    /// <summary>
    /// 加载 exe 同目录的应用标识图。优先 PlugOrbit_256.png（高清位图），
    /// 缺失时回退 PlugOrbit.ico —— BitmapImage 解码多尺寸 ico 时常取到 32px 小帧，
    /// 拉伸到 56px 显示会发虚（用户反馈「关于里的图标不是高清的」即此问题）。
    /// 非打包应用没有 ms-appx 资源根，必须走文件路径。
    /// </summary>
    private void LoadAppIcon()
    {
        try
        {
            var baseDir = AppContext.BaseDirectory;
            var pngPath = System.IO.Path.Combine(baseDir, "PlugOrbit_256.png");
            var icoPath = System.IO.Path.Combine(baseDir, "PlugOrbit.ico");
            var iconPath = System.IO.File.Exists(pngPath) ? pngPath : icoPath;
            if (!System.IO.File.Exists(iconPath)) return;
            ImgAppIcon.Source = new BitmapImage(new Uri(iconPath));
        }
        catch
        {
            // 图标加载失败不影响页面其余内容
        }
    }

    private void AboutPage_Loaded(object sender, RoutedEventArgs e) => UpdateStatus();

    private void AboutPage_Unloaded(object sender, RoutedEventArgs e)
    {
        _service.StateChanged -= OnStateChanged;
    }

    private void OnStateChanged() => DispatcherQueue.TryEnqueue(UpdateStatus);

    private void UpdateStatus()
    {
        var connected = _service.DaemonConnected;
        TxtDaemonStatus.Text = L10n.Translate(connected ? "已连接" : "未连接");
        StatusDot.Fill = connected
            ? Helpers.HlBrush.Get("HlSuccessBrush", this)
            : Helpers.HlBrush.Get("HlErrorBrush", this);
    }
}
