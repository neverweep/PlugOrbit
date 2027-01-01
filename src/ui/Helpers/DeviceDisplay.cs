using System.ComponentModel;
using System.Runtime.CompilerServices;
using PlugOrbit.Models;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit.Helpers;

/// <summary>设备状态 → 状态点颜色 / 文案 / 文字颜色的统一映射（总览、设备页共用）。</summary>
public static class DeviceDisplay
{
    public static string TypeText(DeviceType type) => type switch
    {
        DeviceType.Usb => "USB",
        DeviceType.Bluetooth => "蓝牙",
        DeviceType.Display => "显示器",
        DeviceType.Pnp => "PnP",
        DeviceType.WiredNetwork => "有线网络",
        DeviceType.WirelessNetwork => "无线网络",
        DeviceType.UsbFlashDrive => "U盘",
        DeviceType.PortableHardDrive => "移动硬盘",
        DeviceType.SdCard => "SD卡",
        DeviceType.Volume => "逻辑卷",
        DeviceType.Mouse => "鼠标",
        DeviceType.Keyboard => "键盘",
        DeviceType.Camera => "摄像头",
        DeviceType.Microphone => "麦克风",
        DeviceType.Speaker => "音频输出",
        DeviceType.AudioInput => "音频输入",
        _ => "未知",
    };

    /// <summary>一级分类文本（设备页筛选/规则编辑器用）。</summary>
    public static string CategoryText(DeviceCategory c) => c switch
    {
        DeviceCategory.Network => "网络",
        DeviceCategory.Storage => "存储",
        DeviceCategory.Display => "显示器",
        DeviceCategory.Peripheral => "外设",
        _ => "未知",
    };

    /// <summary>由二级分类派生一级分类（与 C++ CategoryOfType 一致）。</summary>
    public static DeviceCategory CategoryOf(DeviceType t) => t switch
    {
        DeviceType.WiredNetwork or DeviceType.WirelessNetwork => DeviceCategory.Network,
        DeviceType.UsbFlashDrive or DeviceType.PortableHardDrive
            or DeviceType.SdCard or DeviceType.Volume => DeviceCategory.Storage,
        DeviceType.Display => DeviceCategory.Display,
        _ => DeviceCategory.Peripheral,
    };

    /// <summary>类别属性摘要（设备卡详情行追加显示）：存储卷标/盘符/容量、无线 SSID 等。</summary>
    public static string AttributeSummary(DeviceInfo d)
    {
        var parts = new List<string>();
        string Get(string k) => d.Attributes.TryGetValue(k, out var v) ? v : "";
        switch (CategoryOf(d.Identity.Type))
        {
        case DeviceCategory.Storage:
            if (Get("volume_label").Length > 0) parts.Add("卷标 " + Get("volume_label"));
            if (Get("drive_letter").Length > 0) parts.Add("盘符 " + Get("drive_letter"));
            if (Get("capacity_text").Length > 0) parts.Add("容量 " + Get("capacity_text"));
            break;
        case DeviceCategory.Network:
            if (Get("ssid").Length > 0) parts.Add("SSID " + Get("ssid"));
            if (Get("ip").Length > 0) parts.Add("IP " + Get("ip"));
            break;
        case DeviceCategory.Display:
            if (Get("model").Length > 0) parts.Add("型号 " + Get("model"));
            break;
        }
        return parts.Count > 0 ? "　" + string.Join("　", parts) : "";
    }

    public static string StateText(DeviceState state, bool ignored = false) => L10n.Translate(state switch
    {
        DeviceState.Connected => "已连接",
        DeviceState.Disconnected => "断开",
        DeviceState.Disabled => "已禁用",
        _ => ignored ? "已忽略" : "未知",
    });

    public static Brush StateDot(DeviceState state) => state switch
    {
        DeviceState.Connected => brush("#6CCB5F"),
        DeviceState.Disconnected => brush("#C42B1C"),
        DeviceState.Disabled => brush("#9D9D9D"),
        _ => brush("#8A8A8A"),
    };

    public static Brush StateBrush(DeviceState state) => StateDot(state);

