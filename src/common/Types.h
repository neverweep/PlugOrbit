#pragma once
// PlugOrbit - 全局核心数据结构
// 所有模块共享的数据接口。模块之间只通过这些结构通信，
// 硬件监听层不得直接调用进程管理层。
#include <string>
#include <vector>
#include <map>
#include <unordered_map>
#include <utility>
#include <memory>
#include <cstdint>
#include <chrono>
#include <ctime>
#include <algorithm>
#include <cstdio>
#include <windows.h>

namespace hl {

using Clock = std::chrono::system_clock;
using TimePoint = Clock::time_point;

// ---------------------------------------------------------------- 枚举

// 一级设备分类（UI/规则匹配的顶层分组）。由 DeviceType 派生（见 CategoryOfType）。
enum class DeviceCategory { Unknown = 0, Network, Storage, Display, Peripheral };

// 二级设备分类。0-4 为原有取值（保持 JSON 整数编码兼容），
// 5 起为扩展分类：网络 / 存储 / 外设细分。
enum class DeviceType : int {
    Unknown = 0, USB = 1, Bluetooth = 2, Display = 3, PnP = 4,
    // 网络
    WiredNetwork = 5, WirelessNetwork = 6,
    // 存储（Volume 为逻辑卷实体：一个物理盘可对应多个卷/分区）
    UsbFlashDrive = 7, PortableHardDrive = 8, SdCard = 9, Volume = 10,
    // 外设细分
    Mouse = 11, Keyboard = 12, Camera = 13, Microphone = 14,
    // 音频端点（第 4 轮续，审计 1.3）：Core Audio MMDevice 逻辑端点层
    // （与 PnP 的 AudioEndpoint 物理接口层分开；类似 Volume 与物理盘的关系）
    Speaker = 15, AudioInput = 16,
};

// DeviceType -> DeviceCategory 的固定映射（匹配与 UI 分组共用）。
inline DeviceCategory CategoryOfType(DeviceType t) {
    switch (t) {
    case DeviceType::WiredNetwork:
    case DeviceType::WirelessNetwork:
        return DeviceCategory::Network;
    case DeviceType::UsbFlashDrive:
    case DeviceType::PortableHardDrive:
    case DeviceType::SdCard:
    case DeviceType::Volume:
        return DeviceCategory::Storage;
    case DeviceType::Display:
        return DeviceCategory::Display;
    default:
        return DeviceCategory::Peripheral;
    }
}

// 一级分类显示名（中文，daemon 日志 / 试运行 detail 共用）。
inline const wchar_t* CategoryText(DeviceCategory c) {
    switch (c) {
    case DeviceCategory::Network: return L"Network";
    case DeviceCategory::Storage: return L"Storage";
    case DeviceCategory::Display: return L"Display";
    case DeviceCategory::Peripheral: return L"Peripheral";
    default: return L"Unknown";
    }
}

// 二级分类显示名（中文）。
inline const wchar_t* DeviceTypeText(DeviceType t) {
    switch (t) {
    case DeviceType::USB: return L"USB";
    case DeviceType::Bluetooth: return L"Bluetooth";
    case DeviceType::Display: return L"Display";
    case DeviceType::PnP: return L"PnP";
    case DeviceType::WiredNetwork: return L"Wired network";
    case DeviceType::WirelessNetwork: return L"Wi-Fi";
    case DeviceType::UsbFlashDrive: return L"USB flash drive";
    case DeviceType::PortableHardDrive: return L"Portable hard drive";
    case DeviceType::SdCard: return L"SD card";
    case DeviceType::Volume: return L"Logical volume";
    case DeviceType::Mouse: return L"Mouse";
    case DeviceType::Keyboard: return L"Keyboard";
    case DeviceType::Camera: return L"Camera";
    case DeviceType::Microphone: return L"Microphone";
    case DeviceType::Speaker: return L"Speaker";
    case DeviceType::AudioInput: return L"Audio input";
    default: return L"Unknown";
    }
}

enum class DeviceState { Unknown = 0, Connected, Disconnected, Disabled };

enum class ConditionState {
    Connected = 0,
    Disconnected,
    AllConnected,
    AnyConnected,
    AllDisconnected,
    Disabled            // 设备处于禁用状态（对应 DeviceDisabled 事件）
};

enum class LogicOp { And = 0, Or, Not };

enum class InstancePolicy { Skip = 0, Activate, NewInstance, SingleInstance, Ask };

enum class DisconnectAction { KeepRunning = 0, CloseApplication, NoAction, CustomAction };

enum class RuleStatus {
    Disabled = 0,
    Waiting,
    Matched,
    Delaying,
    Executing,
    Active,
    Error
};

enum class EventType {
    Info = 0,
    DeviceArrival,          // 设备到达（USB/PnP/存储物理盘）
    DeviceRemove,           // 设备移除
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
    // ---- 扩展事件（追加，不改已有整数值）----
    VolumeMounted = 15,     // 存储卷挂载（U盘/移动硬盘/SD 卡的分区上线）
    VolumeUnmounted,        // 存储卷卸载
    NetworkConnected,       // 网卡物理连接（有线链路 / 无线关联成功）
    NetworkDisconnected,    // 网卡断开
    SsidChanged,            // 无线网络切换 SSID（防抖确认后触发）
    DeviceEnabled,          // 设备被启用
    DeviceDisabled,         // 设备被禁用
    // ---- 音频端点事件（第 4 轮续，审计 1.3，追加值）----
    AudioOutputArrived,     // 音频输出端点到达（扬声器/耳机等 Render 端点）
    AudioOutputRemoved,     // 音频输出端点移除
    AudioInputArrived,      // 音频输入端点到达（麦克风/线路输入等 Capture 端点）
    AudioInputRemoved,      // 音频输入端点移除
};

// 音频端点类型 -> 到达/移除事件类型（第 4 轮续，审计 1.3）。
// 内联纯函数：AudioMonitor 与单测共用，保证「输出/输入」与事件的映射口径一致。
inline EventType AudioArrivalEvent(DeviceType t) {
    return t == DeviceType::Speaker ? EventType::AudioOutputArrived : EventType::AudioInputArrived;
}
inline EventType AudioRemovalEvent(DeviceType t) {
    return t == DeviceType::Speaker ? EventType::AudioOutputRemoved : EventType::AudioInputRemoved;
}



// ---------------------------------------------------------------- 设备

// 设备的完整识别信息。一个物理设备可能对应多个接口（USB 复合设备），
// physicalId 相同即视为同一物理设备，用于去重。
struct DeviceIdentity {
    std::wstring id;                  // 规范化唯一键（内部使用）
    std::wstring physicalId;          // 物理设备分组键（去重依据）
    std::wstring instanceId;          // 设备实例 ID（最高匹配优先级）
    std::wstring hardwareId;          // 硬件 ID
    std::wstring interfacePath;       // 设备接口路径
    std::wstring friendlyName;        // 友好名称
    std::wstring serial;              // 序列号
    uint16_t vid = 0;                 // Vendor ID
    uint16_t pid = 0;                 // Product ID
    DeviceType type = DeviceType::Unknown;
    std::wstring description;         // 设备类别/描述
};

struct DeviceInfo {
    DeviceIdentity identity;
    DeviceState state = DeviceState::Unknown;
    bool ignored = false;
    TimePoint lastSeen{};
    int stableCount = 0;              // 状态稳定确认计数
    // 类别相关属性快照（键约定，全部小写下划线）：
    //   存储：volume_label / drive_letter / capacity_bytes / capacity_text /
    //         device_number / bus_type / vendor / product / media(physical|volume)
    //   网络：adapter / mac / ip / ssid（仅无线、当前连接） / link(connected|disconnected)
    //   显示器：model / resolution
    //   外设：model（有则填）
    // 规则属性匹配从这些键取值；缺失的键视为不匹配。
    std::map<std::wstring, std::wstring> attributes;
};

// ---------------------------------------------------------------- 匹配模式

// 文本匹配模式。默认不区分大小写；regex 走 ECMAScript 语法。
// NotContains（不包含）用于负向排除：值中不含 pattern 才成立（如排除读卡器卷）。
enum class MatchMode { Contains = 0, Exact, Wildcard, Regex, NotContains };

struct MatchPattern {
    MatchMode mode = MatchMode::Contains;
    std::wstring pattern;             // 空串 = 匹配任意（该条件不限）
};

struct DeviceEvent {
    EventType type = EventType::Info;
    std::wstring deviceId;            // 与 DeviceIdentity::id 对应
    std::wstring physicalId;
    DeviceType deviceType = DeviceType::Unknown;
    bool connected = false;
    TimePoint timestamp{};
    // 启动阶段为「当作刚插入（Normal）」策略设备合成的到达事件。
    // 规则引擎据此只对把该设备设为 Normal 的规则求值，不波及 Snapshot 规则。
    bool synthetic = false;
};

// 开机时「设备已经插着」的条件处理策略（设备先于守护进程启动，不会有插入事件）。
// 该策略绑定在规则的具体设备 / 设备组条件上（ConditionNode::startupPolicy），
// 不是设备的全局属性：同一台设备在不同规则里可以有不同的启动策略：
//   - Trigger=0（开机补触发一次）：开机时直接用当前设备状态判断本规则，满足就立即执行一次；
//       不走防抖/去重，只看开机那一刻的快照。
//   - Snapshot=1（仅快照）：开机时只记录为「已连接」，不因它触发本规则；
//       等之后真实插拔或状态变化再按正常流程判断。
//   - Normal=2（模拟刚插入）：开机时把已连接设备当作刚插入，模拟一次到达事件，
//       经防抖、状态复测、去重后走完整规则链路再执行（动作延迟照常生效）。
//   - Inherit=3（未设置）：按默认 Trigger=0（开机补触发一次）处理。
enum class StartupDevicePolicy : int {
    Trigger = 0,   // 开机补触发一次：开机时已满足条件就直接执行一次
    Snapshot = 1,  // 仅快照：开机不因此触发，等后续插拔再判断
    Normal = 2,    // 模拟刚插入：模拟到达事件，走防抖/复测/去重完整链路
    Inherit = 3,   // 未设置：默认 Trigger（开机补触发一次）
};

// 策略缺省（Inherit）等价于 Trigger（补触发一次）。
inline StartupDevicePolicy EffectiveStartupPolicy(StartupDevicePolicy p) {
    return p == StartupDevicePolicy::Inherit ? StartupDevicePolicy::Trigger : p;
}

// 用户为设备附加的元数据：别名与分组。持久化在配置中（device_meta），
// 不参与设备识别；deviceId 对应 DeviceIdentity::id。group 为空表示未分组。
// 注意：启动策略不再保存在这里（它不是设备全局属性），而是随规则条件保存，
// 见 ConditionNode::startupPolicy。
struct DeviceMeta {
    std::wstring deviceId;
    std::wstring alias;
    std::wstring group;
};

// ---------------------------------------------------------------- 设备类型专有条件
// 附加在「按属性匹配」条件叶子上；None 表示沿用原有「逐台匹配 + 状态」语义，旧配置完全兼容。
enum class SpecificCondition : int {
    None = 0,
    NetworkLink = 1,   // 有线网卡链路：已连接 / 未连接
    WifiSsid = 2,      // 无线网卡 SSID：连接到 / 断开指定或任意 SSID
    DeviceCount = 3,   // 同类设备接入数量比较（显示器 / 存储 / 外设等）
};

// WiFi SSID 条件形态
enum class WifiSsidCondition : int {
    ConnectedTo = 0,       // 连接到指定 SSID（按 ssid 模式匹配）
    DisconnectedFrom = 1,  // 当前未连接到指定 SSID
    AnyConnected = 2,      // 连接到任意 SSID
    NoneConnected = 3,     // 未连接任何 SSID（断开所有）
};

// 数量比较符
enum class CountCompare : int {
    Equal = 0,
    GreaterThan = 1,
    GreaterOrEqual = 2,
    LessThan = 3,
    LessOrEqual = 4,
};

// ---------------------------------------------------------------- 事件源条件（v3 新增）
// 借鉴 EventGhost 的「更多事件源」：除设备插拔外，规则还可以由
// 进程启动/退出、前台窗口变化、定时时刻触发。
// 与「设备 Id 形态」「属性匹配形态」并列，为条件叶子的第三种形态：
//   eventSource != None 即为事件源条件叶子（deviceId 为空，category/type 为 Unknown）。
enum class EventSourceType : int {
    None = 0,
    Process = 1,   // 进程事件：指定进程名的启动 / 退出
    Window = 2,    // 窗口事件：指定标题/类名的窗口成为前台
    Schedule = 3,  // 定时事件：每天/星期掩码在指定时刻触发
    // ---- 电源 / 会话（第 4 轮续，审计 1.7）----
    Power = 4,     // 电源状态：交流供电 / 电池电量阈值 / 充电状态
    Session = 5,   // 会话状态：锁屏 / 解锁 / 登录 / 登出（WTS 会话通知）
    // ---- 服务状态（第 5 轮续，审计 1.6）----
    Service = 6,   // Windows 服务状态：运行中 / 已停止（按服务名）
};

// 服务状态条件类型（Service 事件源）
enum class ServiceConditionType : int {
    Running = 0,     // 服务当前处于运行状态
    Stopped = 1,     // 服务已停止
};

// 电源条件类型（Power 事件源）
enum class PowerConditionType : int {
    OnAcPower = 0,       // 当前为交流供电（插电）
    OnBattery = 1,       // 当前为电池供电（拔电）
    BatteryBelow = 2,    // 电池电量低于阈值（参数 batteryPercent）
    Charging = 3,        // 电池正在充电
};

// 会话条件类型（Session 事件源）
enum class SessionConditionType : int {
    Locked = 0,       // 会话已锁定（锁屏）
    Unlocked = 1,     // 会话未锁定
    LoggedOn = 2,     // 已登录（交互会话存在）
    LoggedOff = 3,    // 未登录 / 已注销
};

enum class ProcessEventKind : int {
    Running = 0,      // 进程正在运行（启动后满足，退出后失效；对应进程启动/退出事件）
    NotRunning = 1,   // 进程当前未运行
};

enum class WindowEventKind : int {
    Foreground = 0,   // 该窗口当前是前台窗口
};

// 事件源求值上下文（只读快照）：由 daemon 的 SourceMonitor 定期采集注入，
// 单元测试可直接构造后传给 ConditionEval 做纯逻辑验证。
struct ProcessEntry {
    std::wstring name;     // 进程名（如 chrome.exe，小写）
    std::wstring path;     // 完整可执行路径（小写）
};

struct WindowEntry {
    std::wstring title;       // 窗口标题
    std::wstring className;   // 窗口类名
};
// 电源状态快照（Power 事件源；由 daemon 每秒采集 GetSystemPowerStatus）。
struct PowerState {
    bool onAcPower = true;       // ACLineStatus == 1
    bool charging = false;       // BatteryFlag 含 Charging 且未满
    int batteryPercent = 100;    // 0..100；-1 表示无电池
    bool hasBattery = false;
    bool unknown = true;         // 采集失败（无电源信息）
};

// 会话状态快照（Session 事件源；WTS 会话通知 / 会话枚举）。
struct SessionState {
    bool locked = false;         // 当前会话已锁定
    bool loggedOn = false;       // 存在交互式用户会话
};

// 服务状态快照（Service 事件源）：服务名（小写）-> 是否运行中。
// 只记录被规则引用的服务名，避免每轮全量枚举系统服务（几百条）。
struct ServiceState {
    // 服务名（小写，如 "w32time"）-> 运行中
    std::vector<std::pair<std::wstring, bool>> running;
};

struct SourceContext {
    // v1.8.3 内存优化：三大集合改 shared_ptr<const T> 只读共享快照。
    // 背景：事件源轮询每秒（空闲 3-5s）一轮，旧值语义下每轮发生三次深拷贝——
    //   ① 采集侧 ctx.processes = g_lastProcesses（241 进程 × 2 wstring 的
    //      vector 拷贝 + 每条 2 次 wstring 堆分配）；
    //   ② updateSourceContext 的 source_ = src 整份拷贝；
    //   ③ evaluateFiltered 的 const SourceContext src = source_（每次求值一份）。
    //   240+ 次 wstring 分配/释放 × 每秒 2-3 轮纯属浪费。
    // 语义：null 视为空集合（单元测试 SourceContext{} 直接可用，行为不变）；
    // 拷贝 SourceContext 只拷几个 shared_ptr（原子引用计数，无堆分配）。
    // 采集侧构造后不再修改集合内容（const 保证），跨轮节拍未到时可直接复用同一份。
    std::shared_ptr<const std::vector<ProcessEntry>> processes;  // 当前系统进程快照
    std::shared_ptr<const std::vector<WindowEntry>> windows;     // 当前前台窗口（0..1 项）
    std::time_t now = 0;                   // 求值时刻（Unix 秒；0 = 取系统当前时间）
    PowerState power;                      // 电源状态快照（第 4 轮续，审计 1.7）
    SessionState session;                  // 会话状态快照（第 4 轮续，审计 1.7）
    std::shared_ptr<const ServiceState> services;  // 服务状态快照（第 5 轮续，审计 1.6）

