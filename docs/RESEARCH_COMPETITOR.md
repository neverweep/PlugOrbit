# 竞品与架构研究报告（EventGhost / Toolfish / WinExeCommander / Echo / WinSW / USBSentry）

> 2026-12-28。基于各项目实际源码与 README 研究（非介绍转述）；结合 `docs/PRODUCT_AUDIT.md` 现状核对。
> 本报告只做分析与建议，未修改任何代码。所有「借鉴」均为设计思路层面的借鉴，不直接复制代码。

## 0. 许可证结论（复用限制）

| 项目 | 许可证 | 复用结论 |
|---|---|---|
| EventGhost | GPL-2.0+（源码头文件确证） | **只可借鉴设计，禁止复制代码**（会传染 GPL） |
| Toolfish | BSD-style attribution（LICENSE.md） | 可复用但代码为旧式 C++ Win32 风格，建议只借鉴设计 |
| WinExeCommander | MIT | AHK 脚本无法直接移植，只借鉴设计 |
| Echo | **未见 LICENSE 文件**（仓库根目录只有 README/.sln/Echo/） | 商业 Steam 发行 + GitHub 源码，复用前必须确认；只借鉴设计 |
| WinSW | MIT | 可复用；C# 实现与 PlugOrbit UI 层同栈 |
| USBSentry | Apache-2.0（含 NOTICE） | 可复用（保留版权与 NOTICE）；Python 代码不直接移植 |

## 1. 各项目最值得借鉴的设计

### 1.1 EventGhost（GPL-2.0+，Python，插件式事件自动化）

| # | 设计 | 源码位置 | 机制与细节 |
|---|---|---|---|
| E1 | **事件生命周期（enduring event）** | `eg/Classes/EventThread.py`（TriggerEnduringEvent 不调 SetShouldEnd）、`eg/Classes/EventGhostEvent.py`（isEnded / shouldEnd / upFuncList / DoUpFuncs） | 事件对象有「开始→结束」两态：持续型事件在源仍活动时 `isEnded=false`，动作可轮询；结束时执行注册的清理回调（AddUpFunc→DoUpFuncs）。支持「按住期间」「连接期间」语义 |
| E2 | **事件串命名空间 + 通配匹配** | `EventGhostEvent.py::Execute` | 事件 = `prefix.suffix`（prefix 标识来源插件，suffix 为具体事件）；宏按 `eventString == key` 或 `fnmatchcase(eventString, key)`（`*`/`?`）匹配。全系统事件有统一、可读、可过滤的名字 |
| E3 | **事件线程与动作线程分离** | `EventThread.py`（ThreadWorker 队列 + ActionThreadCall 投递） | 事件接收线程只做匹配与入队，宏/动作在独立 ActionThread 串行执行；事件风暴不会阻塞插件回调 |
| E4 | **Logger 事件流透明化** | `EventGhostEvent.py::Execute`（`eg.log.eventListeners` + `config.onlyLogAssigned`） | 每个事件（无论是否命中宏）都进 Logger 显示；可配置「只显示已分配事件」。这是 EventGhost 可调试性的核心：用户先在 Logger 看到真实事件串，再拖拽进宏 |
| E5 | **事件过滤器链** | `EventThread.py::AddFilter/RemoveFilter` | 按来源注册过滤函数，返回 true 即拦截事件不再下传；用于插件级事件整形 |

**与 PlugOrbit 差距**：PlugOrbit 条件是「设备属性快照求值」模型，没有事件对象生命周期（E1）；事件在 daemon 内部以硬件形态直接驱动规则，没有统一可读的事件命名与原始事件流（E2/E4）；「持续满足 N 秒才触发」尚无实现（ROADMAP P0 条件边沿项）。

### 1.2 Toolfish（BSD-style，C++，托盘触发/动作工具）

