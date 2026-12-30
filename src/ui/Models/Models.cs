// PlugOrbit - C# 侧数据模型
// 与 daemon（C++，src/common/Types.h）通过 IPC JSON 镜像同步；
// 字段名与 C++ 版保持一一对应，序列化层按小驼峰约定。

namespace PlugOrbit.Models;

// ---------------------------------------------------------------- 枚举

/// <summary>一级设备分类（与 C++ DeviceCategory 一一对应）。</summary>
public enum DeviceCategory { Unknown = 0, Network, Storage, Display, Peripheral }

/// <summary>二级设备分类。0-4 为原有取值，5 起为扩展分类。</summary>
public enum DeviceType { Unknown = 0, Usb, Bluetooth, Display, Pnp,
    WiredNetwork = 5, WirelessNetwork = 6,
    UsbFlashDrive = 7, PortableHardDrive = 8, SdCard = 9, Volume = 10,
    Mouse = 11, Keyboard = 12, Camera = 13, Microphone = 14,
    Speaker = 15, AudioInput = 16 }

/// <summary>文本匹配模式：包含（默认）/ 精确 / 通配符 / 正则 / 不包含（负向排除）。</summary>
public enum MatchMode { Contains = 0, Exact, Wildcard, Regex, NotContains }

public enum DeviceState { Unknown = 0, Connected, Disconnected, Disabled }

public enum ConditionState
{
    Connected = 0,
    Disconnected,
    AllConnected,
    AnyConnected,
    AllDisconnected,
    Disabled,
}

/// <summary>设备类型专有条件（附加在属性匹配叶子上；None = 沿用原有逐台状态语义）。</summary>
public enum SpecificCondition
{
    None = 0,
    NetworkLink = 1,   // 有线网卡链路：已连接 / 未连接
    WifiSsid = 2,      // 无线网卡 SSID：连接到 / 断开指定或任意 SSID
    DeviceCount = 3,   // 同类设备接入数量比较
}

public enum WifiSsidCondition
{
    ConnectedTo = 0,
    DisconnectedFrom = 1,
    AnyConnected = 2,
    NoneConnected = 3,
}

public enum CountCompare
{
    Equal = 0,
    GreaterThan = 1,
    GreaterOrEqual = 2,
    LessThan = 3,
    LessOrEqual = 4,
}

public enum LogicOp { And = 0, Or, Not }

/// <summary>条件事件源类型（v3：与 C++ EventSourceType 一一对应）。</summary>
public enum EventSourceType { None = 0, Process = 1, Window = 2, Schedule = 3, Power = 4, Session = 5, Service = 6 }

/// <summary>服务状态条件类型（Service 事件源）。</summary>
public enum ServiceConditionType { Running = 0, Stopped = 1 }

/// <summary>电源条件类型（Power 事件源）。</summary>
public enum PowerConditionType { OnAcPower = 0, OnBattery = 1, BatteryBelow = 2, Charging = 3 }

/// <summary>会话条件类型（Session 事件源）。</summary>
public enum SessionConditionType { Locked = 0, Unlocked = 1, LoggedOn = 2, LoggedOff = 3 }

/// <summary>进程事件类型：正在运行 / 未运行。</summary>
public enum ProcessEventKind { Running = 0, NotRunning = 1 }

/// <summary>窗口事件类型：成为前台窗口。</summary>
public enum WindowEventKind { Foreground = 0 }

/// <summary>动作链步骤类型（v3：与 C++ ActionStepKind 一一对应）。</summary>
public enum ActionStepKind
{
    Wait = 0,           // 等待毫秒数
    RunApplication = 1, // 启动规则内的一个程序（引用 ApplicationConfig.Id）
    RunService = 2,     // 启停 Windows 服务
    TriggerRule = 3,    // 触发另一条规则（规则联动）
    RunCommand = 4,     // 经 cmd.exe /c 执行命令行
    SetDefaultAudio = 5, // 切换默认播放/录音设备（可逆）
    SetAudioVolume = 6,  // 设置系统音量/静音（可逆）
    SetServiceStartType = 7, // 修改服务启动类型（自动/手动/已禁用，第 6 轮 B）
    FileOperation = 8,       // 文件操作：复制/移动/建目录（第 7 轮，不做删除）
    KillApplication = 9,     // 终止程序：结束指定程序的全部运行实例（v1.8.1）
}

public enum InstancePolicy { Skip = 0, Activate, NewInstance, SingleInstance, Ask }

public enum DisconnectAction { KeepRunning = 0, CloseApplication, NoAction, CustomAction }