    // 空安全访问：null 返回空静态实例（求值/比较侧统一走这里，避免到处判空）。
    const std::vector<ProcessEntry>& Processes() const
    {
        static const std::vector<ProcessEntry> empty;
        return processes ? *processes : empty;
    }
    const std::vector<WindowEntry>& Windows() const
    {
        static const std::vector<WindowEntry> empty;
        return windows ? *windows : empty;
    }
    const ServiceState& Services() const
    {
        static const ServiceState empty;
        return services ? *services : empty;
    }

    // 可变构造 helper（测试/采集侧用）：惰性分配可变集合，返回可变引用；
    // 调用方填完后集合即为只读共享状态（不再经此 helper 修改已共享的快照）。
    std::vector<ProcessEntry>& MutableProcesses()
    {
        if (!processes) processes = std::make_shared<std::vector<ProcessEntry>>();
        return *std::const_pointer_cast<std::vector<ProcessEntry>>(processes);
    }
    std::vector<WindowEntry>& MutableWindows()
    {
        if (!windows) windows = std::make_shared<std::vector<WindowEntry>>();
        return *std::const_pointer_cast<std::vector<WindowEntry>>(windows);
    }
    ServiceState& MutableServices()
    {
        if (!services) services = std::make_shared<ServiceState>();
        return *std::const_pointer_cast<ServiceState>(services);
    }
};

// 事件源条件叶子的参数（与设备条件字段互斥；随规则持久化在 JSON: source 对象）。
struct EventSourceCondition {
    EventSourceType type = EventSourceType::None;
    // Process：进程名（可含 .exe）或路径匹配；事件类型（启动 / 正在运行）
    MatchPattern process;
    ProcessEventKind processEvent = ProcessEventKind::Running;
    // Window：窗口标题匹配 & 类名匹配（空 = 不限）
    MatchPattern windowTitle;
    MatchPattern windowClass;
    WindowEventKind windowEvent = WindowEventKind::Foreground;
    // Schedule：每天触发时刻（HH:MM，分钟精度）；星期掩码位 0=周一…6=周日
    int scheduleMinute = 8 * 60;    // 默认 08:00
    int scheduleDaysMask = 0x7F;    // 默认每天
    // Power（第 4 轮续）：电源条件类型 + 电量阈值
    PowerConditionType powerCond = PowerConditionType::OnAcPower;
    int batteryPercent = 20;        // BatteryBelow 阈值（0..100）
    // Session（第 4 轮续）：会话条件类型
    SessionConditionType sessionCond = SessionConditionType::Locked;
    // Service（第 5 轮续，审计 1.6）：服务名 + 期望状态
    std::wstring serviceName;                        // 如 "w32time"
    ServiceConditionType serviceCond = ServiceConditionType::Running;
};

// ---------------------------------------------------------------- 条件（支持嵌套）

struct ConditionNode;

struct ConditionGroup {
    LogicOp logic = LogicOp::And;
    std::vector<ConditionNode> children;
};

struct ConditionNode {
    bool isGroup = false;
    bool enabled = true;              // 条目级启用开关：禁用后该条件不参与求值
    ConditionGroup group;             // isGroup == true 时有效

