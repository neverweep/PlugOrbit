using System.ComponentModel;
using System.Runtime.CompilerServices;
using PlugOrbit.Helpers;
using PlugOrbit.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit;

/// <summary>
/// 设备页单行视图模型（public 顶层类型：x:Bind / x:DataType 生成代码需要公开类型，
/// 私有嵌套类无法被 XAML 编译器登记，导致模板里的绑定与事件全部失效）。
/// 支持原位更新（属性变化只通知变化项），配合设备页单条增量增删移动。
/// </summary>
public sealed class DeviceCardViewModel : INotifyPropertyChanged
{
    public DeviceCardViewModel(DeviceInfo d, bool selected, DeviceMeta? meta)
    {
        Id = d.Identity.Id;
        Update(d, selected, meta);
    }

    public string Id { get; }

    private DeviceInfo _device = null!;
    public DeviceInfo Device { get => _device; private set => Set(ref _device, value); }

    /// <summary>用新的设备快照 / 勾选态 / 元数据原位刷新；值未变化的属性不触发通知。</summary>
    public void Update(DeviceInfo d, bool selected, DeviceMeta? meta)
    {
        Device = d;
        Meta = meta;
        var originalName = d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description;
        Name = meta is { Alias.Length: > 0 } m ? m.Alias : originalName;
        GroupText = meta?.Group ?? "";
        GroupVisibility = string.IsNullOrWhiteSpace(GroupText) ? Visibility.Collapsed : Visibility.Visible;
        TypeText = DeviceDisplay.TypeText(d.Identity.Type);
        StateText = DeviceDisplay.StateText(d.State, d.Ignored);
        StateDot = DeviceDisplay.StateDot(d.State);
        // 类型图标：与首页设备表同一套映射，保证两处视觉一致
        (IconGlyph, IconColor) = DeviceDisplay.TypeIcon(d.Identity.Type);
        Ignored = d.Ignored;
        IsSelected = selected;
        MenuIgnoreText = L10n.Translate(d.Ignored ? "取消忽略此设备" : "忽略此设备");
        DetailText = $"{d.Identity.Description}　VID:{d.Identity.Vid:X4} PID:{d.Identity.Pid:X4}"
                   + DeviceDisplay.AttributeSummary(d)
                   + (d.Identity.Serial.Length > 0 ? $"　SN:{d.Identity.Serial}" : "")
                   + (meta is { Alias.Length: > 0 } ? $"　原名:{originalName}" : "")
                   + $"　最后可见 {d.LastSeen:HH:mm:ss}";
    }

    public DeviceMeta? Meta { get; private set; }

    private string _name = "";
    public string Name { get => _name; private set => Set(ref _name, value); }
    private string _groupText = "";
    public string GroupText { get => _groupText; private set => Set(ref _groupText, value); }
    private Visibility _groupVisibility = Visibility.Collapsed;
    public Visibility GroupVisibility { get => _groupVisibility; private set => Set(ref _groupVisibility, value); }
    private string _typeText = "";
    public string TypeText { get => _typeText; private set => Set(ref _typeText, value); }
    private string _stateText = "";
    public string StateText { get => _stateText; private set => Set(ref _stateText, value); }
    private Brush _stateDot = null!;
    public Brush StateDot { get => _stateDot; private set => Set(ref _stateDot, value); }
    private string _iconGlyph = "\xE71E";
    public string IconGlyph { get => _iconGlyph; private set => Set(ref _iconGlyph, value); }
    private Brush _iconColor = new SolidColorBrush(Microsoft.UI.Colors.Gray);
    public Brush IconColor { get => _iconColor; private set => Set(ref _iconColor, value); }
    private bool _ignored;
    public bool Ignored { get => _ignored; private set => Set(ref _ignored, value); }
    private bool _isSelected;
    public bool IsSelected { get => _isSelected; set => Set(ref _isSelected, value); }
    private string _menuIgnoreText = "";
    public string MenuIgnoreText { get => _menuIgnoreText; private set => Set(ref _menuIgnoreText, value); }
    private string _detailText = "";
    public string DetailText { get => _detailText; private set => Set(ref _detailText, value); }

    public event PropertyChangedEventHandler? PropertyChanged;

    private void Set<T>(ref T field, T value, [CallerMemberName] string? name = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value)) return;
        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
}
