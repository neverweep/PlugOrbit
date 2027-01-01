using System.ComponentModel;
using Microsoft.UI.Xaml;

namespace PlugOrbit;

/// <summary>
/// 规则编辑器三个列表共用的行视图模型（public 顶层类型：x:Bind 生成代码要求公开类型，
/// 私有嵌套类无法被 XAML 编译器登记，行内复选框绑定会失效）。
/// 持有真实模型引用、展示文本与条目级启用状态。
/// </summary>
public sealed class EditorRow : INotifyPropertyChanged
{
    public string Kind { get; init; } = "";      // condition / exclude / app / svc
    public object Model { get; init; } = null!;  // ConditionNode / ApplicationConfig / ServiceActionConfig
    public string Text { get; init; } = "";
    /// <summary>悬停显示的实际设备名（原始 DeviceId），与 Text 的友好名互补；空串表示无提示。</summary>
    public string ToolTip { get; init; } = "";
    public bool Enabled { get; init; } = true;
    public bool IsGroup { get; init; }
    public int Depth { get; init; }
    public PlugOrbit.Models.ConditionGroup ParentGroup { get; init; } = null!;
    /// <summary>层级总览用的分类标签（如「程序控制」「启动链 · 阶段 0」）。</summary>
    public string Category { get; init; } = "";
    /// <summary>层级总览用的摘要说明。</summary>
    public string Description { get; init; } = "";
    /// <summary>点击总览行时跳转的页签标识。</summary>
    public string NavigateTag { get; init; } = "overview";
    /// <summary>树形总览：是否为可展开父节点（规则 / 触发条件 / 启动执行链 / 停止执行链 / 执行策略）。</summary>
    public bool IsExpandable { get; init; }
    /// <summary>树形总览：当前是否展开（用于渲染箭头方向）。</summary>
    public bool IsExpanded { get; set; } = true;
    /// <summary>树形总览：唯一节点键（折叠状态记忆用）。</summary>
    public string NodeKey { get; init; } = "";
    /// <summary>链列表（启动/停止执行链）：是否显示行尾拖动手柄（v1.8.2 链可拖动）。</summary>
    public bool ShowDragHandle { get; init; }
    public Visibility DragHandleVisibility => ShowDragHandle ? Visibility.Visible : Visibility.Collapsed;
    /// <summary>
    /// v1.8.2.2：链列表行首是否显示多选复选框（拖动把手所在行显示）。
    /// 总览树/投影列表行不显示（那里没有批量操作入口）；
    /// 启用/禁用改在列表里直接操作后，复选框是多选的载体。
    /// </summary>
    public bool ShowSelectCheckBox { get; init; }
    public Visibility SelectCheckBoxVisibility => ShowSelectCheckBox ? Visibility.Visible : Visibility.Collapsed;
    public Thickness OverviewIndent => new(12 + Depth * 16, 0, 0, 0);

    /// <summary>树形总览：展开按钮是否显示（仅可展开父节点显示）。</summary>
    public Visibility ExpandButtonVisibility => IsExpandable ? Visibility.Visible : Visibility.Collapsed;

    /// <summary>树形总览：展开/折叠箭头字形（展开 E70D 朝下、折叠 E76C 朝右）。
    /// 直接切换字形而非用 UIElement.Rotation：后者的旋转中心默认是 CenterPoint=(0,0,0)，
    /// 展开态旋转 90° 会把箭头甩到按钮左上角并被裁切，切换字形可保证两态形状正确且居中。</summary>
    public string ExpandGlyph => IsExpanded ? "\uE70D" : "\uE76C";

    private bool _isSelected;

    /// <summary>
    /// 行内复选框的绑定目标：批量工具条按此属性统计勾选数；
    /// 列表 SelectionMode=None，选择完全由复选框承载。
    /// </summary>
    public bool IsSelected
    {
        get => _isSelected;
        set
        {
            if (_isSelected == value) return;
            _isSelected = value;
            PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(IsSelected)));
        }
    }

    public event PropertyChangedEventHandler? PropertyChanged;

    public Thickness Indent => new(12 + Depth * 20, 0, 0, 0);
    public Visibility GroupIconVisibility => IsGroup ? Visibility.Visible : Visibility.Collapsed;
    public Visibility DisabledBadgeVisibility => Enabled ? Visibility.Collapsed : Visibility.Visible;
    public double TextOpacity => Enabled ? 1.0 : 0.45;

    /// <summary>ListViewItem 的无障碍名称默认取项对象 ToString()，这里直接暴露行文本。</summary>
    public override string ToString() => Text;
}