| # | 设计 | 源码位置/出处 | 机制与细节 |
|---|---|---|---|
| T1 | **触发器可堆叠 + 事件复制** | GitHub README「Triggers & Actions Reference」；V2.35 更新日志「Added Duplicate to Event Manager」 | 一个事件可叠多个触发器（Time/Time Range/Hotkey/Inactivity/Day Filter/Process）与多个动作；Event Manager 提供 Duplicate 一键复制再微调 |
| T2 | **钩子看门狗线程** | V2.39 更新日志（键盘/鼠标钩子独立线程 + watchdog 检测 Windows 静默移除并重装） | 低级钩子在重负载/反作弊驱动下会被 Windows 静默丢弃；watchdog 周期自检并重装。对一切依赖系统回调的常驻程序都是可靠性范式 |
| T3 | **Event Wizard 快速创建** | README Usage（Event Wizard for common tasks + Event Manager for full control） | 「向导先、管理器后」双入口：常见场景 3 步生成事件，进阶配置仍走完整编辑器 |
| T4 | **进程触发器（启动/停止/获得焦点）** | README Triggers 表（Process: starts, stops, or has focus） | 进程作为事件源的三态边沿；PlugOrbit 已有 running/notRunning 轮询差分，缺 focus 形态（低优先级，超出核心范围） |
| T5 | **Day Filter / Time Range 触发器** | README Triggers 表 | 限定星期与时间窗；PlugOrbit 已有 execution.time_window（等价，无需借鉴） |

**与 PlugOrbit 差距**：无规则/步骤复制操作；无快速创建向导；无钩子级自愈机制（PlugOrbit 事件来自 WMI/注册回调，暂无静默丢失证据，但 PnP 回调在驱动风暴下的健壮性未验证）。

### 1.3 WinExeCommander（MIT，AHK v2，设备/进程/窗口事件）

| # | 设计 | 源码位置 | 机制与细节 |
|---|---|---|---|
| W1 | **设备事件 = WM_DEVICECHANGE + 延迟复核** | `Lib/WinExeCmd.ahk`（`OnMessage(0x219, ...)`，收到后延迟 `delayDeviceChange` 1250ms 再调 `DeviceStatusFinderUpdater`） | 消息只作「唤醒信号」，实际动作前重新枚举设备确认真实状态——事件驱动 + 状态复核的混合模型 |
| W2 | **设备身份 = PnP Instance ID** | 同上（`SetupDiGetClassDevs` + `PKEY_Device_InstanceId`） | 用 SetupDi 枚举 + Instance ID 判定插入/移除，FriendlyName 仅作显示与匹配。与 PlugOrbit「设备名不作唯一身份」原则完全一致 |
| W3 | **统一监控生命周期** | 同上（`SetMonitoringValues`：先全停（断 sink/unhook/注销/停 Timer）→ 深拷贝新事件集 → 重启所需监控 → 写 JSON） | 任何配置变更走「全停-重建」路径，避免部分更新的状态撕裂。PlugOrbit 协调器热重载已是等价设计（审计已确认） |
| W4 | **Profile 两种加载模式** | 同上（`profileLoadEvent`：1=全量替换事件集；0=只启用 Profile 中匹配的事件，其余保留但禁用） | 场景切换不丢用户配置的温和合并模式 |
| W5 | **配置回填校验** | 同上（`JSONtoMapObject` 解析时校验/修正所有字段：无效事件删除、缺失字段回填默认） | 与 PlugOrbit ModelJson 缺省值策略等价（已实现） |

**与 PlugOrbit 差距**：W1 的「事件后延迟复核」PlugOrbit 由防抖 + stableCount 承担（但 settings.stateStableCount 无消费方，见审计 R3）；W4 的场景合并模式 PlugOrbit 场景（v3 SceneConfig + 托盘切换）未提供等效语义选项。

### 1.4 Echo（许可证未确认，C# WPF，进程伴随启动/退出）

| # | 设计 | 源码位置 | 机制与细节 |
|---|---|---|---|
| C1 | **伴随进程组生命周期** | `Echo/Services/ProcessMonitorService.cs` | 监控主程序启动→拉起若干伴随程序→主程序退出时关闭伴随。与 PlugOrbit「设备事件→启动程序→断开→关闭」核心闭环同构，只是触发源不同 |
| C2 | **WMI 创建/删除双订阅 + PID 字典归因** | 同上（`__InstanceCreationEvent`/`__InstanceDeletionEvent WITHIN 2 WHERE TargetInstance ISA 'Win32_Process'`；`_runningProcessIds[executablePath]=pid`，退出时按 pid 匹配才触发 onProcessExited） | 退出归因必须 PID 相等才触发，防同名新进程误判 |
| C3 | **诚实的边界文档** | README Caveats | 明示子进程/UWP 重定向场景 kill 不干净、网站/文件夹经重定向启动无法自动关闭——Echo 因此不提供 Hidden 模式，保证用户总能手动清理 |
| C4 | **多 exe 名映射同一触发** | README Features（`PathOfExileSteam.exe` + `_64.exe` 都触发同一组伴随） | 等价于 PlugOrbit 条件组多设备 OR（已实现） |