public enum RuleStatus
{
    Disabled = 0,
    Waiting,
    Matched,
    Delaying,
    Executing,
    Active,
    Error,
}

public enum EventType
{
    Info = 0,
    DeviceArrival,
    DeviceRemove,
    BluetoothConnected,
    BluetoothDisconnected,
    DisplayChanged,
    PnpArrival,
    PnpRemove,
    RuleTriggered,
    RuleUnmatched,
    AppLaunched,
    AppLaunchFailed,
    AppClosed,
    Warning,
    Error,
    // ---- 扩展事件（与 C++ Types.h 追加段一致）----
    VolumeMounted = 15,
    VolumeUnmounted,
    NetworkConnected,
    NetworkDisconnected,
    SsidChanged,
    DeviceEnabled,
    DeviceDisabled,
}

// ---------------------------------------------------------------- 设备

/// <summary>设备的完整识别信息。physicalId 相同即同一物理设备（去重依据）。</summary>
public class DeviceIdentity
{
    public string Id { get; set; } = "";
    public string PhysicalId { get; set; } = "";
    public string InstanceId { get; set; } = "";
    public string HardwareId { get; set; } = "";
    public string InterfacePath { get; set; } = "";
    public string FriendlyName { get; set; } = "";
    public string Serial { get; set; } = "";
    public ushort Vid { get; set; }
    public ushort Pid { get; set; }
    public DeviceType Type { get; set; } = DeviceType.Unknown;
    public string Description { get; set; } = "";
}

public class DeviceInfo
{
    public DeviceIdentity Identity { get; set; } = new();
    public DeviceState State { get; set; } = DeviceState.Unknown;
    public bool Ignored { get; set; }
    public DateTime LastSeen { get; set; }
    public int StableCount { get; set; }

    /// <summary>类别属性快照：volume_label / drive_letter / ssid / capacity_text 等。</summary>
    public Dictionary<string, string> Attributes { get; set; } = new();
}

public class DeviceEvent
{
    public EventType Type { get; set; } = EventType.Info;
    public string DeviceId { get; set; } = "";
    public string PhysicalId { get; set; } = "";
    public DeviceType DeviceType { get; set; } = DeviceType.Unknown;
    public bool Connected { get; set; }
    public DateTime Timestamp { get; set; }
}

// ---------------------------------------------------------------- 条件（支持嵌套）

public class ConditionGroup
{
    public LogicOp Logic { get; set; } = LogicOp.And;
    public List<ConditionNode> Children { get; set; } = new();
}

/// <summary>文本匹配模式 + 模式串（空 pattern = 匹配任意）。</summary>
public class MatchPattern
{
    public MatchMode Mode { get; set; } = MatchMode.Contains;
    public string Pattern { get; set; } = "";

    public MatchPattern() { }
    public MatchPattern(MatchMode mode, string pattern) { Mode = mode; Pattern = pattern; }

    public bool IsEmpty => string.IsNullOrEmpty(Pattern);

    /// <summary>人可读的匹配描述（条件列表展示用），如「卷标 含 BACKUP」。</summary>
    public string Describe(string label, bool english = false) => IsEmpty ? ""
        : Mode switch
        {
            MatchMode.Exact => $"{label}={Pattern}",
            MatchMode.Wildcard => english ? $"{label} wildcard {Pattern}" : $"{label} 通配 {Pattern}",
            MatchMode.Regex => english ? $"{label} regex {Pattern}" : $"{label} 正则 {Pattern}",
            _ => english ? $"{label} contains {Pattern}" : $"{label} 含 {Pattern}",
        };
}

public class ConditionNode
{
    public bool IsGroup { get; set; }
    /// <summary>条目级启用开关：禁用后该条件不参与求值，随规则一起保存。</summary>
    public bool Enabled { get; set; } = true;
    public ConditionGroup Group { get; set; } = new();

    // ---- 形态一：按设备 ID / 分组（旧版兼容）----
    public string DeviceId { get; set; } = "";
    public ConditionState State { get; set; } = ConditionState.Connected;
    /// <summary>开机时该设备 / 设备组已连接的启动策略（随条件保存，不是设备全局属性）：
    /// 0=开机补触发一次 1=仅快照（不触发） 2=模拟刚插入（走完整链路） 3=未设置（默认按开机补触发一次）。
    /// 仅设备 Id / 分组条件的「触发条件」叶子有效；属性匹配叶子与排除条件不适用。</summary>
    public int StartupPolicy { get; set; } = 3;

    // ---- 形态二：按类别 + 属性匹配（category/type 非 Unknown 即为该形态）----
    public DeviceCategory Category { get; set; } = DeviceCategory.Unknown;
    public DeviceType Type { get; set; } = DeviceType.Unknown;
    public MatchPattern Name { get; set; } = new();
    public string PropertyKey { get; set; } = "";
    public MatchPattern Property { get; set; } = new();