    /// <summary>
    /// 设备类型 → (Segoe MDL2 字形, 图标色)。
    /// 首页设备表与设备页列表共用同一份映射，避免两处各写一套而逐渐分叉。
    ///
    /// 字形码经过「渲染到本机字体后目视核对」，不是凭记忆写的 ——
    /// 曾经用过 E71B(Link)、E706(Brightness)、E739(Checkbox)、E75A(SIPUndock)，
    /// 它们与「网络/无线/鼠标/键盘」毫无关系，页面上的图标因此全是错的；
    /// 而 E72F 在 MDL2 里根本未定义（渲染成空白）。
    /// 下面每个码都已确认形状：
    ///   E839 Ethernet（网口） / E701 Wifi / E702 Bluetooth
    ///   E88E USB（U盘外形） / E7F1 SDCard / E965 MediaStorageTower（磁盘阵列）
    ///   E7F4 TVMonitor / E962 Mouse / E765 Keyboard
    ///   E722 Camera / E720 Microphone / E957 Sensor / E9CE Unknown（问号）
    /// </summary>
    public static (string Glyph, Brush Color) TypeIcon(DeviceType t) => t switch
    {
        DeviceType.WiredNetwork => ("\xE839", brush("#4E9BF5")),        // 网口：冷蓝
        DeviceType.WirelessNetwork => ("\xE701", brush("#38BDF8")),     // WiFi：亮蓝
        DeviceType.Bluetooth => ("\xE702", brush("#60A5FA")),           // 蓝牙：蓝
        DeviceType.UsbFlashDrive => ("\xE88E", brush("#4ADE80")),       // U盘：绿
        DeviceType.PortableHardDrive => ("\xE965", brush("#2DD4BF")),   // 移动硬盘：青绿
        DeviceType.SdCard => ("\xE7F1", brush("#A3E635")),              // SD卡：黄绿
        DeviceType.Volume => ("\xE958", brush("#86EFAC")),              // 逻辑卷：浅绿
        DeviceType.Display => ("\xE7F4", brush("#FB923C")),             // 显示器：橙
        DeviceType.Mouse => ("\xE962", brush("#C084FC")),               // 鼠标：紫
        DeviceType.Keyboard => ("\xE765", brush("#A78BFA")),            // 键盘：淡紫
        DeviceType.Camera => ("\xE722", brush("#22D3EE")),              // 摄像头：青
        DeviceType.Microphone => ("\xE720", brush("#F87171")),          // 麦克风：红
        DeviceType.Speaker => ("\xE7F5", brush("#FBBF24")),            // 音频输出：黄
        DeviceType.AudioInput => ("\xE720", brush("#FB923C")),         // 音频输入：橙
        DeviceType.Usb => ("\xE88E", brush("#94A3B8")),                 // 通用USB：灰蓝
        DeviceType.Pnp => ("\xE957", brush("#94A3B8")),                 // PnP：灰蓝
        _ => ("\xE9CE", brush("#94A3B8")),                              // 未知：问号
    };

    /// <summary>统一走全局 Brush 缓存（EnumText.BrushFor）：同一色值恒返回同一实例，
    /// 保证 DeviceRowViewModel 的 Set(ref _stateDot, ...) 在状态未变时不触发无效重绘。</summary>
    private static SolidColorBrush brush(string hex) => EnumText.BrushFor(hex);
}

/// <summary>
/// 总览页设备行的轻量视图模型。
/// 可原位更新（配合 ListDiff）：属性变化走 INotifyPropertyChanged，
/// 列表差分时不重建行容器，只刷新真正变化的显示值。
/// </summary>
public class DeviceRowViewModel : INotifyPropertyChanged
{
    public DeviceRowViewModel(DeviceInfo d)
    {
        Device = d;
        Update(d);
    }

    public DeviceInfo Device { get; }

    /// <summary>实际设备名（原始 DeviceId），供名称悬停 ToolTip 显示。</summary>
    public string RawId => Device.Identity.Id;

    /// <summary>用新的设备快照刷新显示值；值未变化的属性不触发通知。</summary>
    public void Update(DeviceInfo d)
    {
        Name = d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description;
        TypeText = DeviceDisplay.TypeText(d.Identity.Type);
        CategoryText = DeviceDisplay.CategoryText(DeviceDisplay.CategoryOf(d.Identity.Type));
        StateText = DeviceDisplay.StateText(d.State, d.Ignored);
        StateDot = DeviceDisplay.StateDot(d.State);
        StateBrush = DeviceDisplay.StateBrush(d.State);
        // 按设备类型分配图标与深浅色（映射集中在 DeviceDisplay.TypeIcon，两页共用）
        (IconGlyph, IconColor) = DeviceDisplay.TypeIcon(d.Identity.Type);
    }