    // ---- 形态一：按设备 ID / 分组匹配（旧版条件，完全兼容）----
    std::wstring deviceId;            // 设备 Id 或 "group:名称"；category/type 均为 Unknown 时生效
    ConditionState state = ConditionState::Connected;
    // 开机时该设备 / 设备组已连接的启动策略（仅设备 Id 形态的「触发条件」叶子有效；
    // 属性匹配叶子与排除条件不适用）。随规则条件保存（JSON: startup_policy），
    // 不是设备全局属性：同一设备在不同规则条件里互不影响。缺省 Inherit = Trigger。
    StartupDevicePolicy startupPolicy = StartupDevicePolicy::Inherit;

    // ---- 形态二：按类别 + 属性匹配（新版条件；category 或 type 非 Unknown 即为该形态）----
    DeviceCategory category = DeviceCategory::Unknown;   // 一级分类；Unknown = 任意
    DeviceType type = DeviceType::Unknown;               // 二级分类；Unknown = 该类下任意
    MatchPattern name;                // 设备名称/友好名/网卡名/别名
    std::wstring propertyKey;         // 属性键（volume_label/ssid/drive_letter/capacity/device_id/model/ip），空 = 不匹配属性
    MatchPattern property;            // 属性值匹配

    // ---- 设备类型专有设置（仅属性匹配叶子有效；None = 完全沿用旧语义）----
    SpecificCondition specific = SpecificCondition::None;
    int linkConnected = 1;                          // NetworkLink: 1=链路已连接, 0=未连接
    WifiSsidCondition wifiMode = WifiSsidCondition::ConnectedTo;
    MatchPattern ssid;                              // WifiSsid: 指定 SSID（空 pattern 时 ConnectedTo/DisconnectedFrom 回退为 Any/None）
    CountCompare countOp = CountCompare::GreaterThan;
    int countValue = 1;                             // DeviceCount: 比较阈值（0..64）