    // ---- 设备类型专有设置（仅属性匹配叶子有效）----
    public SpecificCondition Specific { get; set; } = SpecificCondition.None;
    public int LinkConnected { get; set; } = 1;
    public WifiSsidCondition WifiMode { get; set; } = WifiSsidCondition.ConnectedTo;
    public MatchPattern Ssid { get; set; } = new();
    public CountCompare CountOp { get; set; } = CountCompare.GreaterThan;
    public int CountValue { get; set; } = 1;

    // ---- 形态三：事件源条件（v3；Source.Type != None 即为该形态）----
    public EventSourceCondition Source { get; set; } = new();

    /// <summary>是否为属性匹配形态（事件源与设备 ID 形态都不算）。</summary>
    public bool IsAttribute =>
        string.IsNullOrEmpty(DeviceId) &&
        Source.Type == EventSourceType.None &&
        (Category != DeviceCategory.Unknown || Type != DeviceType.Unknown);

    /// <summary>是否为事件源形态（进程/窗口/定时）。</summary>
    public bool IsSource => Source.Type != EventSourceType.None;
}

/// <summary>事件源条件（v3）：进程 / 窗口 / 定时。</summary>
public class EventSourceCondition
{
    public EventSourceType Type { get; set; } = EventSourceType.None;

    // Process：进程名或路径匹配；运行 / 未运行
    public MatchPattern Process { get; set; } = new();
    public ProcessEventKind ProcessEvent { get; set; } = ProcessEventKind.Running;

    // Window：前台窗口标题 / 类名匹配（空 = 不限）
    public MatchPattern WindowTitle { get; set; } = new();
    public MatchPattern WindowClass { get; set; } = new();
    public WindowEventKind WindowEvent { get; set; } = WindowEventKind.Foreground;

    // Schedule：每天触发时刻（HH:MM，分钟精度）+ 星期掩码（位 0=周一 … 6=周日）
    public int ScheduleMinute { get; set; } = 8 * 60;
    public int ScheduleDaysMask { get; set; } = 0x7F;

    // Power（第 4 轮续，审计 1.7）：电源条件类型 + 电量阈值
    public PowerConditionType PowerCond { get; set; } = PowerConditionType.OnAcPower;
    public int BatteryPercent { get; set; } = 20;

    // Session（第 4 轮续，审计 1.7）：会话条件类型
    public SessionConditionType SessionCond { get; set; } = SessionConditionType.Locked;

    // Service（第 5 轮续，审计 1.6）：服务名 + 期望状态
    public string ServiceName { get; set; } = "";
    public ServiceConditionType ServiceCond { get; set; } = ServiceConditionType.Running;

    /// <summary>定时条件的 HH:MM 文本（编辑表单与列表展示用）。</summary>
    public string ScheduleTimeText
    {
        get => $"{ScheduleMinute / 60:D2}:{ScheduleMinute % 60:D2}";
        set
        {
            var text = (value ?? "").Trim();
            var parts = text.Split(':');
            if (parts.Length == 2 &&
                int.TryParse(parts[0], out var h) && int.TryParse(parts[1], out var m) &&
                h >= 0 && h < 24 && m >= 0 && m < 60)
            {
                ScheduleMinute = h * 60 + m;
            }
        }
    }
}

// ---------------------------------------------------------------- 程序

public class ApplicationConfig
{
    public string Id { get; set; } = "";
    /// <summary>条目级启用开关：禁用后规则不启动此程序，随规则一起保存。</summary>
    public bool Enabled { get; set; } = true;
    /// <summary>运行状态快照（由 application.get_list 填充；规则 JSON 不承载此字段）。</summary>
    public bool Running { get; set; }
    /// <summary>运行中进程的 PID（仅受管进程有值，来自 application.get_list）。</summary>
    public int Pid { get; set; }
    /// <summary>运行中的进程是否由 Launcher 启动（受管）。</summary>
    public bool Managed { get; set; }
    public bool AskUser { get; set; }
    public string Name { get; set; } = "";
    public string Path { get; set; } = "";
    public string WorkingDirectory { get; set; } = "";
    public string Arguments { get; set; } = "";
    public InstancePolicy InstancePolicy { get; set; } = InstancePolicy.Skip;
    public int StartupDelayMs { get; set; } = 2000;
    public bool Minimize { get; set; }
    public bool Hidden { get; set; }
    public bool WaitForProcess { get; set; }
    public bool RunAsAdmin { get; set; }