    private string _name = "";
    public string Name { get => _name; private set => Set(ref _name, value); }
    private string _typeText = "";
    public string TypeText { get => _typeText; private set => Set(ref _typeText, value); }
    private string _categoryText = "";
    public string CategoryText { get => _categoryText; private set => Set(ref _categoryText, value); }
    private string _iconGlyph = "\xE71E"; // 默认设备图标（通用）
    public string IconGlyph { get => _iconGlyph; private set => Set(ref _iconGlyph, value); }
    private Brush _iconColor = new SolidColorBrush(Microsoft.UI.Colors.Gray);
    public Brush IconColor { get => _iconColor; private set => Set(ref _iconColor, value); }
    private string _stateText = "";
    public string StateText { get => _stateText; private set => Set(ref _stateText, value); }
    private Brush _stateDot = null!;
    public Brush StateDot { get => _stateDot; private set => Set(ref _stateDot, value); }
    private Brush _stateBrush = null!;
    public Brush StateBrush { get => _stateBrush; private set => Set(ref _stateBrush, value); }

    public event PropertyChangedEventHandler? PropertyChanged;

    private void Set<T>(ref T field, T value, [CallerMemberName] string? name = null)
    {
        if (Equals(field, value)) return;
        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
}

/// <summary>
/// 日志文案显示层翻译：daemon 日志原文保持英文规范短语（落盘/IPC/搜索/导出
/// 全链路不动，机器可解析），仅在 UI 显示时翻译为当前界面语言。
///
/// 翻译查找顺序：
///   1. resw 整串精确键（Log.Txt.<原文>）——完整短语；
///   2. resw 片段键（Log.Frag.<原文>）——动态拼接文案里的规范片段，
///      长片段优先替换，避免 "Device connected. Close app..." 被
///      "Device connected" 短片段截断错译；
///   3. 均未命中 → 原样返回（错误详情、路径、设备名等自由文本不破坏）。
///
/// 多语言扩展：新增语言只需在 lang/&lt;culture&gt;/Resources.resw 补同键词条，
/// 本机制与 L10n 主体系一致，无需改代码。
/// </summary>
public static class LogPhrases
{
    /// <summary>整串精确翻译：命中键返回译文，否则原样返回。</summary>
    public static string T(string text)
    {
        if (string.IsNullOrEmpty(text)) return text ?? "";
        var key = "Log.Txt." + text;
        var v = L10n.T(key, null);
        // L10n.T 未命中返回 [Missing translation]，视为无词条
        return v == "[Missing translation]" || string.IsNullOrEmpty(v) ? text : v;
    }

    /// <summary>
    /// 片段翻译：动态拼接文案（如 "Device connected. Close app \"x\"?"）里
    /// 的规范英文片段替换为译文；数据段（路径/PID/设备名）原样保留。
    /// 长片段优先，防止短片段先命中破坏长短语。
    /// v1.8.2.2：先查整串 Log.Txt.&lt;原文&gt; —— result 列存在裸词原文
    /// （connected / disconnected），它们无句点空格，片段键
    /// （Log.Frag.Device connected. ）永远匹配不上；裸词整串键已在
    /// resw（Log.Txt.connected 等），此处打通即可翻译。
    /// </summary>
    public static string TFrag(string text)
    {
        if (string.IsNullOrEmpty(text)) return text ?? "";
        // 整串精确命中优先（裸词与含标点的整串文案都覆盖）
        var whole = T(text);
        if (!ReferenceEquals(whole, text)) return whole;
        // 词条表从 resw 收集：键为 Log.Frag.<英文片段>；长片段优先。
        var frags = FragTable();
        var s = text;
        foreach (var kv in frags)
        {
            if (s.Contains(kv.Key, StringComparison.Ordinal))
                s = s.Replace(kv.Key, kv.Value, StringComparison.Ordinal);
        }
        return s;
    }

    // 片段表缓存（语言重启生效，无需失效逻辑）
    private static List<KeyValuePair<string, string>>? _fragCache;

