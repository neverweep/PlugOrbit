# 产品能力审计（PRODUCT_AUDIT）

> 审计基线：commit `c32b935`（2026-12-28），源码约 14,706 行 C++（src/*.cpp/h）+ 19,079 行 C#/XAML（src/ui），177 个受控文件，C++ 单元测试 136 项（本机实跑 136 passed / 0 failed）。
> 审计方法：逐能力核对**调用链、数据模型与测试**；README、注释、界面占位不作为实现证据。
> 状态标记：`完整` 已完整实现 / `体验不足` 已实现但体验不足 / `部分` 部分实现 / `未实现` / `风险` 有可靠性·安全风险。
> 本文件随每轮任务更新。功能候选池（任务书 5.1–5.13）均为规划方向，**不代表当前版本已支持**。

## 1. 能力矩阵

### 1.1 设备与硬件事件（任务书 5.1）—— `完整`（基础）+ `部分`（扩展）

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| USB / PnP 设备连接断开事件（广播主通道） | 完整 | `src/hardware/UsbMonitor.cpp`、`PnpMonitor.cpp`；`DaemonMain.cpp:350` WM_DEVICECHANGE 转发 |
| 蓝牙配对设备连接状态（轮询确认） | 完整 | `BluetoothMonitor.cpp`（enumeratePaired/verifyConnectionStates，15s 校验 `DaemonMain.cpp:38,493`） |
| 显示器连接断开（快照差分） | 完整 | `DisplayMonitor.cpp:113-190`（EnumDisplayDevices + WM_DISPLAYCHANGE → DisplayChanged） |
| 有线/无线网卡连接状态 + SSID | 完整 | `NetworkMonitor.cpp`（GetAdaptersAddresses+GetIfEntry2+WlanQueryInterface，3s 轮询 + SSID 两轮确认 `:216-230`） |
| 存储物理盘/逻辑卷/卷标/盘符/容量 | 完整 | `StorageMonitor.cpp`（SetupAPI+IOCTL_STORAGE_QUERY_PROPERTY、VOL\\guid、GetVolumeInformationW、卷挂载等待重试） |
| 设备细分类型（U盘/移动硬盘/SD卡/鼠标/键盘/摄像头/麦克风） | 完整 | `Types.h:28-36` DeviceType 0..14；`PnpMonitor.cpp:17-31` AudioEndpoint→麦克风识别 |
| 物理设备去重（复合设备多接口） | 完整 | `Types.h:143-144` physicalId；`DeviceRegistry.cpp:103-114` connectedCount 按 physicalId 去重 |
| 名称/卷标/SSID 通配符·正则匹配 + 排除 | 完整 | `MatchPattern.cpp`（28 测试）、条件 exclusions 组（`ConditionEval.cpp`） |
| 设备别名 / 分组 / 忽略 / 隐藏分类 / 投屏过滤 | 完整 | `Settings.filterCastDevices/hiddenDeviceTypes`（`DevicePage.xaml.cs:232,301`；`PnpMonitor.cpp:82` IsNetworkDiscoveryDeviceId） |
| 开机启动策略（补触发/仅快照/不处理/继承，逐规则逐设备） | 完整 | `Types.h` StartupDevicePolicy；`RuleEngine.cpp:224-258` suppressedForRule/isReplayForRule |
| 设备属性变化 / 异常 / 重连事件 | 未实现 | 各 Monitor 仅产出状态翻转事件；无属性差分事件、无异常/重连语义 |
| 设备身份跨接口稳定（VID/PID+序列号） | 部分 | identity.serial/vid/pid 已采集（`UsbMonitor.cpp`）；规则条件不支持「同 VID/PID 任意序列」的稳定匹配形态 |

### 1.2 网络与连接（5.2）—— `部分`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 有线/无线连接断开事件与条件 | 完整 | `NetworkMonitor.cpp:233` verifyNetworkStates 差分 → NetworkConnected/Disconnected |
| SSID 条件（当前连接） | 完整 | SpecificCondition::WifiSsid；`ConditionEval.cpp`；SsidChanged 事件（两轮确认） |
| 链路/网卡名/IP/MAC 属性条件 | 完整 | `NetworkMonitor.cpp:218` attributes link/ip/ssid/adapter/mac |
| BSSID / 网络类别(公用/专用) / 网关 DNS / 默认路由 | 未实现 | NetworkMonitor 无对应采集 |
| VPN 状态 / 可达性 / 连通性探测 / 流量 | 未实现 | 无 IcmpSendEcho/RasDial 等 API 引用（grep 证实） |
| 网络动作（启停适配器/连断 Wi-Fi/VPN/自定义） | 未实现 | 无 WlanConnect/WlanDisconnect/SetIfAdminStatus 引用（grep 证实） |
| 凭据处理 | 完整（不采集） | 全代码无密码/凭据存储路径；仅判断当前 SSID，不扫描不保存 |

### 1.3 音频与声音设备（5.3）—— `完整`（第 4 轮续：端点发现/热插拔/音量/静音/默认设备切换）

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 音频端点事件 / 默认设备切换 / 音量静音 / Audio Session | 未实现 | 全 src 无 mmdeviceapi/IMMDevice/IAudioEndpointVolume/audioses 引用（grep 证实） |
| 音频设备到达（作为 PnP 插拔事件） | **完整（第 4 轮续：端点枚举 + 热插拔 + 音量/静音 + 默认设备切换）** | `AudioMonitor.{h,cpp}`（Core Audio MMDevice 枚举 Render/Capture，3s 轮询差分 → 4 个音频事件，首轮建基线）；`DeviceType::Speaker=15`/`AudioInput=16`；**新增音频动作** `ActionStepKind::SetDefaultAudio`（IPolicyConfig 未公开 COM 三角色切换）+ `SetAudioVolume`（IAudioEndpointVolume 音量/静音），UI 动作链可配；**R5 最小快照层** `ResourceSnapshot`（按资源记原值/所有权，断开时仅当当前值仍是我们设的值才恢复，用户手改不覆盖）；实机：音量 42% / 默认设备切换均成功并已恢复原状 |

### 1.4 显示器与显示设置（5.4）—— `部分`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 连接/断开事件 + 设备身份（EDID 厂商/型号/序列） | 完整 | `DisplayMonitor.cpp:20-65` EDID 解析、normalizeDevicePath |
| 数量条件 | 完整 | SpecificCondition::DeviceCount（`ConditionEval.cpp:267` 显示器计数） |
| 主显变化 / 分辨率 / 刷新率 / 方向 / 缩放 / HDR 事件 | 未实现 | 无 QueryDisplayConfig/SetDisplayConfig 引用（grep 证实） |
| 显示动作（切主显/改分辨率/亮度/HDR/显示模式） | 未实现 | 无任何显示设置写入 API |
| 夜间模式/色温 | 未实现 | 无 SetDeviceGammaRamp 引用 |

### 1.5 应用 / 进程 / 窗口（5.5）—— `部分`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 程序启动（含 MSIX/UWP 激活、管理员提权、隐藏/最小化） | 完整 | `ProcessLauncher.cpp`（ResolveMsixAumid、launchElevated）；`LauncherTests.cpp` 3 测试 |
| 实例策略（跳过/激活/新实例/单实例/询问） | 完整 | `RuleEngine.cpp:518-541`；DryRun 逐策略解释（`DryRun.cpp:69-91`） |
| 进程归属（PID+创建时间防复用） | 完整 | `Types.h` OwnedProcess；`ProcessTerminator::closeOwned` |
| 多规则共享保护（不误关他规则的程序） | 完整 | `ProcessCoordinator` declareNeed/releaseNeed/canClose；`RuleEngine.cpp:81-92` 热重载后重新声明 |
| 手动启动的程序不被接管/关闭 | 完整 | ProcessManager 只登记自启进程；验收 S03 |
| 前台窗口 / 进程运行状态作为条件 | 完整 | `ConditionEval.cpp:440-480` EvaluateSourceLeaf；1s 轮询 `DaemonMain.cpp:54-55,505` |
| 定时（星期+分钟）条件 | 完整 | `SourceFeatureTests.cpp:141` |
| 崩溃 / 无响应 / CPU·内存阈值事件 | 未实现 | 无 IsHungAppWindow/性能计数引用（grep 证实） |
| 窗口管理动作（最小化/移动/虚拟桌面） | 部分 | 仅 activateWindow(pid)（`ProcessLauncher.cpp:332`）；无其它窗口动作 |
| 全屏检测 | 未实现 | 无 |
| 等待进程（waitForProcess 字段） | **完整（第 4 轮接线）** | UI 复选框全链路 + 引擎消费（`RuleEngine::launchApplication` 启动后等待退出再继续，上限 10 分钟、分片 100ms、daemon 退出/配置热重载可中断；`ProcessLauncher::waitForExit` 权限不足不阻塞）；实机探针验证双程序顺序执行（长任务 ping 等待 ~5s 后短任务才启动）；测试 151 项含 waitForExit 2 项 |
| 异常退出有限重启 | 未实现 | 无 |

### 1.6 服务与任务（5.6）—— `部分`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 服务列表（名称/显示名/状态/启动类型） | 完整 | `ServiceManager.cpp:319`（QUERY_SERVICE_CONFIG） |
| 启动/停止服务（单服务 + 批量合并一次 UAC） | 完整 | `ServiceManager.cpp:329,347`；规则级 services + 动作链 RunService 双入口 |
| 服务名注入防护（提权命令行） | 完整 | `ServiceManager.cpp:44`（拒绝 cmd 元字符/引号/控制字符） |
| 服务状态变化事件（事件源条件） | **已实现（第 5 轮续：事件源条件，非等待/启动类型修改）** | `EventSourceType::Service=6` + `ServiceConditionType{Running,Stopped}` + `SourceContext.services`；`ConditionEval` Service 分支（大小写不敏感、未采集不误触发）；daemon `collectSourceContext` 只查被引用服务名的 `ServiceManager::QueryState`（无服务规则零系统调用）；`RuleEngine::updateSourceContext` `sameSvc` 差分 → 启停触发重求值；UI 事件源下拉「服务」+ 服务名/状态下拉；ModelJson/C#/IPC 全链路；2 项单测 |
| 等待达到状态 / 启动类型修改 | **完整（第 6 轮 B，审计 1.6）** | `ServiceManager::SetStartType`（`ChangeServiceConfigW` + UAC `sc.exe` 兜底 + `QueryServiceConfigW` 读回复核）、`WaitForTargetState`（目标状态 1/4 + 超时 0..600000ms）；`ActionStepKind::SetServiceStartType=7` + `service_wait_for_state`/`service_target_state`/`service_wait_timeout_ms`/`service_start_type` 全链路（C++ JSON ↔ C# IPC ↔ 规则编辑器动作链表单 ↔ 试运行摘要）；`ServiceStepTests.cpp` 实机读回校验 + 单测 |
| 计划任务（枚举/启停） | **部分（第 4 轮续：枚举已实现，启停未做）** | 枚举：daemon `StartupManager::enumerateScheduledTasks`（ITaskService COM）+ UI `LocalCapabilities.ScanScheduledTasks`（动态 COM Schedule.Service，Category=5，递归子文件夹）——只读，启停待做 |

### 1.7 电源 / 会话（5.7）—— `完整`（第 4 轮续：电源/会话事件源条件）

无 WM_POWERBROADCAST / GetSystemPowerStatus / RegisterPowerSettingNotification / LockWorkStation 引用（grep 证实）。
| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 电源状态条件（AC 供电 / 电池供电 / 电量阈值 / 充电中） | **完整（第 4 轮续）** | `EventSourceType::Power` + `PowerConditionType`；daemon `GetSystemPowerStatus` 每秒采集；`WM_POWERBROADCAST` 即时刷新；UI 事件源下拉「电源」+ 条件/阈值 |
| 会话状态条件（锁屏 / 解锁 / 已登录 / 未登录） | **完整（第 4 轮续）** | `EventSourceType::Session` + `SessionConditionType`；`WTSRegisterSessionNotification` → `WM_WTSSESSION_CHANGE`；`OpenInputDesktop` 判锁屏；UI 事件源下拉「会话」 |

### 1.8 输入设备 / 隐私边界（5.8、5.12）—— `未实现`（合规默认）

无键盘/鼠标输入采集、无剪贴板读取（grep 证实：OpenClipboard 零引用）。摄像头/麦克风仅作为插拔设备（不采集使用状态）。**符合隐私红线设计。**

### 1.9 蓝牙外设（5.9）—— `部分`

配对设备枚举 + 连接状态确认（事件与条件）完整；连接/断开/配对管理动作未实现。

### 1.10 文件 / 存储（5.10）—— `部分`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 卷挂载/卸载事件、卷标/盘符/容量条件 | 完整 | `StorageMonitor.cpp:350-365,464-481` |
| 剩余空间阈值 | **完整（第 4 轮续）** | `StorageMonitor` 两处 `GetDiskFreeSpaceExW` 已读 freeBytes → 新增属性 `free_bytes`/`free_text`；`ConditionEval` 属性匹配新增 `free_capacity`（复用 `MatchCapacity`，支持 >=/<=/</>/= 与 GB/MB 单位）；UI 属性下拉加「剩余容量」选项（L10n 1268 对称）；2 项条件单测（阈值语义 + 与 capacity 不串用）通过；**实机限制**：存储监控只收可移动盘（USB/SD），本机无可移动盘无法实机验证卷属性 |
| 文件复制/移动/备份动作 | **完整（第 7 轮，审计 1.10）** | `src/process/FileAction.{h,cpp}`（复制文件 / 递归复制目录 / 移动文件 / 创建目录；支持 `%USERPROFILE%` 等环境变量、默认不覆盖、自动建目标父目录；拒绝盘根/通配符/目标位于源内，支持取消；**不做任何删除**）；`ActionStepKind::FileOperation=8` + `file_op`/`file_source`/`file_destination`/`file_overwrite`/`file_create_dirs` 全链路（C++ JSON ↔ C# IPC ↔ 规则编辑器动作链表单 ↔ 试运行摘要 ↔ 规则执行日志）；`tests/FileActionTests.cpp` 8 项单测；实机探针 `scripts/probe-file-action.py` 与 UIA 表单探针 `scripts/probe-file-action-ui.py` 均 PASS |

### 1.11 通知 / 交互（5.11）—— `部分`（Windows 通知已实现；声音提示 / 免打扰时段未做）

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 执行前询问（独立 Prompt.exe，双语+主题+60s 超时+退出取消） | 完整 | `UserPrompt.cpp`、`PromptMain.cpp`；动作链/服务/程序各入口均接入 |
| 托盘快速操作（暂停/恢复、场景切换） | 完整 | `TrayIcon.cpp`（owner-draw、双语、kSceneMenuBase）；`DaemonMain.cpp:295-299` 暂停四联动 |
| Windows 通知（运行成功 / 运行失败含部分失败） | **完整（第 20 轮）** | `WindowsNotifier.{h,cpp}`（WinRT `Windows.UI.Notifications.ToastNotification` + 自动注册带 `PlugOrbit.DesktopApp` AUMID 的开始菜单快捷方式）；`NotificationPolicy.h` 三层开关（设置总开关 `notifications_enabled` + 分项 `notify_on_success`/`notify_on_failure` + 单规则 `notify_on_execution`）；`RunResultAggregator` + `StateManager::setResult` 观察者 + `RuleEngine::executeChain` RAII 聚合（全成功 / 全失败 / 部分失败）；`notification.test` IPC + 设置页「测试通知」按钮；`RunCommand` 成功路径补记 `setResult(true)`；实机 UIA 11/11 PASS |
| 声音提示 / 免打扰时段 | 未实现 | 无相关实现（本轮仅做 Windows Toast 通知） |

### 1.12 自定义命令与外部集成（5.13）—— `完整`（命令执行器 + 等待 + 输出捕获 + PowerShell 步骤已交付；外部事件 API 未实现）

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 动作链 RunCommand（可靠化） | **已完整实现（第 1 轮）** | `src/process/CommandRunner.cpp`：GetSystemDirectory 显式路径（不经 PATH）、`cmd.exe /d /s /c`、CREATE_NO_WINDOW、等待路径 Job Object 超时/取消终止整树、100ms 分片可中断等待、退出码语义（0=成功）；`CommandRunnerTests.cpp` 10 用例全绿 |
| 等待完成 + 退出码 + 超时取消 | 已实现（第 1 轮交付） | ActionStep.waitCompletion/timeoutMs（缺省 false/30000，旧配置兼容）；`RuleEngine.cpp` RunCommand 分支四路结果处理 + StateManager.setResult；DEVELOPMENT_LOG 第 1 条 |
| 输出捕获 | **已完整实现（第 4 轮续）** | `ActionStep.captureOutput` + `capture_output` JSON + `CommandRunner` 匿名管道捕获 stdout+stderr（64KB 上限，后台读线程防管道缓冲死锁）+ 引擎写日志「Command output: ...」+ UI 复选框「捕获命令输出」；4 项单测 + `probe-capture-output.py` 实机 PASS×2 |
| PowerShell 专用步骤 | **已完整实现（第 5 轮）** | `ActionStep.usePowerShell` + `use_powershell` JSON（缺省 false 兼容旧配置）+ `CommandRunner::buildPowerShellCommandLine`（System32\WindowsPowerShell\v1.0\powershell.exe，不经 PATH；-NoProfile -ExecutionPolicy Bypass -NonInteractive -Command，仍由 cmd /s /c 包裹，共用等待/退出码/超时杀树/输出捕获内核）；`RuleEngine` 透传 `usePowerShell`；DryRun 摘要「Run PowerShell script: ...」；UI 复选框「用 PowerShell 执行」+ C# 模型/IPC/CloneStep 全链路；3 项单测（cmdline 形态 / 真实进程退出码+输出 / JSON 往返） |
| 本地外部事件 API（Named Pipe/HTTP 入站） | 未实现 | IPC 管道仅服务 UI（DACL 限本用户）；无对外事件接口 |

### 1.13 统一模型 / 规则引擎（任务书 6）—— `完整`（核心）+ 缺口清单

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 条件 AND/OR/NOT 嵌套组 + 排除组 | 完整 | `ConditionEval.cpp`；ConditionTests 8 项；空组恒 false 语义 |
| 属性匹配（Contains/Exact/Wildcard/Regex，大小写不敏感） | 完整 | `MatchPattern.cpp`（28 测试）；非法正则降级 + 日志（`ConfigManager SanitizeRegexPatterns`） |
| 事件源条件（进程/窗口/定时） | 完整 | SourceFeatureTests 11 项；daemon 1s 轮询差分触发 |
| 触发延迟（延迟期失效自动取消） | 完整 | `RuleEngine.cpp:380-420` delayToken + needsMet 校验 |
| 冷却 / 次数上限 / 重连宽限 / 时间窗+星期（跨午夜） | 完整 | `RuleEngine.cpp:334-367` applyMatched；`Types.h InTimeWindow`（昨天掩码）；RegressionTests 9 项 |
| 防抖 / 重复抑制（按事件形态键） | 完整 | `EventDispatcher.cpp:94-110`（键含事件形态，反向事件不吞）；Settings 五类防抖热更新 |
| 规则联动 TriggerRule（深度 8 + 环检测） | 完整 | `RuleEngine.cpp:713-742` ancestors 链 |
| 动作代次（配置热重载作废在途动作） | 完整 | `RuleEngine.cpp:44-93` rulesUnchanged 判定 + generation_ 校验 |
| 试运行（只读求值 + 逐条件解释） | 完整 | `DryRun.cpp`；DryRunTests 15 项；daemon rule.dry_run 支持草稿 |
| 规则诊断（运行时状态 + 最近日志 + 一句话结论） | 完整 | rule.diagnose（`IpcDataHandlers.cpp:378-446`） |
| **规则优先级（priority 字段）** | **完整（第 4 轮接线）** | `Types.h:502` + `RulePriorityLess` 内联比较器；`RuleEngine::evaluateFiltered` 对同轮命中的 `toMatch`/`toUnmatch` 按 priority 升序 stable_sort（数值越小越先执行，同值保持收集序）；6 项单测 + 实机探针 `probe-priority.py` 验证双规则同轮命中时 priority 1 先于 9 执行（与配置数组顺序相反） |
| **状态稳定次数（stateStableCount）** | **完整（第 4 轮接线，轮询通道）** | `Types.h:542` -> `DeviceMonitor::applySettings/initialize` 下发 `NetworkMonitor::setStableCountThreshold`；`NetworkMonitor::verifyNetworkStates` 连接状态差分改用 `DecideStableConn`（`src/hardware/NetworkStable.h` 纯函数，7 项单测）连续 N 轮一致才发 NetworkConnected/Disconnected 事件（N=1 等价旧行为；SSID 两轮确认保留不变）；USB/蓝牙有广播主通道兜底不拦截（防永久吞事件）；实机验证 settings.update 热更新生效 |
| **条件持续满足 N 秒 / 状态边沿（false→true） / 持续满足期间周期重执行** | **完整（第 4 轮续）** | 边沿语义由 needsMet 门控实现（仅在 false→true 进入匹配）；「持续满足 N 秒」= triggerDelayMs（延迟期内条件失效则取消）；**新增 rearmIntervalMs（持续满足期间每 N ms 重执行）**：`Types.h` ExecutionPolicy.rearmIntervalMs + `ModelJson.cpp` rearm_interval_ms + `RuleEngine::scheduleRearm`（markActive 后定时器，到期 beginRearm 受控回退 Active→Waiting 再重新求值，走完整冷却/次数上限/时间窗；applyUnmatched/disable 取消）；`RuleStateMachine::beginRearm`；UI 执行策略新增「周期重执行」输入框（zh/en 键，L10n 1267 对称）；1 状态机单测 + 1 实机探针 `probe-rearm.py`（rearm 2000ms 触发 5 次） |
| 条件未知/离线策略 | 部分 | 设备不存在判 false（`ConditionEval.h:29` 空组语义）；无用户可配的「未知=满足/不满足」策略 |
| 动作模型（超时/取消/重试/幂等/快照） | 部分 | 确认框 60s + 取消事件 + Wait 分片取消有；无通用超时/重试/补偿 |
| **冲突 / 资源互斥 / 回声抑制 / 恢复仲裁** | 未实现 | 无资源锁、无优先级队列、无所有权模型；进程域由 ProcessCoordinator 特化解决 |
| 执行前状态快照 / 恢复（State Snapshot 层） | 未实现 | 无 |
| 结构化执行历史（事件→动作轨迹） | **部分（第 2 轮交付 daemon 底座）** | `ExecutionHistory.{h,cpp}` JSONL 落盘（logs\execution-history-*.jsonl，环形 500 条 + 大小轮转 + 过期清理）；`StateManager::setResult` 伴随写入 action.result、`recordTrigger` 写入 rule.triggered；IPC `history.get` 已就绪；UI 页签/导出待做 |

### 1.14 IPC / 配置（任务书 3.4）—— `完整`

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 协议 v1（4B 小端长度 + UTF-8 JSON、4MiB 上限、心跳） | 完整 | `IpcProtocol.h`；`docs/IPC_PROTOCOL.md` |
| 管道安全（DACL 仅 SYSTEM/Admins/Owner） | 完整 | `IpcServer.cpp:129-144` |
| UI 侧防冻结（5s 请求超时 + 快照缓存 + 后台取数） | 完整 | `IpcLauncherService.cs:37-51`（含实测卡死修复记录）；`UiRefresh.Post` |
| Daemon 退出广播 + UI 单实例 + HL_IPC_PIPE 隔离 | 完整 | `IpcProtocol.h` PipeName/MutexName；`system.quit` |
| 配置版本迁移（v1/v2→v3）+ 未知字段容忍 | 完整 | `ModelJson.cpp`（缺省默认值）；ImportTests 6 项 |
| 配置备份轮转 3 份 + 预览 + 校验 | 完整 | ConfigTests（backup_rotation/preview_and_validate） |
| 编码容错（BOM/UTF-16）+ 损坏保留 .corrupt | 完整 | `Utils::ReadTextFileUtf8`；`ConfigManager PreserveUnparsableConfig` |
| C#/C++ 模型一致性 | 完整 | 手工逐字段对应（`IpcLauncherService.cs` ↔ `ModelJson.cpp`）；往返测试覆盖 settings/rules/action_steps/source/scene |

### 1.15 UI / 体验（任务书 4、10）—— `完整`（当前范围）

| 能力 | 状态 | 证据 |
| --- | --- | --- |
| 7 页面导航（概览/设备/规则/应用/日志/设置/关于） | 完整 | `MainWindow.xaml:56-66` |
| 规则编辑器（条件树/程序/服务/动作链/执行策略五页签 + 撤销重做 + 批量操作） | 完整 | `RuleEditorPage.xaml:169-199`；Ctrl+Z/Y `:105-112` |
| 试运行（草稿+全部）/ 诊断 / 规则导入导出 | 完整 | `DryRunView.cs`、`RuleDiagnoseView.cs`；导出含 action_steps |
| 设备页（分类/搜索/别名/分组/忽略/隐藏/从设备建规则） | 完整 | `DevicePage.xaml.cs` |
| 双语（zh-CN/en-US 1596 键对称 + 构建期校验）+ 主题 + 托盘/Prompt 同步 | 完整 | `L10n.cs`；`check_l10n.py`（键集对称 + en 无 CJK + 源码覆盖三重校验） |
| 数据自包含（exe\config + exe\logs）+ 设置页一键卸载 | 完整 | `AppPaths.cs`/`UiSettings.h`/`Uninstaller.cs`（commit c32b935） |
| 试运行动作链摘要 UI 渲染 | **完整（第 2 轮闭环）** | C# `ParseDryRunRule` 解析 `action_steps`（旧 daemon 无字段 → 空列表不渲染）；`DryRunView` 增「动作链步骤」小节 |
| 编辑器「恢复与异常处理」分区 / 动作风险与权限标注 / 冲突提示 | **完整（第 4 轮续）** | ① 执行策略卡片内新增「恢复与异常处理」分组（hint 条说明重连宽限/次数上限/周期重执行语义）；② 程序控制页（管理员启动/强制结束/关闭程序）、服务控制页（UAC 权限）、动作链页（执行命令原样字符串）三处 `HlWarningBrush` 风险与权限提示条；③ 规则列表页冲突提示：同一 exe 被多条启用规则绑定时卡片显示「程序「X」还与规则「Y」绑定」（禁用规则不参与；`ComputeAppConflicts`+`RuleCardViewModel.ConflictText`+第 6 行警示条）；UIA 探针 `verify-conflict-hint-ui.py` 验证渲染（PASS×2）；L10n 1276 键对称 |
| 概览「正在执行的动作 / 失败原因」直达 | **完整（第 5 轮）** | 概览页新增「规则实时状态」卡片（`OverviewPage.xaml` PanelRuleActivity + `RuleActivityRowViewModel`）：只展示执行中/延迟/出错/上次动作失败的规则（状态来自 `runtime` 段与 `rule.state_changed` 缓存），副行显示失败原因，全绿时整块隐藏；`L10n` 1322 键对称 |

### 1.16 诊断 / 日志 —— `完整`（基础）

异步批量日志 + 大小轮转(-001..-999) + 保留天数热更新 + 内存 2000 条 + log.created 推送（`Logger.cpp:121-160`）；分级标签 DEV-IN/DEV-OUT/VOL-IN/…/LAUNCH-FAIL。**缺口**：无动作开始/结束专用事件、无结构化轨迹（同 1.13）。
**已补（第 2-3 轮）**：结构化执行历史（`ExecutionHistory.{h,cpp}`）——JSONL 落盘（异步批量/跨天换文件/大小轮转/保留天数清理）+ 内存环形 500 条 + `history.get` IPC + 日志页「执行历史」页签（成败着色/成败筛选/关键字搜索/右键按规则过滤/复制/JSONL 与文本双格式导出）；`rule.triggered` 与 `action.result`（含动作名）两类记录，实机探针验证 9 条记录端到端渲染。

## 2. 风险清单（当前仍开放）

| # | 风险 | 等级 | 处置 |
| --- | --- | --- | --- |
| R1 | RunCommand 依赖 PATH 解析 `cmd.exe`（劫持面）+ 无 CREATE_NO_WINDOW + 无超时/退出码 | 中 | **已修复（第 1 轮）**：显式 System32 路径 + CREATE_NO_WINDOW + Job Object 超时/取消终止进程树 + 退出码语义；146 项测试含 10 项命令执行器用例全绿 |
| R2 | RunCommand 原样字符串语义（与「运行」对话框一致）意味着命令本身可执行任意操作 | 设计固有 | 保留语义 + askUser 可选确认 + 文档明示；不做白名单（会破坏既有用法） |
| R3 | `priority`/`stateStableCount`/`waitForProcess` 三字段 UI 可配置但引擎不消费 | 中（误导用户） | **已全部关闭（第 4 轮）**：waitForProcess 启动后等待退出再继续；stateStableCount 网络轮询连续 N 轮一致才发事件；priority 同轮命中按升序执行 |
| R4 | StateManager 仅内存，daemon 重启后 lastResult/maxTriggers 丢失 | 低 | **已修复（第 4 轮）**：`config\runtime-state.json` 持久化（tmp+rename 原子写）；持久化 lastResult/lastExecuted/executeCount/status/paused + triggerCount（原 RuleEntry::triggerCount 迁入 StateManager）；daemon 启动 loadFromDisk；损坏/缺失按空状态容错；5 单测 + `probe-state-persist.py` 实机验证（重启后 Trigger count 1→2 连续） |
| R5 | 无条件/动作恢复层（快照、所有权、仲裁） | 设计缺口 | P0/P2 路线图项；音频等「可逆动作」落地前必须先建 |
| R6 | 试运行动作链摘要未在 UI 呈现 | 低 | **已修复（第 2 轮）**：解析 + 渲染 + 双语键，L10n 1243 键对称（第 3 轮执行历史页签后增至 1264） |
| R7 | docs/TEST_REPORT.md、BUILD.md 仍写「45 个测试」；PERF_REPORT 为旧架构模板 | 低 | **已修复（第 4 轮续）**：TEST_REPORT/BUILD 计数更新为 172，新增第 4 轮验收表；PERF_REPORT 重写为当前架构——daemon 空闲实测 WS 20.9MB / Private 4.9MB / 12 线程 / 282 句柄 / CPU 0.45s·8s，UI 进程待测 |
| R8 | 计划任务启动项枚举未实现（分类占位存在） | 低 | **已修复（第 4 轮续）**：UI `LocalCapabilities.ScanScheduledTasks`（动态 COM Schedule.Service，Category=5，递归子文件夹，RequiresManualDisable，权限不足静默跳过）；daemon `StartupManager::enumerateScheduledTasks`（ITaskService COM，taskschd.lib）同步补齐；UIA 探针 `verify-startup-tasks-ui.py` 验证导入对话框列出计划任务（PASS×2） |

## 3. 已消除的历史风险（留档）

- 设备防抖窗口反向事件被吞导致规则卡 Active → `EventDispatcher` 键含事件形态（已修，见 `EventDispatcher.cpp:33-39` 注释）。
- UI 同步 IPC 冻结（无超时阻塞读）→ 5s 超时 + 快照缓存（`IpcLauncherService.cs` 注释含实测数据）。
- WM_DEVICECHANGE 未转发导致规则永不触发 → `DaemonMain.cpp:350-356`（已修）。
- 协调器热重载清空需求声明导致断开误关 → `RuleEngine.cpp:81-92`（已修）。

## 4. 测试基线

- C++ 单元测试 **239 项**（234 基线 + 5 项 Windows 通知决策/聚合/JSON 往返；`build-vs\Release\PlugOrbitTests.exe` 本机 239/239 PASS）。
  本机 MSVC（VS2026）实测：`build-vs\Release\PlugOrbitTests.exe` → **239 passed / 0 failed**；
  MinGW 基线对照见 `docs/PERF_REPORT.md`。
- `check_l10n.py`：1596 键对称、en-US 无 CJK、源码字符串全覆盖。
- daemon 资源实测：`scripts/probe-daemon-idle.py`（空闲 CPU / WS / Private / 句柄 / 线程，
  `--config-dir` 可切换配置场景）+ `tests/BenchCollection.cpp`（采集层 micro-benchmark）。
  第 6 轮 A 的优化前后对照见 `docs/PERF_REPORT.md`（空配置 CPU **1.43% → 0.47% 单核，−67%**）。
- `Smoke-Build.ps1`：release 产物 + IPC 管道 9 项冒烟。
- 真机验收：`scripts/acceptance/Acceptance-WinUI.ps1`（硬件相关项需实机，标记见 TEST_REPORT）。
- 实机 IPC 探针：`scripts/probe-waitforprocess.py`（双程序顺序执行，PASS×2）、`scripts/probe-priority.py`（同轮双规则优先级次序，PASS×2）、`scripts/probe-state-persist.py`（重启后触发计数连续，PASS×2）、`scripts/probe-rearm.py`（持续满足周期重执行，PASS×2）。
- 实机 UIA 探针：`scripts/verify-conflict-hint-ui.py`（规则页冲突提示渲染，PASS×2）、`scripts/verify-startup-tasks-ui.py`（启动项导入列出计划任务，PASS×2）。
- 实机 IPC 探针（续）：`scripts/probe-capture-output.py`（RunCommand 输出捕获写入日志，PASS×2）。