    // 从 Windows 启动项导入时的来源信息；SourceStartupCategoryInt == -1 表示非导入
    public string SourceStartupName { get; set; } = "";
    public string SourceStartupLocation { get; set; } = "";
    public int SourceStartupCategoryInt { get; set; } = -1;
    public bool SourceStartupIsHklm { get; set; }

    /// <summary>本程序自己的停止策略：设备断开时对这个程序做什么（v4 起程序级，不再用规则级）。</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public DisconnectPolicy Disconnect { get; set; } = new();
}

public class DisconnectPolicy
{
    public DisconnectAction Action { get; set; } = DisconnectAction.KeepRunning;
    public int GracePeriodMs { get; set; } = 5000;
    public bool ForceTerminate { get; set; }
    public string CustomApplicationId { get; set; } = "";
    public int CustomDelayMs { get; set; }
}

public class ExecutionPolicy
{
    public int TriggerDelayMs { get; set; }
    public int CooldownMs { get; set; }
    public int ReconnectGraceMs { get; set; }
    public int MaxTriggers { get; set; }
    public int RearmIntervalMs { get; set; }
    public bool TimeWindowEnabled { get; set; }
    public string TimeWindowStart { get; set; } = "09:00";
    public string TimeWindowEnd { get; set; } = "18:00";
    public int DaysMask { get; set; } = 0x7F;
}

public class RuleConfig
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public string Description { get; set; } = "";
    public bool Enabled { get; set; } = true;
    public int Priority { get; set; }
    /// <summary>规则级 Windows 通知开关（需设置页总开关开启）。</summary>
    public bool NotifyOnExecution { get; set; }
    public ConditionGroup Conditions { get; set; } = new();

    /// <summary>Exclude 条件组（daemon 侧默认 OR 组；最终语义：Include 满足且 Exclude 不命中）。</summary>
    public ConditionGroup Exclusions { get; set; } = new();

    /// <summary>规则级执行策略（v5 新增；旧配置缺省全 0 = 不限制）。</summary>
    public ExecutionPolicy Execution { get; set; } = new();

    /// <summary>启动执行链：条件满足时运行（程序 / 服务 / 动作 / 流程控制统一在此）。</summary>
    public ChainConfig StartChain { get; set; } = new();

    /// <summary>停止执行链：条件失效或规则禁用时运行。</summary>
    public ChainConfig StopChain { get; set; } = new();

    /// <summary>运行时状态快照（rule.get_list 的 runtime 段填充；仅内存，不随规则保存）。</summary>
    public RuleRuntime? Runtime { get; set; }

    public ChainConfig Chain(ChainPhase phase) => phase == ChainPhase.Stop ? StopChain : StartChain;

    /// <summary>历史分类视图：读写直接投影到 StartChain.Items，不另存数组。</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public IList<ApplicationConfig> Applications => new ChainItemList<ApplicationConfig>(StartChain,
        ChainItemKind.Application, i => i.App, (i, v) => i.App = v,
        v => new ChainItem { Kind = ChainItemKind.Application, App = v, Enabled = v.Enabled, AskUser = v.AskUser });
    [System.Text.Json.Serialization.JsonIgnore]
    public IList<ServiceActionConfig> Services => new ChainItemList<ServiceActionConfig>(StartChain,
        ChainItemKind.Service, i => i.Service, (i, v) => i.Service = v,
        v => new ChainItem { Kind = ChainItemKind.Service, Service = v, Enabled = v.Enabled, AskUser = v.AskUser });
    [System.Text.Json.Serialization.JsonIgnore]
    public IList<ActionStep> ActionSteps => new ChainItemList<ActionStep>(StartChain,
        ChainItemKind.Action, i => i.Action, (i, v) => i.Action = v,
        v => new ChainItem { Kind = ChainItemKind.Action, Action = v, Enabled = v.Enabled, AskUser = v.AskUser });

    /// <summary>仅用于导入旧配置时的规则级策略中转，不随新格式序列化。</summary>
    [System.Text.Json.Serialization.JsonIgnore]
    public DisconnectPolicy Disconnect { get; set; } = new();
}

/// <summary>统一执行链的分类投影：对 IList&lt;T&gt; 的读写直接落到 ChainConfig.Items。</summary>
public class ChainItemList<T> : IList<T>
{
    private readonly ChainConfig _chain;
    private readonly ChainItemKind _kind;
    private readonly Func<ChainItem, T> _get;
    private readonly Action<ChainItem, T> _set;
    private readonly Func<T, ChainItem> _create;

