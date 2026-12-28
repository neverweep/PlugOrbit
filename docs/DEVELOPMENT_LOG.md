# 开发日志（DEVELOPMENT_LOG）

> 记录每轮任务的：场景与价值 → 源码现状证据 → 设计 → 实施范围 → 验证结果 → 遗留。
> 只记录已完成的纵向切片；计划中的功能不写入。

## 第 0 轮：源码审计与文档基线（2026-12-28）

- **任务**：按任务书要求建立真实能力清单，不写代码。
- **产出**：`docs/PRODUCT_AUDIT.md`（16 个能力域逐项标注状态+调用链证据）、`docs/PRODUCT_ROADMAP.md`（P0-P3 及调整理由）。
- **关键结论**：136 项单测基线全绿（本机实跑）；`priority`/`stateStableCount`/`waitForProcess` 三字段 UI 可配置但执行链零消费；DryRun 动作链摘要 daemon 已产出、C# 未解析；音频/电源/显示写入/网络动作/恢复层均未实现。

## 第 1 轮：命令执行器纵向切片（2026-12-28）

### 用户价值与场景

「执行命令」是规则动作链里最灵活的一步（备份脚本、调用第三方 CLI、清理临时文件）。原实现即发即忘：无法知道脚本是否成功、命令卡死会永久占用动作线程、PATH 上的 `cmd.exe` 存在劫持面。本轮让命令成为**可验证、可超时、可取消**的动作。

### 源码现状证据

- `src/engine/RuleEngine.cpp:759-811`：`cmd.exe /c` 拼接 + `CreateProcessW`（无 CREATE_NO_WINDOW，仅 SW_HIDE）→ 立即 `CloseHandle`，不等待、无退出码、无超时。
- `src/common/Types.h:473-485`：ActionStep 仅有 commandLine/workingDirectory/askUser。
- `src/ui/RuleEditorPage.xaml:1456-1468`：编辑器表单仅命令行/工作目录/询问三项。

### 设计要点

- 新增 `src/process/CommandRunner.h/.cpp`（纯进程逻辑，不依赖引擎，可单测）：
  - 路径固定 `%SystemRoot%\System32\cmd.exe`（GetSystemDirectory，不经 PATH）。
  - 命令行按 Windows 参数规则包裹：`cmd.exe /d /s /c "<command>"`（`/d` 跳过 AutoRun，防用户注册表钩子干扰自动化）。
  - `CREATE_NO_WINDOW`；工作目录存在性校验（不存在报错不启动）。
  - `wait=true`：`WaitForSingleObject` 分片 100ms，同时监视退出取消事件与超时；正常结束读退出码（0=成功）。
  - 超时/取消：Job Object（`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`）终止**整个进程树**，避免 cmd 派生的子进程残留。
  - `wait=false`：保持旧语义（即发即忘，兼容既有规则）。
- ActionStep 新字段：`waitCompletion=true`、`timeoutMs=30000`（0=无限等待但可被退出取消；上限 600000）。
- 执行结果写入 `StateManager.setResult`（成功 `Command exited 0` / 失败 `Command exited N` / 超时 `Command timed out after N ms (killed)`），规则进 Error 与日志双通道。

### 兼容性

- 旧 JSON 无新字段 → 缺省 `wait=false`（行为与旧版完全一致）；未知字段忽略（既有解析器行为）。
- C#/C++/IPC/导出导入全链路同步新字段；试运行摘要展示「等待完成/超时」标注。

### 实施范围

| 文件 | 变更 |
| --- | --- |
| src/process/CommandRunner.h/.cpp | 新建 |
| src/common/Types.h | ActionStep +2 字段 |
| src/config/ModelJson.cpp | JSON 往返（缺省值 + 钳制） |
| src/engine/RuleEngine.cpp | RunCommand 分支改造 |
| src/engine/DryRun.cpp | 摘要标注 |
| tests/SourceFeatureTests.cpp | （原计划放置往返测试，实际集中于 CommandRunnerTests.cpp） |
| tests/CommandRunnerTests.cpp | 新建（10 用例，真命令实测） |
| CMakeLists.txt | PlugOrbitTests 源列表 +2（CommandRunner.cpp/CommandRunnerTests.cpp）；HL_PROCESS +1 |
| src/ui/Models/Models.cs、IpcLauncherService.cs、RulePage.xaml.cs(CloneStep)、RuleEditorPage(.xaml/.xaml.cs)、RuleDisplay.cs | C# 全链路 + 表单 + 摘要 |
| resw 双语 | 新增 5 键（zh-CN 3 + en-US 3，其中 2 键双向对称） |

