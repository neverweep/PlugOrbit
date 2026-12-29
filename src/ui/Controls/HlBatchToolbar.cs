using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Controls;

/// <summary>
/// 统一批量工具条（任务书 Phase 3 BatchToolbar）。
/// 只有选择至少一个项目时显示（无选择时完全隐藏，不占固定纵向空间）；
/// 通用操作：全选 / 批量禁用 / 批量启用 / 批量删除 / 取消选择；条件额外支持「移入条件组」。
/// 用法（XAML 放在列表上方）：
///   <![CDATA[<controls:HlBatchToolbar x:Name="Bars..." Kind="app" SelectAllClicked="..." … />]]>
/// </summary>
public sealed partial class HlBatchToolbar : UserControl
{
    public HlBatchToolbar()
    {
        InitializeComponent();
        Loaded += (_, _) => ApplyStatic();
    }

    public static readonly DependencyProperty KindProperty =
        DependencyProperty.Register(nameof(Kind), typeof(string), typeof(HlBatchToolbar),
            new PropertyMetadata("app", (d, _) => (d as HlBatchToolbar)?.ApplyStatic()));

    /// <summary>列表类型标识（condition/exclude/app/svc/action），用于 Tag 传给宿主回调。</summary>
    public string Kind
    {
        get => (string)GetValue(KindProperty);
        set => SetValue(KindProperty, value);
    }

    /// <summary>当前选中数量；计数文本实时更新，0 时整条隐藏。宿主通过 <see cref="UpdateCount"/> 刷新。</summary>
    private int _count;

    /// <summary>条件列表额外显示的「移入条件组」按钮（其余列表隐藏）。</summary>
    public bool ShowMoveToGroup
    {
        get => MoveToGroupButton.Visibility == Visibility.Visible;
        set => MoveToGroupButton.Visibility = value ? Visibility.Visible : Visibility.Collapsed;
    }

    public void UpdateCount(int n)
    {
        _count = n;
        Visibility = n > 0 ? Visibility.Visible : Visibility.Collapsed;
        CountText.Text = L10n.Translate($"已选 {n} 项");
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(CountText, CountText.Text);
    }

    /// <summary>供宿主读取的当前选中数。</summary>
    public int SelectedCount => _count;

    // ---- 宿主回调（通过 XAML 事件绑定） ----
    public event RoutedEventHandler? SelectAllInvoked;
    public event RoutedEventHandler? DeselectAllInvoked;
    public event RoutedEventHandler? BatchDisableInvoked;
    public event RoutedEventHandler? BatchEnableInvoked;
    public event RoutedEventHandler? BatchDeleteInvoked;
    public event RoutedEventHandler? MoveToGroupInvoked;

    private void ApplyStatic()
    {
        // 把 Kind 写到各按钮 Tag，宿主点击处理可直接读 Tag；计数初始为 0（隐藏）。
        MoveToGroupButton.Tag = Kind;
        Tag = Kind;
        UpdateCount(_count);
    }

    private void SelectAll_Click(object sender, RoutedEventArgs e) => SelectAllInvoked?.Invoke(this, e);
    private void DeselectAll_Click(object sender, RoutedEventArgs e) => DeselectAllInvoked?.Invoke(this, e);
    private void BatchDisable_Click(object sender, RoutedEventArgs e) => BatchDisableInvoked?.Invoke(this, e);
    private void BatchEnable_Click(object sender, RoutedEventArgs e) => BatchEnableInvoked?.Invoke(this, e);
    private void BatchDelete_Click(object sender, RoutedEventArgs e) => BatchDeleteInvoked?.Invoke(this, e);
    private void MoveToGroup_Click(object sender, RoutedEventArgs e) => MoveToGroupInvoked?.Invoke(this, e);
}