    public ChainItemList(ChainConfig chain, ChainItemKind kind,
        Func<ChainItem, T> get, Action<ChainItem, T> set, Func<T, ChainItem> create)
    {
        _chain = chain; _kind = kind; _get = get; _set = set; _create = create;
    }

    private List<int> Indices() => _chain.Items
        .Select((it, idx) => (it, idx))
        .Where(x => x.it.Kind == _kind)
        .Select(x => x.idx).ToList();

    public int Count => _chain.Items.Count(i => i.Kind == _kind);
    public bool IsReadOnly => false;
    public T this[int index]
    {
        get => _get(_chain.Items[Indices()[index]]);
        set => _set(_chain.Items[Indices()[index]], value);
    }
    public int IndexOf(T item) => Indices().FindIndex(idx => Equals(_get(_chain.Items[idx]), item));
    public void Insert(int index, T item) => _chain.Items.Insert(Indices()[index], _create(item));
    public void RemoveAt(int index) => _chain.Items.RemoveAt(Indices()[index]);
    public void Add(T item) => _chain.Items.Add(_create(item));
    public void Clear()
    {
        foreach (var idx in Indices().OrderByDescending(x => x)) _chain.Items.RemoveAt(idx);
    }
    public bool Contains(T item) => IndexOf(item) >= 0;
    public void CopyTo(T[] array, int arrayIndex)
    {
        foreach (var v in this) array[arrayIndex++] = v;
    }
    public IEnumerator<T> GetEnumerator() => Indices().Select(idx => _get(_chain.Items[idx])).GetEnumerator();
    System.Collections.IEnumerator System.Collections.IEnumerable.GetEnumerator() => GetEnumerator();
    public bool Remove(T item)
    {
        int idx = IndexOf(item);
        if (idx < 0) return false;
        RemoveAt(idx);
        return true;
    }
}

public enum ChainPhase { Start = 0, Stop = 1 }

public enum ChainItemKind { Application = 0, Service = 1, Action = 2 }

/// <summary>程序链项的操作（v1.8.2，与 C++ AppOperation 一一对应）：启动 / 终止。</summary>
public enum AppOperation { Launch = 0, Terminate = 1 }

/// <summary>统一执行链项：程序控制、服务控制、动作与流程控制共用一个列表。</summary>
public class ChainItem
{
    public ChainItemKind Kind { get; set; } = ChainItemKind.Action;
    public bool Enabled { get; set; } = true;
    public int Stage { get; set; }
    public bool AskUser { get; set; }
    /// <summary>程序链项操作：启动（缺省）/ 终止（结束该程序全部运行实例，v1.8.2）。</summary>
    public AppOperation AppOp { get; set; } = AppOperation.Launch;
    public ApplicationConfig App { get; set; } = new();
    public ServiceActionConfig Service { get; set; } = new();
    public ActionStep Action { get; set; } = new();

    public string DisplayName => Kind switch
    {
        ChainItemKind.Application => string.IsNullOrEmpty(App.Name) ? App.Path : App.Name,
        ChainItemKind.Service => string.IsNullOrEmpty(Service.DisplayName) ? Service.Name : Service.DisplayName,
        _ => Action.Kind.ToString()
    };
}

public class ChainConfig
{
    /// <summary>同一 Stage 内是否同时执行（默认 true）。</summary>
    public bool Parallel { get; set; } = true;
    public List<ChainItem> Items { get; set; } = new();

    public void AddApplication(ApplicationConfig app, int stage = 0)
    {
        Items.Add(new ChainItem { Kind = ChainItemKind.Application, Enabled = app.Enabled,
            AskUser = app.AskUser, Stage = Math.Max(0, stage), App = app });
    }
    public void AddService(ServiceActionConfig svc, int stage = 0)
    {
        Items.Add(new ChainItem { Kind = ChainItemKind.Service, Enabled = svc.Enabled,
            AskUser = svc.AskUser, Stage = Math.Max(0, stage), Service = svc });
    }
    public void AddAction(ActionStep step, int stage = 0)
    {
        Items.Add(new ChainItem { Kind = ChainItemKind.Action, Enabled = step.Enabled,
            AskUser = step.AskUser, Stage = Math.Max(0, stage), Action = step });
    }
    public List<ApplicationConfig> ApplicationsOf() =>
        Items.Where(i => i.Kind == ChainItemKind.Application).Select(i => i.App).ToList();
    public List<ServiceActionConfig> ServicesOf() =>
        Items.Where(i => i.Kind == ChainItemKind.Service).Select(i => i.Service).ToList();
    public List<ActionStep> ActionsOf() =>
        Items.Where(i => i.Kind == ChainItemKind.Action).Select(i => i.Action).ToList();
}