    // ---- 形态三：事件源条件（v3 新增；source.type != None 即为该形态）----
    EventSourceCondition source;
};

// ---------------------------------------------------------------- 程序

// 设备断开时对单个已拉起程序的处理策略（v4 起归属到每个程序，
// 不再是规则级配置；规则级 disconnect 仅用于旧配置载入迁移）。
struct DisconnectPolicy {
    DisconnectAction action = DisconnectAction::KeepRunning;
    int gracePeriodMs = 5000;
    bool forceTerminate = false;
    // CustomAction 预留：可指定触发的另一程序 ID 与延迟
    std::wstring customApplicationId;
    int customDelayMs = 0;
};

struct ApplicationConfig {
    std::wstring id;
    bool enabled = true;              // 条目级启用开关：禁用后规则不启动该程序
    bool askUser = false;             // 执行前向用户询问：true 时 daemon 弹确认框
    std::wstring name;
    std::wstring path;                // EXE 完整路径
    std::wstring workingDirectory;
    std::wstring arguments;
    InstancePolicy instancePolicy = InstancePolicy::Skip;
    int startupDelayMs = 2000;
    bool minimize = false;
    bool hidden = false;
    bool waitForProcess = false;
    bool runAsAdmin = false;

    // 从 Windows 启动项导入时的来源信息（用于展示与恢复）。
    // sourceStartupCategoryInt == -1 表示并非从启动项导入。
    std::wstring sourceStartupName;
    std::wstring sourceStartupLocation;
    int sourceStartupCategoryInt = -1;   // 对应 StartupCategory 的整数值
    bool sourceStartupIsHKLM = false;