### 验证结果

- **构建与单测**（2026-12-28 `build.bat` 实跑）：**146 passed / 0 failed**（基线 136 + 新增 10，全部 PASS）。新增用例覆盖：System32 绝对路径与 `/d /s /c` 构造、超时判定纯函数边界、真实进程退出码 0/42、即发即忘 3 秒内返回、超时杀树（tasklist 探测 ping 消失）、预置取消事件立即中止、无效工作目录报错不启动、工作目录生效（marker 文件验证）、新字段 JSON 往返 + 旧配置缺省兼容（wait=false / timeout=30000）、超时钳制 0..600000。
- **实施中发现并修复的问题**：
  1. 初版 CommandRunner 无条件把进程放进 Job 后在即发即忘分支 `CloseHandle(job)` → `KILL_ON_JOB_CLOSE` 会立即杀死整棵树，与旧语义相悖。已改为：Job 创建、`CREATE_SUSPENDED`、`AssignProcessToJobObject` 全部仅作用于等待路径；即发即忘不创建 Job、不挂起、直接关句柄。
  2. 兼容性测试初版手写旧 JSON 用了 `{"logic":0,"children":[]}`，与解析器约定（字符串枚举 `logic` + 数组名 `conditions`）不符导致 `ruleFromJson` 失败；修正测试数据后通过（产品代码无问题）。
- **L10n**：`scripts/acceptance/check_l10n.py` 实跑通过 —— zh-CN/en-US 对称 1242 键、en-US 无 CJK、源码字符串全覆盖（新增 5 键：等待完成勾选框、超时字段标签、超时校验错误 + 双语）。
- **UI 构建**：`build-ui.bat` 成功，release\ 产物同步完成；安装目录 `D:\Program Files\PlugOrbit` 同步因 PlugOrbit 正在运行（Daemon.exe 被占用）跳过，需退出应用后手动执行 `python scripts\sync-runtime.py --from "E:\Github\PlugOrbit\release" --to "D:\Program Files\PlugOrbit"`。
- **冒烟**：`Smoke-Build.ps1 -Root E:\Github\PlugOrbit` **9/9 通过**（5 项产物存在、UI 进程启动并保持运行、daemon 在线、IPC 管道 `\\.\pipe\PlugOrbit.Ipc` 可连接）。
- **待实机验证**：真机规则触发场景下等待/超时/杀树的实际表现（本机仅验证了 CommandRunner 单元级与 daemon 进程级冒烟；规则引擎端到端触发含设备事件依赖，需实机）。

### 遗留

- 命令输出捕获 / PowerShell 专用步骤 → P3。
- `priority` 等三字段治理 → 见 ROADMAP P0。

## 第 2 轮：DryRun 摘要 UI 闭环 + 结构化执行历史（2026-12-28）

两个切片一起交付（竞品研究 `RESEARCH_COMPETITOR.md` 后按优先级排定）。

### 切片 A：DryRun 动作链摘要 UI 解析（R6 闭环）

- **用户价值**：试运行时能看到动作链每一步将要做什么（含等待/超时标注），「先看见计划再确认」的调试闭环补全。
- **源码现状**：daemon `rulePlanToJson` 已输出 `j["action_steps"]`（ModelJson.cpp:854-861，来自 DryRun.cpp:197-200），C# `ParseDryRunRule` 只解析 services 不解析 action_steps，`DryRunView.cs` 亦不渲染。
- **实施**（3 文件 + resw）：
  - `Models.cs`：DryRunRule 增 `ActionStepSummary`（List\<string\>，旧 daemon 无字段 → 空列表）。
  - `IpcLauncherService.cs`：ParseDryRunRule 解析 `action_steps` 数组。
  - `DryRunView.cs`：服务动作摘要后渲染「动作链步骤」小节（同缩进样式）。
  - resw 双语 +1 键（1243 键对称）。
- **兼容**：旧 daemon 不带该字段 → 空列表不渲染小节，行为不变。

### 切片 B：结构化执行历史落盘（借鉴 USBSentry history.csv + WinSW 日志滚动）