    private static List<KeyValuePair<string, string>> FragTable()
    {
        if (_fragCache is not null) return _fragCache;
        var list = new List<KeyValuePair<string, string>>();
        // resw 无前缀枚举 API，改从 L10n 暴露的词条表扫描 Log.Frag. 前缀
        foreach (var kv in L10n.AllEntries())
        {
            if (kv.Key.StartsWith("Log.Frag.", StringComparison.Ordinal))
            {
                var frag = kv.Key["Log.Frag.".Length..];
                if (frag.Length > 0) list.Add(new(frag, kv.Value));
            }
        }
        list.Sort((a, b) => b.Key.Length.CompareTo(a.Key.Length));   // 长片段优先
        _fragCache = list;
        return _fragCache;
    }
}

/// <summary>
/// 日志行的轻量视图模型（总览页「最近事件」与日志页共用同一份实现）。
///
/// 历史教训：此 VM 曾经存在两个同名副本（一个在 PlugOrbit，一个在 PlugOrbit.Helpers）。
/// C# 名字解析优先取「当前命名空间」，导致总览页实际用的是日志页那份，
/// 而总览页 XAML 绑定的是 Action/Result —— {Binding} 是运行时反射，
/// 属性不存在时静默绑成 null，于是「事件」「结果」两列整列为空且不报错。
/// 现在只保留这一份，属性名两侧统一（ActionText 供日志页 x:Bind，Action 供总览页 {Binding}）。
/// </summary>
public class LogRowViewModel
{
    public LogRowViewModel(LogEntry l)
    {
        // 日志保留期可跨天：时间必须带年月日，否则跨天记录无法区分（EventGhost Log.py 同样带日期）
        TimeText = l.Time.ToString("yyyy-MM-dd HH:mm:ss");
        Action = l.Action;
        Result = l.Result;
        Device = l.Device;
        Rule = l.Rule;
        Entry = l;
        // 差分键在这里算一次（原先每次刷新对每一行重新拼接四个字段的字符串）。
        DiffKey = $"{l.Time.Ticks}|{l.Action}|{l.Result}|{l.Device}";
        LevelText = LevelName(l.Level);
        // v1.8.3 性能优化：显示层翻译结果在构造时算一次，避免列表绑定时每行反复
        // 遍历 LogPhrases 片段表（500 行 × 多个属性 × 每次刷新）。语言切换需重启生效。
        ActionText = LogPhrases.T(Action);
        ResultText = LogPhrases.TFrag(Result);
        ResultDisplay = ResultText;
        EventTitle = !string.IsNullOrEmpty(Action)
            ? ActionText : LevelText + L10n.T("Log.MessageSuffix", "消息");
        DeviceText = string.IsNullOrEmpty(Device) ? "" : L10n.T("Log.DevicePrefix", "设备：") + Device + "  ";
        RuleText = string.IsNullOrEmpty(Rule) ? "" : L10n.T("Log.RulePrefix", "规则: ") + Rule;
        // 结果文字着色：失败/错误用错误色，成功/完成用成功色，其余保持次要文字色。
        // daemon 日志自 v2 起为英文规范文案，同时保留中文关键字以兼容历史日志。
        // 用固定色而非 Converter：Converter 需要额外注册资源，缺失会在解析期崩溃。
        var resultLower = l.Result.ToLowerInvariant();
        var isError = resultLower.Contains("fail") || resultLower.Contains("error")
                   || resultLower.Contains("except") || resultLower.Contains("无法")
                   || l.Result.Contains("失败") || l.Result.Contains("错误") || l.Result.Contains("异常");
        var isSuccess = resultLower.Contains("success") || resultLower.Contains("complete")
                     || l.Result.Contains("成功") || l.Result.Contains("完成");
        ResultBrush = isError
            ? DeviceDisplay.StateDot(DeviceState.Disconnected)
            : isSuccess
                ? DeviceDisplay.StateDot(DeviceState.Connected)
                : DeviceDisplay.StateDot(DeviceState.Unknown);
    }

    // ---- 通用字段（Action/Result 保留 daemon 英文原文：搜索/过滤/差分键
    //      都吃原文；翻译只在显示属性 ActionText/ResultText/EventTitle 做）----
    public string TimeText { get; }
    public string Action { get; }
    public string Result { get; }
    public string LevelText { get; }
    public string Device { get; }
    public string Rule { get; }
    public LogEntry Entry { get; }