/// <summary>动作链步骤（v3）：有序执行的一步。</summary>
public class ActionStep
{
    public ActionStepKind Kind { get; set; } = ActionStepKind.Wait;
    public bool Enabled { get; set; } = true;
    public int DelayMs { get; set; }
    // TriggerRule：目标规则 Id
    public string TargetRuleId { get; set; } = "";
    // RunApplication：规则内程序 Id
    public string TargetApplicationId { get; set; } = "";
    // RunService：服务名 + 启动/停止
    public string TargetServiceName { get; set; } = "";
    public bool ServiceStart { get; set; } = true;
    // RunService：启停指令送达后是否等待服务达到目标状态（第 6 轮 B，审计 1.6）
    public bool ServiceWaitForState { get; set; }
    public int ServiceTargetState { get; set; } = 4; // 1=已停止 / 4=正在运行
    public int ServiceWaitTimeoutMs { get; set; } = 30000; // 0..600000，0=不限时
    // SetServiceStartType：2=自动 / 3=手动 / 4=已禁用
    public int ServiceStartType { get; set; } = 3;
    // RunCommand：命令行与工作目录
    public string CommandLine { get; set; } = "";
    public string WorkingDirectory { get; set; } = "";
    // RunCommand：等待命令完成并读取退出码（缺省 false = 旧「即发即忘」语义）；
    // 超时毫秒（0 = 不限时，仍可被应用退出取消；上限 600000，缺省 30000）。
    public bool WaitCompletion { get; set; }
    public int TimeoutMs { get; set; } = 30000;
    // RunCommand：捕获 stdout+stderr 写入日志（上限 64KB；仅等待模式生效）
    public bool CaptureOutput { get; set; }
    // RunCommand：用 Windows PowerShell 执行该命令（第 4 轮续，审计 1.12）
    public bool UsePowerShell { get; set; }
    // 音频动作（第 4 轮续，审计 1.3）：端点、方向、静音、音量百分比
    public string AudioEndpointId { get; set; } = "";
    public bool AudioRender { get; set; } = true;
    public bool AudioMute { get; set; }
    public int AudioVolumePercent { get; set; } = -1;
    // 文件操作动作（第 7 轮，审计 1.10）：0=复制文件 / 1=复制目录 / 2=移动文件 / 3=创建目录
    public int FileOp { get; set; }
    public string FileSource { get; set; } = "";
    public string FileDestination { get; set; } = "";
    public bool FileOverwrite { get; set; }
    public bool FileCreateDirs { get; set; } = true;
    // 终止程序动作（v1.8.1）：优雅关闭宽限毫秒（0..600000，缺省 2000）与宽限期满是否强杀
    public int KillGraceMs { get; set; } = 2000;
    public bool ForceKill { get; set; } = true;
    public bool AskUser { get; set; }
}

/// <summary>场景 / 模式（v3）：一组规则 Id 的集合。切换到某场景时，被它包含的规则启用、其余禁用。</summary>
public class SceneConfig
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public List<string> RuleIds { get; set; } = new();
}

// ---------------------------------------------------------------- 服务动作

/// <summary>规则对 Windows 系统服务的动作类型：无（保持）/ 启动 / 停止。</summary>
public enum ServiceActionKind { None = 0, Start, Stop }

/// <summary>
/// 单个服务动作配置：设备插入/拔出时分别对服务做什么。
/// Name 为 SCM 服务键名；DisplayName 冗余一份便于展示与日志。
/// </summary>
public class ServiceActionConfig
{
    public string Name { get; set; } = "";
    /// <summary>条目级启用开关：禁用后规则不执行此服务动作，随规则一起保存。</summary>
    public bool Enabled { get; set; } = true;
    public bool AskUser { get; set; }
    public string DisplayName { get; set; } = "";
    public ServiceActionKind ConnectAction { get; set; } = ServiceActionKind.None;
    public ServiceActionKind DisconnectAction { get; set; } = ServiceActionKind.None;
}

/// <summary>Windows 系统服务（service.get_list 返回，用于服务选择与状态展示）。</summary>
public class WinServiceInfo
{
    public string Name { get; set; } = "";
    public string DisplayName { get; set; } = "";
    /// <summary>1 stopped / 2 start_pending / 3 stop_pending / 4 running / 7 paused。</summary>
    public int State { get; set; }
    /// <summary>2 自动 / 3 手动 / 4 已禁用。</summary>
    public int StartType { get; set; }

    public bool Running => State is 2 or 4 or 5;

