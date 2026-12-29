using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Controls;

/// <summary>
/// 统一空态组件（EmptyState / 任务书 Phase 3）。
/// 在列表区域中心显示提示文案，可附带「直接新建」入口按钮（任务书：空状态提供直接新建入口）。
/// 用法（XAML）：
///   <controls:HlEmptyState x:Name="TxtNoApp" Text="尚未绑定程序…" ActionText="新建程序"
///                          ActionInvoked="EmptyNewApp_Click" />
/// 代码里只需设置 <see cref="IsEmpty"/>（或直接改 Visibility，与旧 TextBlock 用法兼容）。
/// </summary>
public sealed partial class HlEmptyState : UserControl
{
    public HlEmptyState()
    {
        InitializeComponent();
        Loaded += (_, _) => ApplyText();
    }

    public static readonly DependencyProperty TextProperty =
        DependencyProperty.Register(nameof(Text), typeof(string), typeof(HlEmptyState),
            new PropertyMetadata("", OnTextChanged));

    /// <summary>空态提示文案（中文字面量由 L10n.Translate 统一翻译）。</summary>
    public string Text
    {
        get => (string)GetValue(TextProperty);
        set => SetValue(TextProperty, value);
    }

    private static void OnTextChanged(DependencyObject d, DependencyPropertyChangedEventArgs e)
    {
        if (d is HlEmptyState c) c.ApplyText();
    }

    private void ApplyText()
    {
        if (Root is null) return;
        Root.Text = L10n.Translate(Text ?? "");
    }

    public static readonly DependencyProperty ActionTextProperty =
        DependencyProperty.Register(nameof(ActionText), typeof(string), typeof(HlEmptyState),
            new PropertyMetadata("", OnActionTextChanged));

    /// <summary>可选的新建入口按钮文案（为空则不显示按钮）。</summary>
    public string ActionText
    {
        get => (string)GetValue(ActionTextProperty);
        set => SetValue(ActionTextProperty, value);
    }

    private static void OnActionTextChanged(DependencyObject d, DependencyPropertyChangedEventArgs e)
    {
        if (d is not HlEmptyState c || c.RootAction is null) return;
        var s = e.NewValue as string ?? "";
        c.RootAction.Content = L10n.Translate(s);
        c.RootAction.Visibility = s.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>点击空态「新建」入口时触发，宿主页面负责打开对应表单。</summary>
    public event RoutedEventHandler? ActionInvoked;

    private void RootAction_Click(object sender, RoutedEventArgs e) => ActionInvoked?.Invoke(this, e);

    /// <summary>是否处于空态（true=显示）。</summary>
    public bool IsEmpty
    {
        get => Visibility == Visibility.Visible;
        set => Visibility = value ? Visibility.Visible : Visibility.Collapsed;
    }
}