**与 PlugOrbit 差距**：PlugOrbit 进程归属按规则粒度管理（ProcessCoordinator/ProcessManager，含防误关、PID 复用保护、多规则共享），成熟度高于 Echo；Echo 的价值是 C1 的「组生命周期」叙事与 C3 的边界文档范例。

### 1.5 WinSW（MIT，C#，Windows 服务包装器）

| # | 设计 | 源码位置/文档 | 机制与细节 |
|---|---|---|---|
| S1 | **分级失败恢复（onfailure + resetfailure）** | XML 配置规范；SCM FailureActions 注册 | 按失败次数递进配置动作（第 1 次 restart delay 10s → 第 2 次 20s → 第 3 次 reboot），超次重复最后一档；`resetfailure` 设定计数归零窗口（如 1 hour 无失败即重置）。**由 SCM 原生执行，包装器崩溃也能恢复** |
| S2 | **优雅停止阶梯** | XML `stoptimeout`/`stopargument` | Ctrl+C（GenerateConsoleCtrlEvent）→ 等待 15s（可配）→ TerminateProcess 兜底；支持自定义 stop 命令做优雅关闭 |
| S3 | **stopparentprocessfirst / 子进程枚举** | XML 配置；issue #696 中 `ProcessHelper.StopProcess` 逐 PID 停止 | 停止时枚举并逐个处理子进程；父先子后的顺序选项（父进程常是子进程的 supervisor） |
| S4 | **日志滚动模式族** | XML `log mode`：append/reset/roll/roll-by-size-time（大小+时间双阈值、压缩旧文件） | 生产级日志生命周期管理 |
| S5 | **download/failOnError 启动前置步骤** | XML 配置 | 服务启动前拉取资源，可配失败即中止——「启动前置检查」思路 |

**与 PlugOrbit 差距**：PlugOrbit 服务控制（ServiceManager：OpenSCManager/QueryServiceStatus/ControlService + WaitForState + UAC 提权兜底）已覆盖 S2 的等价路径（SCM 自己管理优雅停止）；缺 S1 的分级恢复思想——PlugOrbit 动作失败只记日志 + 规则进 Error，无重试/退避（受「无上限重试」约束，需设计为有限档位）。S4 与现有 log_retention_days/max_file_size_kb 部分重叠。

### 1.6 USBSentry（Apache-2.0，Python，USB 托盘监视器）

| # | 设计 | 源码位置/出处 | 机制与细节 |
|---|---|---|---|
| U1 | **设备信任列表（VID:PID）** | README「Unrecognized-device mode that trusts the gear you already own…Right-click any device to trust, untrust, or hide it」；V1.2.0 changelog「trust known models by VID:PID」 | 已知设备静默、陌生设备才告警；右键信任/取消/隐藏。轻量设备准入 UX |
| U2 | **持久事件历史 + 导出** | README（history.csv 写入与导出） | 设备插拔全量落 CSV，可导出——审计与排错的底层能力 |
| U3 | **设备列表实用信息列** | README（Port/Drive 列：串口设备的 COM 口、存储设备的盘符+容量） | 把「用户真正需要的那个信息」（COM3 / E: 盘）直接放进列表，省去打开设备管理器 |
| U4 | **单设备 watch 标记** | V1.2.0（Watch-a-board：标记的板子重连即时 toast） | per-device 关注开关，重连时提醒——最小粒度的用户意图表达 |
| U5 | **轮询差分检测** | README How it works（Get-PnpDevice 扫描对比上一轮） | PlugOrbit 是事件驱动 + WMI/原生回调，优于纯轮询；**不借鉴**（违反事件优先原则） |

