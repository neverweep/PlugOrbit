using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Controls;

/// <summary>
/// 顶部操作栏（任务书 Phase 2 EditorToolbar）：
/// 左侧「编辑规则」+ 未保存状态提示；右侧 撤销 / 重做 / 试运行草稿 / 取消 / 保存。
/// 保存为唯一主要强调按钮；撤销/重做轻量图标按钮；试运行次级；取消普通；
/// 无修改时保存禁用、保存时 loading（任务书要求）。
/// 保留原 x:Name（BtnUndo/BtnRedo/BtnDryRunDraft/BtnCancel/BtnSave）供 UIA 与代码兼容。
/// </summary>
public sealed partial class HlEditorToolbar : UserControl
{
    public HlEditorToolbar()
    {
        InitializeComponent();
    }


    /// <summary>内部按钮代理：保持原 x:Name（BtnUndo/BtnRedo/BtnSave 等）在代码与 UIA 中可用。</summary>
    public Button UndoButton => BtnUndo;
    public Button RedoButton => BtnRedo;
    public Button DryRunButton => BtnDryRunDraft;
    public Button CancelButton => BtnCancel;
    public Button SaveButton => BtnSave;

    public event RoutedEventHandler? UndoClicked;
    public event RoutedEventHandler? RedoClicked;
    public event RoutedEventHandler? DryRunClicked;
    public event RoutedEventHandler? CancelClicked;
    public event RoutedEventHandler? SaveClicked;

    /// <summary>快捷键回调（Ctrl+Z / Ctrl+Y）由宿主页面绑定。</summary>
    public event EventHandler? UndoAccelerated;
    public event EventHandler? RedoAccelerated;

    public void SetUndoEnabled(bool enabled) => BtnUndo.IsEnabled = enabled;
    public void SetRedoEnabled(bool enabled) => BtnRedo.IsEnabled = enabled;

    /// <summary>未保存标记：显示在标题旁（任务书：有未保存修改时显示状态提示）。</summary>
    public void SetDirty(bool dirty)
    {
        _dirty = dirty;
        DirtyBadge.Visibility = dirty ? Visibility.Visible : Visibility.Collapsed;
        TxtToolbarStatus.Text = L10n.Translate(dirty
            ? "草稿已修改，保存后立即生效"
            : "配置触发条件与执行链，保存后立即生效");
        BtnSave.IsEnabled = dirty;
    }

    /// <summary>保存中 loading 状态（任务书：保存时提供加载状态）。</summary>
    public void SetSaving(bool saving)
    {
        BtnSave.Content = saving ? L10n.Translate("保存中…") : L10n.Translate("保存");
        BtnSave.IsEnabled = !saving && _dirty;
        SavingRing.IsActive = saving;
        SavingRing.Visibility = saving ? Visibility.Visible : Visibility.Collapsed;
    }

    private bool _dirty;

    private void Undo_Click(object sender, RoutedEventArgs e) => UndoClicked?.Invoke(this, e);
    private void Redo_Click(object sender, RoutedEventArgs e) => RedoClicked?.Invoke(this, e);
    private void DryRun_Click(object sender, RoutedEventArgs e) => DryRunClicked?.Invoke(this, e);
    private void Cancel_Click(object sender, RoutedEventArgs e) => CancelClicked?.Invoke(this, e);
    private void Save_Click(object sender, RoutedEventArgs e) => SaveClicked?.Invoke(this, e);

    private void Undo_Accel(object sender, Microsoft.UI.Xaml.Input.KeyboardAcceleratorInvokedEventArgs args)
    {
        args.Handled = true;
        UndoAccelerated?.Invoke(this, EventArgs.Empty);
    }

    private void Redo_Accel(object sender, Microsoft.UI.Xaml.Input.KeyboardAcceleratorInvokedEventArgs args)
    {
        args.Handled = true;
        RedoAccelerated?.Invoke(this, EventArgs.Empty);
    }
}