    /// <summary>日志等级展示文案（随界面语言切换，历史遗留中文等级同样映射）。</summary>
    private static string LevelName(int level) => level switch
    {
        0 => L10n.T("Log.Level.Error", "错误"),
        1 => L10n.T("Log.Level.Warning", "警告"),
        3 => L10n.T("Log.Level.Debug", "调试"),
        _ => L10n.T("Log.Level.Info", "信息"),
    };

    /// <summary>列表差分键（时间 + 内容）：日志没有唯一 Id，构造时预计算以避免每次刷新重复拼接。</summary>
    public string DiffKey { get; }

    /// <summary>结果文字颜色（成功绿 / 失败红 / 其它中性灰）。</summary>
    public Brush ResultBrush { get; }

    // ---- 日志页专用展示字段（显示层翻译：原文不动，译文在构造时预计算）----
    public string ActionText { get; }
    public string ResultText { get; }
    public string DeviceText { get; }

    /// <summary>总览页结果列显示文案（片段翻译；ToolTip 同源）。</summary>
    public string ResultDisplay { get; }

    /// <summary>总览页事件行：设备名作为动作下方的二级信息显示（无设备名时隐藏该行）。</summary>
    public Visibility DeviceVisible =>
        string.IsNullOrEmpty(Device) ? Visibility.Collapsed : Visibility.Visible;

    /// <summary>
    /// 事件行主标题。daemon 的系统级日志（如 WLAN 查询失败）没有 action 语义，
    /// 若直接绑 Action 会得到空字符串——整行只剩时间和结果，左边一片空白。
    /// 此时回退到等级文案，保证每行都有可读的标识。
    /// </summary>
    public string EventTitle { get; }

    public string RuleText { get; }

    public Visibility DetailVisible =>
        (string.IsNullOrEmpty(Device) && string.IsNullOrEmpty(Rule))
            ? Visibility.Collapsed : Visibility.Visible;

    /// <summary>等级/事件类型 → 展示色（红=错误、橙=警告、蓝=规则动作、灰=普通）。</summary>
    public Brush LevelBrush => Entry.Type switch
    {
        EventType.Error or EventType.AppLaunchFailed => EnumText.BrushFor("#EF5350"),
        EventType.Warning => EnumText.BrushFor("#FFA726"),
        EventType.RuleTriggered or EventType.AppLaunched or EventType.AppClosed => EnumText.BrushFor("#42A5F5"),
        EventType.DeviceArrival or EventType.BluetoothConnected => EnumText.BrushFor("#66BB6A"),
        EventType.DeviceRemove or EventType.BluetoothDisconnected => EnumText.BrushFor("#BDBDBD"),
        _ => EnumText.BrushFor("#9E9E9E"),
    };
}

/// <summary>
/// 执行历史行（日志页「执行历史」页签）：规则名为主行，形态/动作/详情为副行，
/// 成败决定色点与结果文字颜色。字段全部只读，构造时预计算差分键。
/// </summary>
public class RuleActivityRowViewModel : INotifyPropertyChanged
{
    private string _ruleName = "";
    private string _detail = "";
    private string _statusText = "";
    private RuleStatus _status = RuleStatus.Waiting;
    private Brush _statusDot = EnumText.BrushFor("#9E9E9E");
    private Brush _statusBrush = EnumText.BrushFor("#9E9E9E");

    public string RuleId { get; }

    public RuleActivityRowViewModel(string ruleId, string ruleName, string detail, RuleStatus status)
    {
        RuleId = ruleId;
        Update(ruleName, detail, status);
    }

    /// <summary>原位刷新：用另一个同模型（同 RuleId）的构造结果覆盖显示值。</summary>
    public void Update(RuleActivityRowViewModel src) => Update(src.RuleName, src.Detail, src._status);