    /// <summary>状态中文文案（服务候选列表模板用，与编辑器状态栏文案一致）。</summary>
    public string RunningToText => State switch
    {
        1 => "已停止", 2 => "启动中", 3 => "停止中", 4 => "运行中",
        5 => "恢复中", 6 => "暂停中", 7 => "已暂停", _ => "状态未知",
    };
}

/// <summary>单条服务控制指令的执行结果（service.control）。</summary>
public class ServiceControlResult
{
    public bool Ok { get; set; }
    public bool Elevated { get; set; }
    public string Detail { get; set; } = "";
}

// ---------------------------------------------------------------- 设备分组 / 试运行

/// <summary>用户为设备附加的别名与分组（与 C++ DeviceMeta 一一对应）。
/// 启动策略不保存在这里：它随自动化规则的条件保存（ConditionNode.StartupPolicy）。</summary>
public class DeviceMeta
{
    public string DeviceId { get; set; } = "";
    public string Alias { get; set; } = "";
    public string Group { get; set; } = "";
}

/// <summary>试运行中单个条件节点的求值结果（含子节点）。</summary>
public class DryRunCondition
{
    public bool Met { get; set; }
    public bool IsGroup { get; set; }
    public string Logic { get; set; } = "";
    public string Target { get; set; } = "";
    public ConditionState State { get; set; }
    public string Detail { get; set; } = "";
    public List<DryRunCondition> Children { get; set; } = new();
}

/// <summary>试运行中单个程序的计划动作。</summary>
public class DryRunAction
{
    public string AppName { get; set; } = "";
    public string Path { get; set; } = "";
    public int DelayMs { get; set; }
    public int Action { get; set; }
    public string ActionText { get; set; } = "";
    public string Reason { get; set; } = "";
}

/// <summary>单条规则的试运行报告。</summary>
public class DryRunRule
{
    public string Id { get; set; } = "";
    public string Name { get; set; } = "";
    public bool Enabled { get; set; }
    public bool Matched { get; set; }
    public DryRunCondition Conditions { get; set; } = new();
    public DryRunCondition Exclusions { get; set; } = new();
    public int DelayMs { get; set; }
    public List<DryRunAction> Actions { get; set; } = new();
    /// <summary>服务动作摘要（每行一条，人可读）。</summary>
    public List<string> Services { get; set; } = new();
    /// <summary>动作链步骤摘要（每行一条，daemon DryRun 生成；旧 daemon 无此字段 → 空列表）。</summary>
    public List<string> ActionStepSummary { get; set; } = new();
    public string DisconnectSummary { get; set; } = "";
    /// <summary>规则级执行策略摘要（试运行只读展示）。</summary>
    public string ExecutionSummary { get; set; } = "";

    // ---- 以下字段仅由 rule.diagnose 提供（试运行 rule.dry_run 不带，保持默认）----
    /// <summary>引擎实时运行状态（含最近一次执行结果）。</summary>
    public RuleRuntime? Runtime { get; set; }
    /// <summary>该规则最近的相关日志（旧→新）。</summary>
    public List<LogEntry> RecentLogs { get; set; } = new();
    /// <summary>一句话诊断：为什么触发/未触发，以及最近一次失败原因。</summary>
    public string Diagnosis { get; set; } = "";
}

/// <summary>规则引擎运行时状态（诊断面板用，对应 daemon StateManager）。</summary>
public class RuleRuntime
{
    public int Status { get; set; }
    public string StatusText { get; set; } = "";
    public bool LastResultSuccess { get; set; }
    public string LastResultMessage { get; set; } = "";
    public double LastExecutedMs { get; set; }
    public int ExecuteCount { get; set; }
}

/// <summary>配置导入预览（只读差异摘要，确认后才覆盖）。</summary>
public class ConfigPreview
{
    public int Version { get; set; }
    public int CurrentRuleCount { get; set; }
    public int ImportedRuleCount { get; set; }
    public int CurrentMetaCount { get; set; }
    public int ImportedMetaCount { get; set; }
    public int AddedRules { get; set; }
    public int RemovedRules { get; set; }
    public int ChangedRules { get; set; }
    public int ChangedSettings { get; set; }
    public List<string> RuleChanges { get; set; } = new();
    public List<string> SettingChanges { get; set; } = new();
    public List<string> Warnings { get; set; } = new();
}

/// <summary>配置文件校验结果（config.validate）。</summary>
public class ConfigValidation
{
    public bool Valid { get; set; }
    public int Version { get; set; }
    public int RuleCount { get; set; }
    public int DeviceMetaCount { get; set; }
    public List<string> Errors { get; set; } = new();
    public List<string> Warnings { get; set; } = new();
}

// ---------------------------------------------------------------- 启动项导入