**与 PlugOrbit 差距**：无设备信任/陌生告警概念；无设备事件持久历史（执行历史是 ROADMAP P0 缺口，且 USBSentry 证明 CSV 级简单实现已够用）；设备页无盘符/容量等实用列（StorageMonitor 已读 freeBytes 但未存，审计已记）。

## 2. 值得引入的功能（按优先级）

> P0 与 `PRODUCT_ROADMAP.md` 现有 P0 对齐；P1/P2 为新增候选。

1. **（P0，已有项）三字段治理之 waitForProcess**：Echo C2 的 PID 归因证明「等待进程就绪→由 PID 追踪生命周期」是伴随进程可靠关闭的前提；PlugOrbit 引擎消费 waitForProcess 后，断开关闭的准确性直接受益。
2. **（P0，已有项）DryRun 动作链摘要 UI 解析（R6）**：EventGhost E4「先看见事件/计划再分配」是可调试性的根；PlugOrbit daemon 已产出 action_steps 摘要，UI 补解析即可闭环。
3. **（P0，已有项）条件边沿/持续满足语义**：借鉴 EventGhost E1 enduring event——条件求值引入「开始满足/持续满足/不再满足」三态，支持「持续连接 N 秒才触发」「连接期间每 M 分钟执行一次」类规则；与现有 reconnect_grace（断开侧宽限）互补。
4. **（P0，新增）执行历史结构化落盘与导出**：借鉴 USBSentry U2。daemon 侧环形缓冲 + JSONL/CSV 追加写（时间、规则、事件形态、动作结果、退出码）；规模上限 + 保留天数复用现有设置模式。这是「可解释、可恢复」的记录底座。
5. **（P0，已有项）StateManager 持久化（R4）**：借鉴 WinSW S1 的精神——恢复需要上次状态；daemon 重启后规则状态（Waiting/Triggered/Error）与最近结果可恢复。
6. **（P1，新增）设备信任列表 / 未知设备提醒**：借鉴 USBSentry U1。设备页右键「信任/取消信任」，配合可选的「陌生设备插入时提醒」（UI 层提醒，不动 daemon 不发通知的约束）。
7. **（P1，新增）动作失败分级恢复**：借鉴 WinSW S1。动作失败后按有限档位重试（如 5s→30s→放弃并置 Error），显式上限，档位可配；不得无条件重试（约束 8）。
8. **（P1，新增）规则与动作步骤「复制」**：借鉴 Toolfish T1。规则列表与动作链编辑器各加 Duplicate；纯 UI 改动。
9. **（P2，新增）设备列表实用信息列**：借鉴 USBSentry U3。存储设备显示盘符+容量（freeBytes 已读未存，补一行）；串口设备显示 COM 口（如范围允许）。
10. **（P2，新增）快速创建向导**：借鉴 Toolfish T3。「插入设备→选程序→保存」三步向导覆盖 80% 新用户路径，进阶仍走完整编辑器。
11. **（P2，新增）原始事件流诊断视图**：借鉴 EventGhost E4。日志页增加「事件」过滤页签展示 daemon 收到的原始硬件事件（含防抖结果），支撑「为什么没触发」排错；IPC 需新增只读事件查询。
12. **（P3，新增）场景加载合并模式**：借鉴 WinExeCommander W4。场景切换提供「仅启用匹配项、其余保留禁用」的温和模式选项。

## 3. 不建议引入的设计及原因

| 设计 | 来源 | 原因 |
|---|---|---|
| Python 脚本/插件引擎 | EventGhost | 大型运行时依赖违反轻量原则；GPL 传染；PlugOrbit 动作集已结构化 |
| 全局热键 / 键盘钩子 / 键盘记录 / 输入行为监视 | Toolfish（Keyboard Spy、Inactivity、Hotkey） | 超出设备事件核心定位；隐私合规红线（任务书约束 15/16）；不复用 |
| TTS / 邮件 / 网页监控 / 原子钟 | Toolfish | 与设备自动化无关的功能蔓延 |
| WMI `WITHIN n` 轮询订阅进程/设备 | Echo、WinExeCommander | PlugOrbit 已用原生 API + 1s 差分，WMI 增加依赖且延迟更高；仅借鉴其 PID 归因逻辑 |
| Session 0 服务化 daemon | WinSW | 用户明确禁止；WinSW 的 SCM 注册细节不适用 |
| 「杀掉我启动的一切」全局回收模型 | Echo C1 简化版 | PlugOrbit 按规则粒度管理进程所有权（防误关、共享实例、PID 复用保护），比 Echo 更安全，不可降级 |
| 纯轮询差分设备检测 | USBSentry U5 | 违反事件优先原则；仅在其 UI/数据层借鉴 |
| SetWinEventHook 窗口事件全集 | WinExeCommander | 窗口监控超出当前范围；进程/设备已覆盖核心场景 |
| onfailure 的 reboot 档 | WinSW S1 | 自动重启系统违反「不默认关机」约束；只借 restart 档 |
| DLL 注入 | Toolfish V2.38 及以前 | 作者自己已移除（V2.39 改低级钩子）；危险技术不复用 |