    // 本程序自己的停止策略：设备断开时对这个程序做什么（v4 新增）。
    DisconnectPolicy disconnect;
};

// ---------------------------------------------------------------- 服务动作

// 规则对 Windows 系统服务的动作类型：无（保持不动）/ 启动 / 停止
enum class ServiceActionKind { None = 0, Start, Stop };

// 单个服务动作配置：设备插入/拔出时分别对服务做什么。
// name 为 SCM 服务键名（唯一标识）；displayName 冗余一份便于展示与日志。
struct ServiceActionConfig {
    std::wstring name;
    bool enabled = true;              // 条目级启用开关：禁用后规则不执行该服务动作
    bool askUser = false;             // 执行前向用户询问：true 时 daemon 弹确认框
    std::wstring displayName;
    ServiceActionKind connectAction = ServiceActionKind::None;     // 插入时
    ServiceActionKind disconnectAction = ServiceActionKind::None;  // 拔出时（None = 保持）
};

// ---------------------------------------------------------------- 规则执行策略

// 规则级执行策略（v5）：控制「何时触发、触发多频繁、断开后是否撤销、触发次数上限」。
// 与程序级 startupDelayMs / 停止策略正交，作用于整条规则的触发环节。
// daysMask 位 0=周一 … 位 6=周日；0 或 0x7F 均表示每天。
struct ExecutionPolicy {
    int triggerDelayMs = 0;          // 条件满足后延迟确认再执行；0=立即（延迟期内条件失效则取消）
    int cooldownMs = 0;              // 两次触发之间最小间隔；0=不限制（防设备抖动反复启停）
    int reconnectGraceMs = 0;        // 断开后重连宽限；宽限内重连则撤销断开动作
    int maxTriggers = 0;             // 最大触发次数；0=不限（计数仅在当前 daemon 进程内有效）
    // 条件持续满足期间周期性重执行：条件保持满足时每隔 N 毫秒重新执行一次；0=不重复
    // （与 cooldownMs 区别：cooldown 限「两次触发的最小间隔」，rearm 是「持续满足
    //   期间的周期动作」——如连接期间每 30 分钟同步一次；条件失效即停止周期）。
    int rearmIntervalMs = 0;
    bool timeWindowEnabled = false;  // 是否启用时间窗（仅约束触发，不主动结束已启动程序）
    int startMinute = 9 * 60;        // 时间窗开始（当日分钟数）
    int endMinute = 18 * 60;         // 时间窗结束（< startMinute 表示跨午夜至次日；相等表示全天）
    int daysMask = 0x7F;             // 适用星期掩码
};

inline int ParseHHMM(const std::wstring& s, int fallback) {
    if (s.size() != 5 || s[2] != L':') return fallback;
    auto digit = [](wchar_t c) { return c >= L'0' && c <= L'9' ? c - L'0' : -1; };
    const int h = digit(s[0]), h2 = digit(s[1]), m = digit(s[3]), m2 = digit(s[4]);
    if (h < 0 || h2 < 0 || m < 0 || m2 < 0) return fallback;
    const int hour = h * 10 + h2, minute = m * 10 + m2;
    if (hour > 23 || minute > 59) return fallback;
    return hour * 60 + minute;
}

inline std::wstring FormatHHMM(int minute) {
    minute = std::max(0, std::min(24 * 60 - 1, minute));
    wchar_t buf[8];
    swprintf(buf, 8, L"%02d:%02d", minute / 60, minute % 60);
    return buf;
}

inline bool DayMatchesMask(int daysMask, int weekdayMondayZero) {
    if (daysMask <= 0) return true;
    return (daysMask & (1 << weekdayMondayZero)) != 0;
}

inline bool InTimeWindow(const ExecutionPolicy& p, std::time_t now) {
    if (!p.timeWindowEnabled) return true;
    std::tm lt{};
    localtime_s(&lt, &now);
    const int cur = lt.tm_hour * 60 + lt.tm_min;
    const int today = (lt.tm_wday + 6) % 7;   // 周一=0 … 周日=6
    if (p.startMinute == p.endMinute) return DayMatchesMask(p.daysMask, today);
    if (p.startMinute < p.endMinute) {
        return DayMatchesMask(p.daysMask, today) &&
               cur >= p.startMinute && cur < p.endMinute;
    }
    // 跨午夜（如 22:00 → 次日 02:00）：午夜之后的时段属于「昨天」开启的窗口，
    // 星期判定必须用昨天的掩码位，否则周一晚上的窗口无法覆盖周二凌晨。
    if (cur >= p.startMinute) return DayMatchesMask(p.daysMask, today);
    if (cur < p.endMinute) return DayMatchesMask(p.daysMask, (today + 6) % 7);
    return false;
}

// ---------------------------------------------------------------- 动作步骤类型（v1.4 起归属于统一执行链）
// 借鉴 EventGhost 的动作链：程序控制、服务控制、动作与流程控制全部纳入启动/停止两条执行链。
enum class ActionStepKind : int {
    Wait = 0,            // 等待指定毫秒后再执行后续步骤
    RunApplication = 1,  // 启动指定程序（引用本例规则 applications 中的程序 Id）
    RunService = 2,      // 启动/停止指定 Windows 服务
    TriggerRule = 3,     // 触发另一条规则（规则间联动；带防循环深度限制）
    RunCommand = 4,      // 执行一段命令行（经 cmd.exe /c）
    // ---- 音频动作（第 4 轮续，审计 1.3）----
    SetDefaultAudio = 5, // 切换默认播放/录音设备（可逆：断开时按快照恢复）
    SetAudioVolume = 6,  // 设置系统音量 / 静音（可逆：断开时按快照恢复）
    // ---- 服务启动类型（第 6 轮 B，审计 1.6）----
    SetServiceStartType = 7, // 修改服务启动类型（自动 / 手动 / 已禁用）
    // ---- 文件操作动作（第 7 轮，审计 1.10；只做复制/移动/建目录，不做删除）----
    FileOperation = 8,
    // ---- 终止程序动作（v1.8.1）：与 RunApplication 相反，结束指定程序的全部运行实例 ----
    KillApplication = 9, // 终止本例规则 applications 中的程序（引用程序 Id；宽限期后强杀）
};

// 动作步骤：统一执行链中的「动作 / 流程控制」载荷（JSON: start_chain / stop_chain 中 kind=action）。
struct ActionStep {
    ActionStepKind kind = ActionStepKind::Wait;
    bool enabled = true;
    int delayMs = 0;                    // Wait：等待毫秒数（0..600000）
    std::wstring targetRuleId;          // TriggerRule：目标规则 Id
    std::wstring targetApplicationId;   // RunApplication：应用的 Id（引用 applications）
    std::wstring targetServiceName;     // RunService：服务名
    bool serviceStart = true;           // RunService：true=启动 / false=停止
    // ---- 服务等待与启动类型（第 6 轮 B，审计 1.6）----
    bool serviceWaitForState = false;   // RunService：启动/停止后等待服务达到目标状态
    int serviceTargetState = 4;         // RunService：目标状态（1=已停止 / 4=正在运行）
    int serviceWaitTimeoutMs = 30000;   // RunService：等待上限毫秒（0..600000；0=不限时）
    int serviceStartType = 3;           // SetServiceStartType：2=自动 / 3=手动 / 4=已禁用
    std::wstring commandLine;           // RunCommand：命令行
    std::wstring workingDirectory;      // RunCommand：工作目录（可空）
    bool waitCompletion = false;        // RunCommand：等待命令完成并读取退出码（缺省 false=旧即发即忘语义）
    int timeoutMs = 30000;              // RunCommand：等待超时毫秒（0=不限时，仍可被退出取消；钳制 0..600000）
    bool captureOutput = false;         // RunCommand：捕获 stdout+stderr 到结果（第 4 轮续；仅 waitCompletion=true 生效，上限 64KB）
    bool usePowerShell = false;         // RunCommand：用 Windows PowerShell 执行该命令（第 4 轮续，审计 1.12）
    // ---- 音频动作字段（第 4 轮续）----
    std::wstring audioEndpointId;       // SetDefaultAudio：目标端点 id（MMDevice 原始 id，不含 AUDIO\ 前缀）
    bool audioRender = true;            // SetDefaultAudio：true=播放 / false=录音；SetAudioVolume 同
    bool audioMute = false;             // SetAudioVolume：true=静音 / false=取消静音
    int audioVolumePercent = -1;        // SetAudioVolume：0..100 音量百分比；-1=不改音量（仅静音）
    // ---- 文件操作字段（第 7 轮，审计 1.10）----
    int fileOp = 0;                     // 0=复制文件 / 1=复制目录 / 2=移动文件 / 3=创建目录
    std::wstring fileSource;            // 源路径（支持 %USERPROFILE% 等环境变量）
    std::wstring fileDestination;       // 目标路径
    bool fileOverwrite = false;         // 是否允许覆盖已存在的目标文件（默认否）
    bool fileCreateDirs = true;         // 是否自动创建目标父目录
    // ---- 终止程序动作字段（v1.8.1）----
    int killGraceMs = 2000;             // KillApplication：优雅关闭宽限毫秒（0..600000；超时按 forceKill 处理）
    bool forceKill = true;              // KillApplication：宽限期满是否强制结束（false=只发关闭消息不杀）
    bool askUser = false;               // 执行前询问
};

// ---------------------------------------------------------------- 统一执行链（v1.4.0）
// 一条规则只有两条链：startChain（条件满足时）与 stopChain（条件失效 / 规则禁用时）。
// 程序控制、服务控制、动作与流程控制都是链项，不存在第二份手工维护的列表。
// 链内按 stage 分组：同一 stage 内的项目默认同时执行（parallel=true），
// 不同 stage 之间严格串行（stage 升序），「等待 / 阶段」即为显式屏障。
enum class ChainPhase : int { Start = 0, Stop = 1 };

enum class ChainItemKind : int {
    Application = 0,   // 程序控制
    Service = 1,       // 服务控制
    Action = 2,        // 命令 / 音频 / 文件 / 触发规则 / 等待 等
};

// 程序控制链项的操作：启动（launch，默认）或终止（terminate，v1.8.2 新增）。
// 「能否终止程序」不再靠流程里的独立动作项，而由程序链项自身选择：
// 启动链的 Application 项选终止 = 条件满足时结束该程序；停止链的终止 = 条件失效时结束。
enum class AppOperation : int {
    Launch = 0,     // 启动程序（旧行为，缺省）
    Terminate = 1,  // 终止程序：结束该程序的全部运行实例（宽限期后按 forceKill 强杀）
};

struct ChainItem {
    ChainItemKind kind = ChainItemKind::Action;
    bool enabled = true;
    int stage = 0;                 // 0..N：同 stage 并行，跨 stage 串行
    bool askUser = false;          // 执行前询问（对三类载荷统一生效）
    AppOperation appOp = AppOperation::Launch;  // kind=Application：启动 / 终止（缺省启动）
    ApplicationConfig app;         // kind=Application
    ServiceActionConfig service;   // kind=Service（按所在链取 connectAction / disconnectAction）
    ActionStep action;             // kind=Action
};

struct ChainConfig {
    bool parallel = true;          // 同 stage 内是否并行（默认同时执行）
    std::vector<ChainItem> items;
};

// ---------------------------------------------------------------- 场景 / 模式（v3 新增）
// 借鉴 EventGhost 的 EnableExclusive：场景（模式）是一组规则 Id 的集合，
// 切换到某个场景时，被它包含的规则启用、其它规则禁用，实现「模式切换」。
struct SceneConfig {
    std::wstring id;
    std::wstring name;
    std::vector<std::wstring> ruleIds;   // 本场景启用（独占）的规则 Id 列表
};

struct RuleConfig {
    std::wstring id;
    std::wstring name;
    std::wstring description;
    bool enabled = true;
    int priority = 0;
    bool notifyOnExecution = false;   // 规则级 Windows 通知开关（需设置页总开关开启；审计 1.11）
    ConditionGroup conditions;        // Include 条件（AND/OR/NOT 组合）
    ConditionGroup exclusions;        // Exclude 条件（默认 OR 组；空组 = 无排除）。
                                      // 最终语义：conditions 满足 且 exclusions 不满足才触发。
    ExecutionPolicy execution;        // 规则级执行策略（v5 新增；旧配置缺省全 0 = 不限制）
    ChainConfig startChain;           // 启动执行链（条件满足时）
    ChainConfig stopChain;            // 停止执行链（条件失效 / 规则禁用时）