/// <summary>Windows 启动项（注册表 Run 键、启动文件夹 .lnk 或 MSIX 应用 StartupTask）。</summary>
public class StartupItemInfo
{
    /// <summary>原始条目名（注册表值名或 lnk 文件名，不含扩展名）。</summary>
    public string Name { get; set; } = "";

    /// <summary>命令行（注册表值数据）或 .lnk 完整路径。</summary>
    public string Command { get; set; } = "";

    /// <summary>来源位置描述（如 HKCU\...\Run 或「启动文件夹」）。</summary>
    public string Location { get; set; } = "";

    /// <summary>是否位于 HKLM（恢复时需要管理员权限）。</summary>
    public bool IsHklm { get; set; }

    /// <summary>来源分类：0=HKCU Run，1=HKLM Run，2=用户启动文件夹，3=公共启动文件夹，4=MSIX 应用 StartupTask。</summary>
    public int Category { get; set; }

    /// <summary>当前是否启用（由 Windows StartupApproved 标记 / StartupTask 状态判定，与任务管理器「启动」页一致）。</summary>
    public bool Enabled { get; set; } = true;

    /// <summary>MSIX StartupTask 无法由 Win32 程序代管禁用，需提示用户到「设置 → 应用 → 启动」手动关闭。</summary>
    public bool RequiresManualDisable { get; set; }
}

// ---------------------------------------------------------------- 配置 / 日志

public class Settings
{
    public bool StartWithWindows { get; set; }
    public bool MinimizeToTrayOnStart { get; set; }
    public bool MinimizeToTrayOnClose { get; set; } = true;
    public string Theme { get; set; } = "system";   // light / dark / system
    public string Language { get; set; } = "auto";  // auto / zh-CN / en-US（随设置存放在 config\rules.json）
    public bool EnableLogging { get; set; } = false; // 默认关闭日志，避免磁盘占用
    public int LogLevel { get; set; } = 2;          // 0=Error 1=Warning 2=Info 3=Debug
    public int LogRetentionDays { get; set; } = 1;   // 默认只保留1天日志
    public int LogMaxFileSizeKb { get; set; } = 1024; // 单文件上限 KB，0=不限
    public string LogDirectory { get; set; } = "";
    public int UsbDebounceMs { get; set; } = 500;
    public int BluetoothDebounceMs { get; set; } = 1500;
    public int DisplayDebounceMs { get; set; } = 1500;
    public int PnpDebounceMs { get; set; } = 500;
    public int NetworkDebounceMs { get; set; } = 1000;
    public int StateStableCount { get; set; } = 2;
    public int DuplicateSuppressMs { get; set; } = 2000;
    /// <summary>过滤投屏/网络发现设备（DLNA媒体中心、电视投屏端点等），默认开。</summary>
    public bool FilterCastDevices { get; set; } = true;
    /// <summary>设备页「隐藏分类」：要隐藏的设备类型名集合（DeviceType 枚举名）。</summary>
    public List<string> HiddenDeviceTypes { get; set; } = new();
    /// <summary>MCP 服务端（v1.7.0）：开放本机接口供外部 agent 创建/编辑/管理全部规则。</summary>
    public bool McpEnabled { get; set; } = false;
    /// <summary>MCP 服务端口（仅绑定 127.0.0.1）。</summary>
    public int McpPort { get; set; } = 9377;
    /// <summary>MCP Bearer Token；为空 = 不鉴权（仅本机回环可达）。</summary>
    public string McpToken { get; set; } = "";
    /// <summary>Windows 通知总开关 + 分项开关（运行成功 / 运行失败含部分失败）。</summary>
    public bool NotificationsEnabled { get; set; }
    public bool NotifyOnSuccess { get; set; } = true;
    public bool NotifyOnFailure { get; set; } = true;
}

public class LogEntry
{
    public DateTime Time { get; set; }
    public EventType Type { get; set; } = EventType.Info;
    public int Level { get; set; } = 2;
    public string Device { get; set; } = "";
    public string Rule { get; set; } = "";
    public string Action { get; set; } = "";
    public string Result { get; set; } = "";
}

/// <summary>
/// 结构化执行历史记录（daemon ExecutionHistory 模块，history.get 返回）。
/// 与 LogEntry（人读文本日志）互补：字段固定、机器可读，供日志页「执行历史」页签展示与导出。
/// </summary>
public class ExecutionHistoryEntry
{
    public DateTime Time { get; set; }
    public string RuleId { get; set; } = "";
    public string RuleName { get; set; } = "";
    public string EventKind { get; set; } = "";
    public string Action { get; set; } = "";
    public bool Success { get; set; }
    public string Detail { get; set; } = "";
}