- **用户价值**：规则触发与每个动作的成功/失败（含命令退出码、服务控制详情）持久化为机器可读 JSONL，可回看可导出；「可解释、可恢复」的记录底座。
- **设计**：
  - 新建 `src/engine/ExecutionHistory.{h,cpp}`：`ExecutionRecord{time, ruleId, ruleName, eventKind, action, success, detail}`；异步批量落盘（64 条一批，与 Logger 相同的线程模式与锁外 IO 纪律）；JSONL 追加写 `logs\execution-history-YYYYMMDD.jsonl`；内存环形 500 条；跨天换文件；按大小轮转（-001.jsonl 递增，默认 2MB）；过期清理（复用保留天数，纯函数 `IsHistoryFileExpired` 可单测）。
  - **汇聚点策略**：`StateManager::setResult` 伴随写入一条 `action.result` 记录——setResult 是引擎全部动作结果（启动程序/动作链/服务动作/断开策略）的唯一汇聚点，一处插桩覆盖全部路径，不逐调用点侵入。规则名在 record 内部按 Id 经 ConfigManager::snapshot 反查（避免 StateManager→ConfigManager 依赖环）。
  - `RuleEngine::recordTrigger` 记录 `rule.triggered` 事件（带触发次数）。
  - 生命周期：DaemonMain initialize（日志同目录、同保留天数、独立 2MB 上限）→ setOnChanged 热更新 → shutdown。
  - IPC：新增 `history.get`（IpcProtocol.h）只读查询，payload.count 缺省 200，返回旧→新记录数组。
- **测试**（tests/ExecutionHistoryTests.cpp，3 用例）：JSONL 格式纯函数（字段齐全/无换行）、过期判定纯函数（边界：当日/0=永不过期/差 27 天/差 57 天/非历史文件/未来日期）、真实落盘往返（内存 recent 顺序、ruleName 反查回退 Id、异步落盘后文件 2 行 JSONL）。
- **实施中修复**：
  1. RuleEngine.cpp 漏 include ExecutionHistory.h（编译期发现）。
  2. 测试初版两个 record 未赋 `r.time` → 默认 TimePoint 为 epoch，落盘文件名变成 `execution-history-19700101.jsonl`，与断言的当日文件名不符。JSONL 内容本身完全正确（2 行、字段齐全、反查生效）。修复测试数据后通过——教训：**ExecutionRecord.time 是必填语义字段，缺省会静默落到 epoch**（已在头文件注释标注）。

### 验证结果

- **build.bat 实跑：149 passed / 0 failed**（146 + 3 执行历史用例）。
- **check_l10n：1243 键对称通过**（+1 动作链步骤）。
- **build-ui.bat 成功**，release\ 同步完成；安装目录同步仍因应用运行中跳过（退出后手动 sync-runtime.py）。
- **Smoke-Build 9/9**（产物齐全、UI 启动、daemon 在线、IPC 可连）。
- **待实机验证**：执行历史在真实规则触发下的落盘内容（需退出旧 daemon 换新版后观察 logs\execution-history-*.jsonl）；DryRun 摘要在 UI 中的渲染（需 UI 重启）。

### 遗留

- 执行历史的 UI 页签与导出（日志页加「执行历史」）→ 下一轮（IPC 已就绪，纯 UI 工作）。
- 执行历史的导出按钮（JSONL → 用户选路径另存）随 UI 页签一起做。

## 第 3 轮：执行历史 UI 页签 + 实机验证修复（2026-12-28）

### 用户价值与场景

第 2 轮执行历史只有 daemon 底座（JSONL 落盘 + IPC），用户看不到。本轮补全 UI：日志页新增「执行历史」页签，规则触发与动作成败可视化（成败着色、按结果筛选、关键字搜索、右键过滤/复制、JSONL 导出），与事件日志互补——事件日志回答「发生了什么」，执行历史回答「规则做了什么、做成了没有」。

### 源码现状证据（实机验证发现的两个产品缺口）

- `RuleEngine.cpp:1005-1032`：`evaluateRule(id, manual=true)` 手动测试路径走了 `beginExecute` + 动作线程，但**没调 `recordTrigger`**——UI「测试此规则」真实执行了动作，触发计数与执行历史却无记录。
- `StateManager::setResult(ruleId, success, message)` 三参签名：14 个调用点旁的 HL_LOG 都带动作名（Launch app/Action chain/Service action），但 ExecutionRecord 的 `action` 字段没拿到——实机探针查回的记录 `action` 全为空串。

### 设计要点