    ChainConfig& chain(ChainPhase phase) {
        return phase == ChainPhase::Stop ? stopChain : startChain;
    }
    const ChainConfig& chain(ChainPhase phase) const {
        return phase == ChainPhase::Stop ? stopChain : startChain;
    }

    void addApplication(const ApplicationConfig& a, ChainPhase phase = ChainPhase::Start, int stage = 0) {
        ChainItem it; it.kind = ChainItemKind::Application; it.stage = std::max(0, stage);
        it.enabled = a.enabled; it.askUser = a.askUser; it.app = a;
        chain(phase).items.push_back(std::move(it));
    }
    void addService(const ServiceActionConfig& s, ChainPhase phase = ChainPhase::Start, int stage = 0) {
        ChainItem it; it.kind = ChainItemKind::Service; it.stage = std::max(0, stage);
        it.enabled = s.enabled; it.askUser = s.askUser; it.service = s;
        chain(phase).items.push_back(std::move(it));
    }
    void addAction(const ActionStep& a, ChainPhase phase = ChainPhase::Start, int stage = 0) {
        ChainItem it; it.kind = ChainItemKind::Action; it.stage = std::max(0, stage);
        it.enabled = a.enabled; it.askUser = a.askUser; it.action = a;
        chain(phase).items.push_back(std::move(it));
    }