    /// <summary>用最新状态原位刷新；值未变化时仍发通知（列表项少，代价可忽略）。</summary>
    public void Update(string ruleName, string detail, RuleStatus status)
    {
        _status = status;
        RuleName = ruleName;
        Detail = detail;
        RaiseDetailVisible();
        StatusText = EnumText.RuleStatus(status);
        // 颜色与规则页卡片同源：执行中/错误用警示色，其余中性
        StatusBrush = EnumText.RuleStatusColor(status);
        StatusDotBrush = status switch
        {
            RuleStatus.Executing or RuleStatus.Delaying => EnumText.BrushFor("#FFA726"),
            RuleStatus.Error => EnumText.BrushFor("#EF5350"),
            RuleStatus.Active => EnumText.BrushFor("#66BB6A"),
            _ => EnumText.BrushFor("#9E9E9E"),
        };
    }

    public string RuleName { get => _ruleName; private set => Set(ref _ruleName, value); }
    public string Detail { get => _detail; private set => Set(ref _detail, value); }
    public string StatusText { get => _statusText; private set => Set(ref _statusText, value); }
    // 名称避开页面级 x:Name="StatusDot"，否则 XamlCompiler 解析 x:Bind 路径时会与页面元素冲突（WMC9999）
    public Brush StatusDotBrush { get => _statusDot; private set => Set(ref _statusDot, value); }
    public Brush StatusBrush { get => _statusBrush; private set => Set(ref _statusBrush, value); }

    public Visibility DetailVisible =>
        string.IsNullOrEmpty(_detail) ? Visibility.Collapsed : Visibility.Visible;

    /// <summary>副行详情变化时同步刷新可见性。</summary>
    private void RaiseDetailVisible() =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(DetailVisible)));

    public event PropertyChangedEventHandler? PropertyChanged;

    private void Set<T>(ref T field, T value, [CallerMemberName] string name = "")
    {
        if (EqualityComparer<T>.Default.Equals(field, value)) return;
        field = value;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(name));
    }
}

public class HistoryRowViewModel
{
    public HistoryRowViewModel(ExecutionHistoryEntry e)
    {
        // 与 LogRowViewModel 同口径：保留期可跨天，时间必须带年月日
        TimeText = e.Time.ToString("yyyy-MM-dd HH:mm:ss");
        RuleId = e.RuleId;
        RuleName = e.RuleName;
        EventKind = e.EventKind;
        Action = e.Action;
        Success = e.Success;
        Entry = e;
        // 差分键：时间 + 形态 + 规则 + 动作 + 详情足以区分同毫秒记录
        DiffKey = $"{e.Time.Ticks}|{e.EventKind}|{e.RuleName}|{e.Action}|{e.Detail}";
        ResultText = e.Success
            ? L10n.T("Log.Hist.Success", "成功")
            : L10n.T("Log.Hist.Fail", "失败");
        // 副行同样预计算：列表刷新时避免逐行重复做片段翻译与 List<string> 分配。
        var parts = new List<string>(3);
        if (!string.IsNullOrEmpty(EventKind)) parts.Add(LogPhrases.T(EventKind));
        if (!string.IsNullOrEmpty(Action) && Action != EventKind) parts.Add(LogPhrases.T(Action));
        if (!string.IsNullOrEmpty(e.Detail)) parts.Add(LogPhrases.TFrag(e.Detail));
        SubText = string.Join(" · ", parts);
        // 与 LogRowViewModel 相同的固定色策略（不用 Converter，缺资源会在解析期崩溃）
        ResultBrush = EnumText.BrushFor(e.Success ? "#66BB6A" : "#EF5350");
    }

    public string TimeText { get; }
    public string RuleId { get; }
    public string RuleName { get; }
    public string EventKind { get; }
    public string Action { get; }
    public bool Success { get; }
    public ExecutionHistoryEntry Entry { get; }

    /// <summary>列表差分键（构造时预计算）。</summary>
    public string DiffKey { get; }

    public string ResultText { get; }

    /// <summary>结果颜色（成功绿 / 失败红）。</summary>
    public Brush ResultBrush { get; }

    /// <summary>主行：规则名（daemon 反查失败时回退 Id，再兜底「未知规则」）。</summary>
    public string RuleText =>
        !string.IsNullOrEmpty(RuleName) ? RuleName
        : !string.IsNullOrEmpty(RuleId) ? RuleId
        : L10n.T("Log.Hist.UnknownRule", "未知规则");

    /// <summary>副行：形态 · 动作 · 详情（各段为空时跳过；显示层逐段翻译，原文不动）。</summary>
    public string SubText { get; }
}
