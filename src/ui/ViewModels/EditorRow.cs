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
    public bool Enabled { get; init; } = true;
    public bool IsGroup { get; init; }
    public int Depth { get; init; }
    public PlugOrbit.Models.ConditionGroup ParentGroup { get; init; } = null!;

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