- **双视图共用骨架**：`LogPage.xaml` 用 WinAppSDK 1.8 的 `SelectorBar`（TabLogs/TabHistory 两个 `SelectorBarItem`），工具卡与列表卡共用，切页签换筛选控件（等级筛选 ↔ 成败筛选）与列表（LogList ↔ HistoryList）；「清空日志」仅事件日志页签可见（执行历史由保留天数自动清理）。切页签时清空右键快捷过滤（设备过滤对历史无意义）。
- **`HistoryRowViewModel`**（DeviceDisplay.cs）：主行规则名（空时回退 Id→「未知规则」）、副行 `event_kind · action · detail`（空段跳过、action==eventKind 去重）、成败固定色（成功 #66BB6A/失败 #EF5350，同 LogRowViewModel 的固定色策略不用 Converter）。
- **IPC**：`ILauncherService` 增 `GetExecutionHistory(int)`；`IpcLauncherService` 发 `history.get`（count=500 拉满环形缓冲），解析 7 字段后反转（daemon 旧→新 → UI 新→旧）；`DemoLauncherService` 返回空列表（演示模式无 daemon 历史）。
- **导出**：SaveFileDialog 双格式——`.jsonl`（与 daemon 落盘同构，每行 7 字段 JSON，手写 EscJson 转义）与 `.txt`（人读文本，同日志导出风格）。
- **修复 1（手动测试漏记）**：`evaluateRule` manual 分支 `beginExecute` 成功后补调 `recordTrigger(target)`，与自然触发同口径。
- **修复 2（action 字段）**：`setResult` 增第四参 `action`（默认 `L""` 向后兼容），14 个调用点补齐动作名（Launch app ×2 / Action chain ×11 / Service action ×2）。
- **resw 双语 +21 键**（1243 → 1264）：`Log.Hist.*` 11 键 + `Log.Tab` 需求 2 键（XAML 中文原文键「事件日志/执行历史」）+ Tip 1 键 + 中文原文 fallback 键 7 个；「全部/成功/失败」复用既有键。

### 实施范围

| 文件 | 变更 |
| --- | --- |
| src/ui/LogPage.xaml | SelectorBar 双页签 + HistoryList 模板 + CmbHistFilter |
| src/ui/LogPage.xaml.cs | 双视图分支（RefreshLogs/RefreshHistory/双导出/双右键/EscJson） |
| src/ui/Helpers/DeviceDisplay.cs | HistoryRowViewModel 新建 |
| src/ui/Models/Models.cs | ExecutionHistoryEntry 新建 |
| src/ui/Services/ILauncherService.cs | GetExecutionHistory 接口 |
| src/ui/Services/IpcLauncherService.cs | history.get 请求与解析 |
| src/ui/Services/DemoLauncherService.cs | 空实现 |
| src/engine/StateManager.h/.cpp | setResult +action 参数 |
| src/engine/RuleEngine.cpp | manual 分支补 recordTrigger + 14 调用点补动作名 |
| resw ×2 | +21 键（1264 对称） |

### 验证结果（实机数据）

- **单元测试：149 passed / 0 failed**（VS 2026 工具链实跑 build-vs\Release\PlugOrbitTests.exe）。
- **check_l10n：1264 键对称通过**。
- **build-all.bat 全链路**：C++ + UI + L10n + 产物校验 + Smoke-Build **9/9**。
- **IPC 实机探针**（命名管道 ctypes 直连 daemon）：
  - `rule.test` 触发 rule_da9501c7 → `history.get` 返回 **9 条记录**：1 条 `rule.triggered`（Trigger count 1）+ 6 条 `Launch app/Started notepad (success)` + 2 条 `Action chain/Stop Spooler failed (success=false)`——**修复 1/2 实测生效**（修复前 0 条 triggered 且 action 全空）。
  - JSONL 落盘 17 行（8 旧 + 9 新），逐行 7 字段完整，`rule_name` 反查 17/17 成功。
- **UIA 实机探针**（verify-startup-policy-ui.py 框架扩展）：
  - 导航日志页 → TabLogs/TabHistory（SelectorBarItem）在 UIA 树中名称正确。
  - 选择「执行历史」→ HistoryList 渲染 **9 行**，主行规则名、副行 `action.result · Action chain · Stop Spooler failed: ...`、结果列「失败/成功」。
  - 成败筛选选「失败」→ 9 行收敛为 **2 行**全为失败记录。
- **双语资源静态断言**：17 个新键 zh/en 值逐一核对（英文界面重启后生效为既有行为）。

### 遗留

- 执行历史行右键「按此规则过滤」已实现；导出按钮 JSONL/文本双格式已实现，尚未在实机点击验证（SaveFileDialog 交互）。
- 执行历史暂无 daemon 主动推送（log.created 同类机制），页签数据在进入时拉取；长时间驻留页签不自动刷新（与事件日志推送刷新不同，属有意取舍——历史只增不改，进入刷新足够）。
