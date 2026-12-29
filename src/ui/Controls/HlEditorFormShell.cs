using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Controls;

/// <summary>
/// 统一编辑页外壳（重构任务书 P0-3 HlEditorFormShell）。
/// 条件 / 程序 / 服务 / 动作四个编辑页共用：标题与提示位置统一、保存/取消按钮位置统一、
/// 校验错误统一在底部提示行显示（不再散落）。表单内容通过 <see cref="Content"/> 注入，
/// 原有字段、校验与数据流全部保留——外壳只承担视觉框架，不碰业务逻辑。
/// 事件：SaveClicked / CancelClicked 由宿主页面接线到原有 TryCommitXxx / ExitEditView 流程。
/// UIA 兼容：SaveId / CancelId 把历史 AutomationId（=原按钮 x:Name，如 BtnActionSave）
/// 设置到外壳内部按钮上，验收脚本与读屏器无需感知外壳重构。
/// </summary>
public sealed partial class HlEditorFormShell : UserControl
{
    public HlEditorFormShell()
    {
        InitializeComponent();
        Loaded += (_, _) => ApplyLocalizedStatics();
    }

    private void ApplyLocalizedStatics()
    {
        // 按钮内容走 L10n（UserControl 不在页面可视化树翻译范围内，Loaded 后翻译一次）
        CancelButton.Content = L10n.Translate("取消编辑");
        SaveButton.Content = L10n.Translate("保存");
    }

    /// <summary>表单内容（宿主把原 Grid 表单体放进来，或直接用 XAML 属性元素注入）。
    /// 命名 FormContent 而非遮蔽 UserControl.Content：避免 XAML 编译器在缺 LocalAssembly 时
    /// 回退到基类 Content 属性、顶掉外壳自身模板。</summary>
    public object? FormContent
    {
        get => ContentHost.Content;
        set => ContentHost.Content = value;
    }

    /// <summary>编辑页标题（如「新建程序」「编辑条件」）。</summary>
    public string FormTitle
    {
        get => TitleText.Text;
        set => TitleText.Text = L10n.Translate(value ?? "");
    }

    /// <summary>标题下方的提示文案（如「填写名称与程序路径后点右上角保存」）。</summary>
    public string FormHint
    {
        get => HintText.Text;
        set => HintText.Text = L10n.Translate(value ?? "");
    }

    /// <summary>底部校验错误提示：空串隐藏，非空红字显示。与 Toast 双轨——表单内错误留在表单。</summary>
    public string FormError
    {
        get => ErrorText.Text;
        set
        {
            ErrorText.Text = L10n.Translate(value ?? "");
            ErrorText.Visibility = string.IsNullOrEmpty(value)
                ? Visibility.Collapsed : Visibility.Visible;
        }
    }

    /// <summary>保存按钮可用性（防重复提交时由宿主关闭）。</summary>
    public bool IsSaveEnabled
    {
        get => SaveButton.IsEnabled;
        set => SaveButton.IsEnabled = value;
    }

    /// <summary>表单脏标记：true 时提示文字转警示色（沿用原 TxtXxxFormHint.Foreground 行为）。</summary>
    public bool FormDirty
    {
        set => HintText.Foreground = Helpers.HlBrush.Get(
            value ? "HlWarningBrush" : "HlSecondaryTextBrush", this);
    }

    /// <summary>保存按钮的 UIA AutomationId（保持重构前的 x:Name，如 BtnActionSave）。</summary>
    public string SaveId
    {
        get => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(SaveButton);
        set
        {
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(SaveButton, value);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(SaveButton, L10n.Translate("保存"));
        }
    }

    /// <summary>取消按钮的 UIA AutomationId（保持重构前的 x:Name，如 BtnActionCancel）。</summary>
    public string CancelId
    {
        get => Microsoft.UI.Xaml.Automation.AutomationProperties.GetAutomationId(CancelButton);
        set
        {
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetAutomationId(CancelButton, value);
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(CancelButton, L10n.Translate("取消编辑"));
        }
    }

    /// <summary>宿主保存回调（接线到原有 TryCommitXxx + ExitEditView 流程）。</summary>
    public event RoutedEventHandler? SaveClicked;

    /// <summary>宿主取消回调（丢弃表单输入并返回列表）。</summary>
    public event RoutedEventHandler? CancelClicked;

    private void SaveButton_Click(object sender, RoutedEventArgs e) => SaveClicked?.Invoke(this, e);
    private void CancelButton_Click(object sender, RoutedEventArgs e) => CancelClicked?.Invoke(this, e);
}