## 4. 架构改进方案（建议，不重构）

全部在现有「WinUI 3 + C++ Daemon + Named Pipe + JSON」内渐进：

1. **事件层**（E1/E4）：`EventDispatcher` 事件形态键已存在——增加事件名规范化（`Device.<Category>.<Connected|Disconnected>` 等稳定字符串）进日志与 IPC；条件求值（ConditionEval）增加持续满足计时器（复用 RuleEngine 的 delayToken 模式，新增 sustainedToken）。
2. **记录层**（U2/S4）：新增 `src/engine/ExecutionHistory`（环形内存 + JSONL 追加 + 大小/天数轮转），StateManager.setResult 时同步写入；IPC 暴露查询；UI 日志页加「执行历史」页签。
3. **恢复层**（S1/R4）：StateManager 增加落盘（daemon 退出与定时刷盘）；动作失败分级重试做成 ActionStep 可选字段（`retryCount`/`retryDelayMs`，上限 2，档位固定）——保守起步。
4. **设备层**（U1/U3）：DeviceRegistry 增加信任集合（实例 ID 集合，配置持久化）；设备页右键菜单 + 未知设备徽标；存储设备补盘符/容量属性（StorageMonitor 已读 freeBytes）。
5. **UX 层**（T1/T3）：规则与步骤 Duplicate（纯 UI）；三步向导页（新 XAML Page，走现有草稿模型）。

每项仍按「一轮一个纵向切片」推进，先补测试再动代码。

## 5. 汇总表

| 改进项 | 当前状态 | 借鉴项目 | 优先级 | 建议 |
|---|---|---|---|---|
| waitForProcess 引擎消费 | UI 有、执行无（R3） | Echo | P0 | 引擎等待进程就绪后按 PID 追踪，断开关闭更准 |
| DryRun 动作链摘要 UI 解析 | daemon 已产出、UI 未解析（R6） | EventGhost | P0 | C# ParseDryRunRule 补 action_steps，试运行可见执行计划 |
| 条件边沿/持续满足 | 仅即时快照求值 | EventGhost | P0 | 引入条件三态生命周期（开始/持续/不再满足），支持持续 N 秒触发 |
| 执行历史结构化落盘 | 无（仅内存最近一次结果） | USBSentry | P0 | daemon JSONL 环形历史 + 导出 + 日志页查询 |
| StateManager 持久化 | 仅内存（R4） | WinSW | P0 | daemon 退出/定时刷盘，重启恢复规则状态 |
| 设备信任列表/陌生提醒 | 无 | USBSentry | P1 | 设备页右键信任，陌生设备插入 UI 提醒 |
| 动作失败分级重试 | 失败即记日志进 Error | WinSW | P1 | 有限档位（≤2 次退避）可配，禁止无上限 |
| 规则/步骤复制 | 无 | Toolfish | P1 | 列表与编辑器各加 Duplicate，纯 UI |
| 设备列表盘符/容量/COM 口 | freeBytes 已读未存 | USBSentry | P2 | 存储属性落库 + 设备页列 |
| 快速创建向导 | 无 | Toolfish | P2 | 三步向导覆盖新用户主路径 |
| 原始事件流诊断视图 | 日志仅动作/错误 | EventGhost | P2 | 事件名规范化 + IPC 查询 + 日志页事件页签 |
| 场景加载合并模式 | 场景整组切换 | WinExeCommander | P3 | 「仅启用匹配项」温和模式选项 |
