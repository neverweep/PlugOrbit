using PlugOrbit.Models;
using Microsoft.UI;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit.Helpers;

/// <summary>
/// 枚举的中文文案与颜色映射。文案与 C++ 侧 RuleEditor.cpp / CustomControls.cpp 保持一致。
/// </summary>
public static class EnumText
{
    // ---------------------------------------------------------------- 条件逻辑

    public static string Logic(LogicOp op) => L10n.Translate(op switch
    {
        LogicOp.And => "全部满足",
        LogicOp.Or => "任一满足",
        LogicOp.Not => "取反",
        _ => "全部满足",
    });

    /// <summary>从下拉框文案反解枚举（同时兼容中英文界面文案）。</summary>
    public static LogicOp ParseLogic(string text) => text.StartsWith("任一") || text.StartsWith("Any") ? LogicOp.Or
        : text.StartsWith("取反") || text.StartsWith("Negate") ? LogicOp.Not : LogicOp.And;

    // ---------------------------------------------------------------- 条件状态

    public static string Condition(ConditionState s) => L10n.Translate(s switch
    {
        ConditionState.Connected => "已连接",
        ConditionState.Disconnected => "已断开",
        ConditionState.AllConnected => "全部已连接",
        ConditionState.AnyConnected => "任一已连接",
        ConditionState.AllDisconnected => "全部已断开",
        ConditionState.Disabled => "已禁用",
        _ => "已连接",
    });

    public static ConditionState ParseCondition(string text) => text switch
    {
        "已断开" or "Disconnected" => ConditionState.Disconnected,
        "全部已连接" or "All connected" => ConditionState.AllConnected,
        "任一已连接" or "Any connected" => ConditionState.AnyConnected,
        "全部已断开" or "All disconnected" => ConditionState.AllDisconnected,
        "已禁用" or "Disabled" => ConditionState.Disabled,
        _ => ConditionState.Connected,
    };

    public static IReadOnlyList<ConditionState> ConditionValues { get; } = new[]
    {
        ConditionState.Connected, ConditionState.Disconnected, ConditionState.Disabled,
    };

    /// <summary>属性匹配条件的扩展状态（全组聚合态不用于属性叶子，避免误导）。</summary>
    public static IReadOnlyList<ConditionState> AttributeConditionValues { get; } = new[]
    {
        ConditionState.Connected, ConditionState.Disconnected, ConditionState.Disabled,
    };

    // ---------------------------------------------------------------- 匹配模式

    public static string MatchModeText(MatchMode m) => L10n.Translate(m switch
    {
        MatchMode.Exact => "精确",
        MatchMode.Wildcard => "通配符",
        MatchMode.Regex => "正则",
        _ => "包含",
    });

    public static MatchMode ParseMatchMode(string text) => text switch
    {
        "精确" or "Exact" => MatchMode.Exact,
        "通配符" or "Wildcard" => MatchMode.Wildcard,
        "正则" or "Regex" => MatchMode.Regex,
        _ => MatchMode.Contains,
    };

    // ---------------------------------------------------------------- 设备分类

    public static IReadOnlyList<DeviceCategory> CategoryValues { get; } = new[]
    {
        DeviceCategory.Network, DeviceCategory.Storage, DeviceCategory.Display, DeviceCategory.Peripheral,
    };

    public static string Category(DeviceCategory c) => DeviceDisplay.CategoryText(c);

    /// <summary>一级分类下的二级分类选项（Unknown 表示「任意」）。</summary>
    public static IReadOnlyList<DeviceType> SubTypes(DeviceCategory c) => c switch
    {
        DeviceCategory.Network => new[] { DeviceType.WiredNetwork, DeviceType.WirelessNetwork },
        DeviceCategory.Storage => new[]
            { DeviceType.UsbFlashDrive, DeviceType.PortableHardDrive, DeviceType.SdCard, DeviceType.Volume },
        DeviceCategory.Display => new[] { DeviceType.Display },
        DeviceCategory.Peripheral => new[]
            { DeviceType.Mouse, DeviceType.Keyboard, DeviceType.Camera, DeviceType.Microphone, DeviceType.Usb, DeviceType.Bluetooth, DeviceType.Pnp },
        _ => Array.Empty<DeviceType>(),
    };

    // ---------------------------------------------------------------- 多实例策略