    // 只读投影：供摘要、试运行与单测按类型查看链项（不另存数组）。
    std::vector<ApplicationConfig> applicationsOf(ChainPhase phase = ChainPhase::Start) const {
        std::vector<ApplicationConfig> out;
        for (const auto& it : chain(phase).items)
            if (it.kind == ChainItemKind::Application) out.push_back(it.app);
        return out;
    }
    std::vector<ServiceActionConfig> servicesOf(ChainPhase phase = ChainPhase::Start) const {
        std::vector<ServiceActionConfig> out;
        for (const auto& it : chain(phase).items)
            if (it.kind == ChainItemKind::Service) out.push_back(it.service);
        return out;
    }
    std::vector<ActionStep> actionsOf(ChainPhase phase = ChainPhase::Start) const {
        std::vector<ActionStep> out;
        for (const auto& it : chain(phase).items)
            if (it.kind == ChainItemKind::Action) out.push_back(it.action);
        return out;
    }
};

// 规则优先级比较（RuleEngine 同一轮同时命中的规则按「数值越小越先执行」排序）。
// 内联纯函数：供引擎与单测共用，避免把 priority 语义锁死在私有实现里。
inline bool RulePriorityLess(const RuleConfig& a, const RuleConfig& b) {
    return a.priority < b.priority;
}

// ---------------------------------------------------------------- 进程归属

// 由 Launcher 启动的进程记录。关闭时必须同时校验 PID 与创建时间，
// 防止 PID 复用误杀无关进程。
struct OwnedProcess {
    std::wstring ruleId;
    std::wstring applicationId;
    DWORD pid = 0;
    FILETIME creationTime{};
    std::wstring executablePath;
    TimePoint launchTime{};
};

// ---------------------------------------------------------------- 配置

struct Settings {
    bool startWithWindows = false;
    bool minimizeToTrayOnStart = false;
    bool minimizeToTrayOnClose = true;
    std::wstring theme = L"system";   // light / dark / system
    std::wstring language = L"auto";  // auto / zh-CN / en-US（随设置存放在 config\rules.json）
    bool enableLogging = false;       // 默认关闭日志，避免磁盘占用
    int logLevel = 2;                 // 0=Error 1=Warning 2=Info 3=Debug
    int logRetentionDays = 1;         // 默认只保留 1 天日志
    int logMaxFileSizeKb = 1024;      // 单个日志文件上限（KB），0=不限；超限自动滚动到 -001/-002...
    std::wstring logDirectory;        // 为空表示程序目录下 logs
    int usbDebounceMs = 500;
    int bluetoothDebounceMs = 1500;
    int displayDebounceMs = 1500;
    int pnpDebounceMs = 500;
    int networkDebounceMs = 1000;     // 网络/SSID 状态防抖（SSID 变化需连续两次轮询一致）
    int stateStableCount = 2;
    int duplicateSuppressMs = 2000;
    // 过滤投屏/网络发现设备（DLNA 媒体中心、电视投屏端点等 UPnP/WSD 软件设备）。
    // 这类设备随局域网/网络适配器状态成批进出事件流（网络一抖就刷屏），
    // 且用户无法对其配置启动规则，默认过滤（新功能 1.1.0，可关）。
    bool filterCastDevices = true;
    // 设备页「隐藏分类」多选：要隐藏的设备类型名集合（DeviceType 枚举名，
    // 如 "Bluetooth"/"Display"/"Microphone"）。仅 UI 层消费（daemon 持久化但不解释）。
    // 空集 = 不隐藏任何类型；投屏/网络发现设备的隐藏由 filterCastDevices 单独控制。
    std::vector<std::string> hiddenDeviceTypes;
    // MCP（Model Context Protocol）服务端：开放本机接口供外部 agent 创建/
    // 编辑/管理全部规则（v1.7.0）。仅绑定 127.0.0.1；token 为空 = 不鉴权。
    bool mcpEnabled = false;
    int mcpPort = 9377;
    std::wstring mcpToken;
    // Windows 通知（审计 1.11）：总开关 + 分项开关（运行成功 / 运行失败含部分失败）
    bool notificationsEnabled = false;
    bool notifyOnSuccess = true;
    bool notifyOnFailure = true;
};

struct Config {
    // v2：规则新增 exclusions（排除条件组）、条件支持类别/属性匹配、设备带属性快照。
    // v3：规则新增事件源条件（进程/窗口/定时）、动作链（action_steps）、场景（scenes）。
    // v1/v2 配置可无损读取（旧字段按默认值解析）。
    int version = 3;
    Settings settings;
    std::vector<RuleConfig> rules;
    std::vector<DeviceMeta> deviceMetas;   // 别名/分组；旧配置缺失即为空
    std::vector<SceneConfig> scenes;       // 场景/模式（v3 新增）；旧配置缺失即为空
};

/// <summary>配置导入预览：只读对比导入文件与当前配置的差异，供用户确认后再覆盖。</summary>
struct ConfigPreview {
    int version = 0;
    int currentRuleCount = 0;
    int importedRuleCount = 0;
    int currentMetaCount = 0;
    int importedMetaCount = 0;
    int addedRules = 0;
    int removedRules = 0;
    int changedRules = 0;
    int changedSettings = 0;
    std::vector<std::wstring> ruleChanges;     // 人可读的规则差异行（新增/删除/修改）
    std::vector<std::wstring> settingChanges;  // 人可读的设置差异行（字段名: 旧值 -> 新值）
    std::vector<std::wstring> warnings;        // 迁移/兼容提示（如非法正则降级）
};

/// <summary>配置文件校验结果（config.validate）。</summary>
struct ConfigValidation {
    bool valid = false;
    int version = 0;
    int ruleCount = 0;
    int metaCount = 0;
    std::vector<std::wstring> errors;
    std::vector<std::wstring> warnings;
};

// ---------------------------------------------------------------- 启动策略解析
// 启动策略绑定在规则的具体设备 / 设备组条件上（ConditionNode::startupPolicy），
// 不是设备的全局属性：同一台设备在不同规则条件里可以设置不同的启动策略。
// 对一条规则中的设备（deviceId），开机时生效的策略按下面顺序求出：
//   1. 条件树里设备 Id 条件叶子（device == 该设备）自身设置的策略
//   2. 设备未单独设置时：设备所属分组（DeviceMeta::group）对应的 group:分组名
//      条件叶子设置的策略
//   3. 都未设置 → 内置默认 Trigger（补触发一次）
// 属性匹配叶子（category/type）不绑定具体设备，不承载策略，按默认 Trigger 处理。

// 查找条件树里指定 target（设备 Id 或 "group:分组名"）的显式策略；没有返回 Inherit。
inline StartupDevicePolicy ConditionStartupPolicyFor(const ConditionGroup& g,
                                                     const std::wstring& target) {
    for (const auto& n : g.children) {
        // 禁用组整体不参与求值，也不应贡献启动策略（与 CollectConditionStartupPolicies 口径一致）
        if (!n.enabled) continue;
        if (n.isGroup) {
            const auto p = ConditionStartupPolicyFor(n.group, target);
            if (p != StartupDevicePolicy::Inherit) return p;
            continue;
        }
        if (n.deviceId.empty()) continue;
        if (n.deviceId == target && n.startupPolicy != StartupDevicePolicy::Inherit) {
            return n.startupPolicy;
        }
    }
    return StartupDevicePolicy::Inherit;
}

// 收集条件树里所有设备 Id 形态叶子（启用）-> (target, 策略)。
// 属性匹配叶子与嵌套组内叶子递归展开；禁用叶子不参与。
inline void CollectConditionStartupPolicies(const ConditionGroup& g,
                                            std::vector<std::pair<std::wstring, StartupDevicePolicy>>& out) {
    for (const auto& n : g.children) {
        if (!n.enabled) continue;
        if (n.isGroup) { CollectConditionStartupPolicies(n.group, out); continue; }
        if (!n.deviceId.empty() && n.startupPolicy != StartupDevicePolicy::Inherit) {
            out.emplace_back(n.deviceId, n.startupPolicy);
        }
    }
}

// 在 metas 里查设备所属分组（无分组返回空串）。
inline std::wstring DeviceGroupOf(const std::vector<DeviceMeta>& metas, const std::wstring& deviceId) {
    for (const auto& m : metas) {
        if (m.deviceId == deviceId) return m.group;
    }
    return {};
}

// 按规则条件解析指定设备（deviceId）在开机时生效的策略：设备条件 > 所在分组的条件 > Trigger。
inline StartupDevicePolicy ResolveStartupPolicyForRule(const RuleConfig& rule,
                                                       const std::wstring& deviceId,
                                                       const std::vector<DeviceMeta>& metas) {
    StartupDevicePolicy p = ConditionStartupPolicyFor(rule.conditions, deviceId);
    if (p == StartupDevicePolicy::Inherit) {
        const std::wstring group = DeviceGroupOf(metas, deviceId);
        if (!group.empty()) {
            p = ConditionStartupPolicyFor(rule.conditions, L"group:" + group);
        }
    }
    if (p == StartupDevicePolicy::Inherit) p = StartupDevicePolicy::Trigger;
    return p;
}

// ---------------------------------------------------------------- 试运行（dry-run）
// 试运行只读设备快照与进程状态，不启动/关闭任何程序；
// 下面结构既是引擎输出，也是 IPC rule.dry_run 的 JSON 映射源。

enum class PlannedAction {
    Launch = 0,          // 将启动
    SkipAlreadyRunning,  // 已在运行，按策略跳过
    ActivateExisting,    // 已在运行，激活已有窗口
    SingleInstanceSkip,  // 已有本程序管理的实例
    AskUser,             // 需询问用户（试运行不弹窗）
    MissingPath,         // 未配置路径，无法启动
};

/// <summary>单个条件节点的求值结果（含子节点，用于条件解释）。</summary>
struct ConditionEval {
    bool met = false;
    bool isGroup = false;
    LogicOp logic = LogicOp::And;     // isGroup 时有效
    std::wstring target;              // 设备 Id 或 "group:名称"
    ConditionState state = ConditionState::Connected;
    std::wstring detail;              // 人可读解释（中文）
    std::vector<ConditionEval> children;
};

/// <summary>单个程序在本次试运行中的计划动作。</summary>
struct ActionPlan {
    std::wstring appName;
    std::wstring path;
    int delayMs = 0;
    PlannedAction action = PlannedAction::Launch;
    std::wstring reason;              // 人可读解释（中文）
};

/// <summary>单条规则的试运行结果。</summary>
struct RulePlan {
    std::wstring id;
    std::wstring name;
    bool enabled = true;
    bool matched = false;             // 条件是否成立（与 enabled 无关）
    ConditionEval conditions;
    ConditionEval exclusions;         // 排除条件求值结果（空组显示「无排除」）
    int delayMs = 0;                  // 取所有程序 startupDelayMs 的最大值
    std::vector<ActionPlan> actions;
    std::vector<std::wstring> serviceSummary;  // 服务动作摘要（每行一条，人可读）
    std::vector<std::wstring> actionStepSummary;  // 动作链摘要（v3：每个启用步骤一行，人可读）
    std::wstring disconnectSummary;   // 条件失效时的处置摘要
    std::wstring executionSummary;    // 规则执行策略摘要（试运行只读展示）
};

/// <summary>试运行所需的只读上下文；由调用方注入，便于单元测试。</summary>
struct DryRunContext {
    std::vector<DeviceInfo> devices;
    std::vector<DeviceMeta> metas;
    // 程序路径 -> 进程 Id（0 表示未运行）。 daemon 侧由 ProcessDetector 填充。
    std::unordered_map<std::wstring, uint32_t> running;
    // 由 Launcher 管理的进程（用于 SingleInstance 判定）。
    std::vector<OwnedProcess> owned;
    // 事件源上下文（v3：进程/窗口/定时条件求值用）；缺省为空 → 事件源条件视为未满足。
    SourceContext source;
};

// ---------------------------------------------------------------- 日志/启动项

struct LogEntry {
    TimePoint time{};
    EventType type = EventType::Info;
    int level = 2;
    std::wstring device;
    std::wstring rule;
    std::wstring action;
    std::wstring result;
};

enum class StartupCategory {
    OwnAutostart = 0,     // Launcher 自身自启动
    RegistryRun,          // HKCU/HKLM Run
    StartupFolder,        // 开始菜单启动文件夹
    ScheduledTask,        // 任务计划程序
    Migrated              // 已被转移到设备关联（原始项已禁用）
};

struct StartupItem {
    std::wstring name;
    std::wstring command;
    std::wstring location;            // 注册表路径 / 文件夹 / 任务名
    StartupCategory category = StartupCategory::RegistryRun;
    bool enabled = true;
    bool isHKLM = false;
    std::wstring associatedRuleId;    // 转移后关联的规则
};

} // namespace hl
