using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Input;

namespace PlugOrbit.Controls;

/// <summary>
/// 统一右侧编辑抽屉（任务书 Phase 3 ConfigEditorDrawer）。
/// 主列表区域 | 右侧编辑抽屉；抽屉是独立覆盖层，不破坏主内容布局。
/// 默认宽度 420px（最小 360，最大 480），小窗口（&lt; 900px 宽）自动切全屏覆盖。
/// 支持关闭按钮与 Esc 关闭；宿主通过 <see cref="Open"/> / <see cref="Close"/> 与
/// <see cref="Body"/> 切换表单内容。
/// </summary>
public sealed partial class HlEditorDrawer : UserControl
{
    public HlEditorDrawer()
    {
        InitializeComponent();
        Loaded += (_, _) => UpdateWidth();
        SizeChanged += (_, _) => UpdateWidth();
    }

    /// <summary>抽屉内容（宿主在打开时把对应表单控件放进来，或直接用 XAML 子元素）。</summary>
    public object? Body
    {
        get => ContentHost.Content;
        set => ContentHost.Content = value;
    }

    /// <summary>抽屉标题（如「新建程序」「编辑程序」）。</summary>
    public string Title
    {
        get => TitleText.Text;
        set => TitleText.Text = L10n.Translate(value ?? "");
    }

    /// <summary>抽屉副标题/提示（如「有未保存的更改」）。</summary>
    public string Hint
    {
        get => HintText.Text;
        set => HintText.Text = L10n.Translate(value ?? "");
    }

    /// <summary>是否打开。</summary>
    public bool IsOpen { get; private set; }

    /// <summary>状态码（1=打开，0=关闭），供外部兼容旧写法判断。</summary>
    public int State => IsOpen ? 1 : 0;

    /// <summary>打开抽屉；<paramref name="focus"/> 为需要聚焦的控件（可选）。</summary>
    public void Open(string title, string hint = "", Control? focus = null)
    {
        Title = title;
        Hint = hint;
        IsOpen = true;
        Visibility = Visibility.Visible;
        UpdateWidth();
        focus?.Focus(FocusState.Programmatic);
    }

    /// <summary>关闭抽屉（不触发保存；由宿主在关闭前决定是否丢弃未保存内容）。</summary>
    public void Close()
    {
        IsOpen = false;
        Visibility = Visibility.Collapsed;
    }

    /// <summary>宿主保存/取消后关闭抽屉的入口（Panel 回调）。</summary>
    public event RoutedEventHandler? CloseRequested;

    private void UpdateWidth()
    {
        if (Root is null) return;
        // 小窗口：全屏覆盖；否则固定 420px（限制 360–480）
        double panelWidth = ActualWidth > 0 ? ActualWidth : 1200;
        if (panelWidth < 900)
        {
            Panel.Width = double.NaN;
            Panel.HorizontalAlignment = HorizontalAlignment.Stretch;
            Scrim.Visibility = Visibility.Visible;
        }
        else
        {
            double w = Math.Clamp(420, 360, 480);
            Panel.Width = w;
            Panel.HorizontalAlignment = HorizontalAlignment.Right;
            Scrim.Visibility = Visibility.Collapsed;
        }
    }

    private void CloseButton_Click(object sender, RoutedEventArgs e) => CloseRequested?.Invoke(this, e);

    private void Scrim_Tapped(object sender, TappedRoutedEventArgs e) => CloseRequested?.Invoke(this, e);

    /// <summary>Esc 关闭（由宿主页面在 KeyDown 里调用 <see cref="HandleEscape"/>）。</summary>
    public bool HandleEscape()
    {
        if (!IsOpen) return false;
        CloseRequested?.Invoke(this, new RoutedEventArgs());
        return true;
    }
}