    public static string Instance(InstancePolicy p) => L10n.Translate(p switch
    {
        InstancePolicy.Skip => "已运行则跳过",
        InstancePolicy.Activate => "激活已有窗口",
        InstancePolicy.NewInstance => "新建实例",
        InstancePolicy.SingleInstance => "保证单实例",
        InstancePolicy.Ask => "询问用户",
        _ => "已运行则跳过",
    });

    public static InstancePolicy ParseInstance(string text) => text switch
    {
        var t when t.StartsWith("激活") || t.StartsWith("Activate") => InstancePolicy.Activate,
        var t when t.StartsWith("新建") || t.StartsWith("New instance") => InstancePolicy.NewInstance,
        var t when t.StartsWith("保证") || t.StartsWith("Single instance") => InstancePolicy.SingleInstance,
        var t when t.StartsWith("询问") || t.StartsWith("Ask user") => InstancePolicy.Ask,
        _ => InstancePolicy.Skip,
    };

    public static IReadOnlyList<InstancePolicy> InstanceValues { get; } = new[]
    {
        InstancePolicy.Skip, InstancePolicy.Activate, InstancePolicy.NewInstance,
        InstancePolicy.SingleInstance, InstancePolicy.Ask,
    };

    // ---------------------------------------------------------------- 断开策略

    public static string Disconnect(DisconnectAction a) => L10n.Translate(a switch
    {
        DisconnectAction.KeepRunning => "保持运行",
        DisconnectAction.CloseApplication => "关闭程序",
        DisconnectAction.NoAction => "不执行动作",
        DisconnectAction.CustomAction => "自定义动作",
        _ => "保持运行",
    });

    public static DisconnectAction ParseDisconnect(string text) => text switch
    {
        var t when t.StartsWith("关闭程序") || t.StartsWith("Close program") => DisconnectAction.CloseApplication,
        var t when t.StartsWith("不执行") || t.StartsWith("Do nothing") => DisconnectAction.NoAction,
        var t when t.StartsWith("自定义") || t.StartsWith("Custom action") => DisconnectAction.CustomAction,
        _ => DisconnectAction.KeepRunning,
    };

    public static IReadOnlyList<DisconnectAction> DisconnectValues { get; } = new[]
    {
        DisconnectAction.KeepRunning, DisconnectAction.CloseApplication,
        DisconnectAction.NoAction, DisconnectAction.CustomAction,
    };

    // ---------------------------------------------------------------- 规则状态徽章

    public static string RuleStatus(Models.RuleStatus s) => L10n.Translate(s switch
    {
        Models.RuleStatus.Active => "运行中",
        Models.RuleStatus.Waiting => "等待中",
        Models.RuleStatus.Matched => "已匹配",
        Models.RuleStatus.Delaying => "延迟中",
        Models.RuleStatus.Executing => "执行中",
        Models.RuleStatus.Error => "错误",
        _ => "已禁用",
    });

    /// <summary>规则状态徽章颜色（对齐 C++ statusColor(RuleStatus)）。</summary>
    public static Brush RuleStatusColor(Models.RuleStatus s) => BrushFor(s switch
    {
        Models.RuleStatus.Active => "#4CAF50",
        Models.RuleStatus.Waiting => "#9E9E9E",
        Models.RuleStatus.Matched or Models.RuleStatus.Delaying or Models.RuleStatus.Executing => "#FFA726",
        Models.RuleStatus.Error => "#EF5350",
        _ => "#757575",
    });

    // ---------------------------------------------------------------- 颜色工具

    /// <summary>
    /// #RRGGBB → SolidColorBrush（按色值缓存）。
    /// 日志行 / 规则徽章 / 应用运行状态在差分刷新时会反复读取同一组固定色，
    /// 复用同一 Brush 实例可避免每次绑定都分配新对象并触发多余的重绘。
    /// </summary>
    private static readonly Dictionary<string, SolidColorBrush> BrushCache = new(StringComparer.Ordinal);

    public static SolidColorBrush BrushFor(string hex)
    {
        lock (BrushCache)
        {
            if (!BrushCache.TryGetValue(hex, out var cached))
            {
                byte R = Convert.ToByte(hex[1..3], 16);
                byte G = Convert.ToByte(hex[3..5], 16);
                byte B = Convert.ToByte(hex[5..7], 16);
                cached = new SolidColorBrush(Windows.UI.Color.FromArgb(0xFF, R, G, B));
                BrushCache[hex] = cached;
            }
            return cached;
        }
    }
}
