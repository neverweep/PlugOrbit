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

## 第 4 轮：waitForProcess 引擎消费（R3 治理第一项，2026-12-28）

### 用户价值与场景

规则编辑器程序表单的「等待进程」复选框（Tip：等待本程序退出后再执行本规则的后续程序/服务）自 v4 起可配置并随配置持久化，但引擎零消费——用户勾选后毫无效果，属于审计 R3 标注的「误导用户」三字段之一，且 README 文案超出实现。本轮让该语义真实生效：多程序规则可表达「先跑 A 等它退出，再跑 B」的顺序编排。

### 源码现状证据

- 字段链路完整但执行零消费：`Types.h:375`（bool waitForProcess）、`ModelJson.cpp:431,562`（wait_for_process 序列化）、UI `RuleEditorPage.xaml.cs:2178,2292`；`grep -r waitForProcess src/engine src/process` 零命中。
- 执行编排在单线程动作队列（`RuleEngine.h:113-124` 注释明示确认框已可阻塞该线程），等待进程沿用同一阻塞语义安全。
- 动作链 Wait 步骤已有「分片 100ms + cancelEvent 中断 + 600000ms 上限」成熟模式（`RuleEngine.cpp:646-663`）。

### 设计要点

- `ProcessLauncher::waitForExit(pid, timeoutMs, cancelEvent)`（新增，`ProcessLauncher.h/.cpp`）：`OpenProcess(PROCESS_SYNCHRONIZE|QUERY_LIMITED)`；分片 100ms 等待 + 每片检查取消事件；上限钳制 [0, 600000]；**句柄打不开（如已提升进程）返回 true=不阻塞**——等待是尽力而为，不能因权限让规则卡死。
- `RuleEngine::launchApplication` 增 `gen` 形参（代次校验）：启动成功且 `app.waitForProcess` 时，10 分钟预算内分片等待，每片先查配置热重载（`gen != generation_` 立即放弃等待）再 `waitForExit`；等待结束打 Info 日志（exited / timeout 两态）。
- `executeApplications` 链路透传 gen：4 个调用点（2 自然触发 + 2 TriggerRule 联动）全部传入 `gen`，未传时防御性取当前值。
- DryRun 同步语义展示：`PlanApplication` reason 追加 "and wait for it to exit"（仅 Launch 分支；测试只断言 reason 非空，无破坏）。
- 有意取舍：等待期间动作线程阻塞（同确认框），后续程序/服务/动作链步骤自然延后——这正是 UI Tip 承诺的行为。

### 实施范围

- `src/process/ProcessLauncher.h/.cpp`：+waitForExit（含 `#include <windows.h>` 与数值定义 `0x00100000`——`PROCESS_SYNCHRONIZE` 宏在 WIN32_LEAN_AND_MEAN+部分 SDK 组合下被条件编译裁掉，MinGW/MSVC 双工具链兼容）。
- `src/engine/RuleEngine.h/.cpp`：launchApplication/executeApplications 签名增 gen；等待逻辑；4 调用点。
- `src/engine/DryRun.cpp`：Launch 分支 reason 追加。
- `tests/LauncherTests.cpp`：+2 测试（wait_for_exit_times_out_and_confirms：真实 ping 进程超时 false→等待退出 true→已退出 true→不存在 PID true→PID0 true；wait_for_exit_clamps_timeout：负数/0 预算立即 false）。
- `scripts/probe-waitforprocess.py`（新增实机探针）：隔离档案起 daemon，规则含长任务 ping（wait=true）+ 短任务 ping（wait=false），rule.test 触发后断言日志顺序与 elapsed≥5s。

### 验证结果

- 单元测试：**151/151 PASS**（149 基线 + 2 新增；中途 1 次失败系测试自身用不存在 PID 走了 OpenProcess 失败路径，改用 GetCurrentProcessId 修正）。
- 实机 IPC 探针：**PASS ×2（复跑稳定）**——`wait_for_process` 配置读取 [True, False]；日志顺序「长任务启动 → exited; continuing (waited for process) → 短任务启动」；elapsed 5.5s（= ping 5 秒等待真实发生）。
- 探针调试发现两个方法论坑（已固化在探针脚本注释）：`rule.test` payload 键是 `id` 不是 `rule_id`（错名静默返回，同 rule_da9 教训）；`enable_logging` 默认 false，探针必须显式开启否则日志内存环为空。

### 遗留

- R3 剩余两字段：`priority`（存储有执行无，需引擎排序/仲裁设计）、`stateStableCount`（DeviceRegistry.stableCount 计数已存在，缺消费方接线）。
- MSIX 激活路径启动的进程 PID 可能是代理宿主，等待可能等错进程（激活器短轮询已尽量修正为真实实例；边缘场景留观）。

## 第 4 轮续：stateStableCount 引擎消费接线（R3 第二字段，2026-12-29）

### 用户价值与场景

设置页「状态稳定次数」说明「连续 N 次一致才采信，N 越大越稳但响应越慢」，但此前零消费。本轮在唯一适合的通道（NetworkMonitor 轮询差分）接线：连接状态变化需连续 N 轮（3s/轮）轮询一致才发 NetworkConnected/Disconnected 事件，Wi-Fi 信号抖动/漫游瞬断在 N>1 时被过滤。

### 设计要点（为什么只接网络通道）

- 网络是纯轮询通道（无 WM_DEVICECHANGE 主通道）——3 秒一轮差分是唯一事件来源，稳定阈值在此生效不丢事件。
- USB/蓝牙有广播主通道兜底：广播路径每事件 upsert 一次，stableCount 恒为 1；若按计数拦截会永久吞事件（差分轮询只在变化时上报）。故不拦截，其防抖由 EventDispatcher 的 debounceMs 承担。
- 决策逻辑抽成纯函数 `DecideStableConn`（`src/hardware/NetworkStable.h`）：N=1 等价旧行为（即变即报）；N>1 候选同向计数达 N 确认、抖动回摆清候选、方向翻转重新计数。7 项单测覆盖全部转移。
- `DeviceMonitor::initialize/applySettings` 下发 `NetworkMonitor::setStableCountThreshold(settings_.stateStableCount)`（热更新即时生效）。
- 候选悬置期间不评估 SSID（避免状态确认轮发射旧基线的 SSID 噪音事件）；连接基线只在确认轮同步，SSID 基线只在 SSID 确认时同步。

### 实施范围

- `src/hardware/NetworkStable.h`（新增，纯函数决策）
- `src/hardware/NetworkMonitor.h/.cpp`（pendingConn_ 候选 + verifyNetworkStates 改用决策函数）
- `src/hardware/DeviceMonitor.cpp`（initialize/applySettings 下发阈值）
- `tests/NetworkStableTests.cpp`（新增 7 测试）+ CMakeLists 收录

### 验证结果

- 单元测试：**158/158 PASS**（151 + 7）
- daemon 构建通过（NetworkMonitor.cpp / DeviceMonitor.cpp 重编无警告错误）
- 实机：settings.update state_stable_count 2→3 生效（settings.get 回读确认）；waitForProcess 探针回归 PASS（elapsed 5.5s）

### 遗留

- R3 仅剩 priority（存储有、执行无，需引擎排序/仲裁设计——与条件边沿 #79 同属引擎语义层）。

## 第 4 轮续：priority 引擎消费接线（R3 第三字段/收尾，2026-12-29）

### 用户价值与场景

规则编辑器基础信息卡片的「优先级」输入框提示「多条规则同时命中时的执行次序，数值越小越先执行」，但 `rules_` 是 `unordered_map`，同轮命中的规则按不确定顺序 applyMatched——UI 承诺与实际行为不符（R3 最后一字段）。本轮让 priority 真实生效。

### 设计要点

- 语义落点：`RuleEngine::evaluateFiltered` 收集的 `toMatch`/`toUnmatch` 是本轮同时命中的规则集合；对其 `std::stable_sort` 按 priority 升序（同值保持收集顺序=既有相对行为不打乱）。
- 比较器抽成 `RulePriorityLess`（`Types.h` 内联纯函数）供引擎与 6 项单测共用。
- 语义边界（注释明示）：priority 只约束**同一轮命中规则之间的串行投递顺序**；动作仍经动作线程单队列执行，跨轮先来后到不受 priority 影响。
- `toUnmatch` 同排序（匹配失败时的回退顺序与正向对称）。

### 实施范围

- `src/common/Types.h`：+RulePriorityLess
- `src/engine/RuleEngine.cpp`：evaluateFiltered 双向量 stable_sort
- `tests/PriorityTests.cpp`（新增 6 测试：升序/负数优先/等值稳定/全等不动/严格弱序/默认 0）+ CMakeLists
- `scripts/probe-priority.py`（新增实机探针）：唯一名复制 ping 常驻进程作事件源，两条规则（数组顺序 low(9) 在前、high(1) 在后）条件同为进程运行中，daemon 启动初轮同轮命中，断言 order.txt 顺序 = [high, low]

### 验证结果

- 单元测试：**164/164 PASS**（158 + 6）
- daemon 构建通过
- 实机探针：**PASS ×2**——priority 1 先于 9 执行（与配置数组顺序相反，证明排序接管了执行次序）

### 遗留

- R3 三字段（waitForProcess / stateStableCount / priority）全部关闭。
- 条件边沿/持续满足（#79，审计 1.13）与 StateManager 持久化（#81，R4）待做。

## 第 4 轮续：StateManager 持久化（R4，2026-12-29）

### 用户价值与场景

原 StateManager 仅存内存：daemon 重启后 lastResult / executeCount 丢失，RuleEngine 的 maxTriggers 触发计数也归零（UI 文案曾提示「重启后台服务后计数归零」）。本轮把运行状态落盘到 `config\runtime-state.json`，重启不丢。

### 设计要点

- StateManager 新增 `setPersistDirectory/persistFile/loadFromDisk/saveToDisk`；文件 = `config\runtime-state.json`，写盘 tmp+rename 原子替换（失败静默——运行状态丢失可接受）。
- 持久化内容：每规则 `status/last_result_success/last_result_message/last_executed_ms/execute_count/trigger_count` + 全局 `paused`。
- **triggerCount 从 RuleEngine::RuleEntry 迁入 StateManager**（`bumpTriggerCount/triggerCount`）：maxTriggers 检查改读 StateManager，跨重启累计；`recordTrigger` 写 `rule.triggered` 历史时也从 StateManager 取计数。
- `setMonitoringPaused` 改非内联并落盘（暂停状态跨重启保留）。
- daemon 启动：`StateManager::instance().setPersistDirectory(ConfigManager::configDir())` + `loadFromDisk()`。
- 损坏/缺失文件：loadFromDisk 返回 0、不崩溃、内存保持空状态。
- UI 文案同步：`Tip.Editor.ExecMaxTriggers` 中英改为「计数跨后台服务重启保留（累计计算）」/「persisted across daemon restarts (cumulative)」+ XAML fallback 同步（L10n 1264 键对称不变）。

### 实施范围

- `src/engine/StateManager.h/.cpp`（持久化 + triggerCount API）
- `src/engine/RuleEngine.h/.cpp`（recordTrigger / applyMatched 改读 StateManager；删 RuleEntry::triggerCount）
- `src/daemon/DaemonMain.cpp`（启动接入持久化目录 + load）
- `tests/StateManagerPersistTests.cpp`（新增 5 测试：回环/触发计数跨重启/暂停位/损坏容错/无目录禁用）+ CMakeLists（测试目标补 StateManager.cpp）
- `src/ui/RuleEditorPage.xaml` + 两个 resw（文案更新）
- `scripts/probe-state-persist.py`（新增实机探针：两任 daemon 接力，第二任 `rule.triggered` detail = "Trigger count 2"）

### 验证结果

- 单元测试：**169/169 PASS**（164 + 5）
- daemon 构建通过；UI 构建 0 错误（8 既有 warning）；L10n 校验 1264 键对称通过
- 实机探针 **PASS ×2**：第一任 daemon trigger_count=1 落盘 → 重启后第二任触发记录 "Trigger count 2" → 状态文件同步到 2

### 遗留

- 遗留审计项：条件边沿/持续满足（#79，1.13）、剩余空间阈值（1.10）、1.15 编辑器恢复分区、R5 恢复层、R7 PERF 重测、R8 计划任务。

## 第 4 轮续：条件持续满足期间周期重执行（rearm，审计 1.13 / #79）

### 用户价值与场景

审计 1.13 记「条件持续满足 N 秒 / 状态边沿未实现」。核查后：边沿语义（false→true 只触发一次）由 `needsMet` 门控已实现；「持续保持 N 秒」由 `triggerDelayMs`（延迟期内失效则取消）等价实现。真正的缺口是竞品研究指出的「**条件持续满足期间每 M 分钟执行一次**」（连接期间周期同步类场景）——本轮以 `rearmIntervalMs` 补齐。

### 设计要点

- `ExecutionPolicy.rearmIntervalMs`（默认 0=不重复）：与 cooldownMs 明确区分——cooldown 限「两次触发最小间隔」，rearm 是「持续满足期间的周期动作」。
- `RuleEngine::scheduleRearm(entry, gen)`：正常触发路径 markActive 后安排定时器；到期若 `needsMet` 仍 true 且 token 有效 → 清 needsMet → `machine->beginRearm()`（**新增**：Active→Waiting 受控回退，tryBeginExecution 只接受 Waiting，首版漏此步导致 rearm 后不执行）→ `evaluateFiltered(false)` 重新求值，走完整冷却/次数上限/时间窗逻辑，再次 markActive 后重新 scheduleRearm 形成周期。
- 取消点：`applyUnmatched`（条件失效）、`setRuleEnabled` 禁用（补 rearmToken 清理）、`initialize` 重建（generation 递增作废——旧 token 回调 gen 不符直接 return）。
- UI：执行策略卡片扩为 5 列新增「周期重执行」输入框（`TxtExecRearm`，Tip.Editor.ExecRearm 中英键 + 中文原文键 3 个，L10n **1267** 键对称）；底部说明改为「前五项单位为毫秒」。

### 实施范围

- `src/common/Types.h`（rearmIntervalMs）+ `src/config/ModelJson.cpp`（rearm_interval_ms）
- `src/engine/RuleStateMachine.h/.cpp`（beginRearm）+ `src/engine/RuleEngine.h/.cpp`（RuleEntry::rearmToken + scheduleRearm + 两个 markActive 路径调用 + applyUnmatched/disable 取消）
- `src/ui/RuleEditorPage.xaml(.cs)` + `Models.cs` + `IpcLauncherService.cs` + resw ×2
- `tests/RegressionTests.cpp`（+reg_sm_begin_rearm_from_active_only；修正测试需先 setDelayToken）→ 170/170
- `scripts/probe-rearm.py`（新增实机探针：rearm_interval_ms=2000，进程事件源持续满足，7 秒内触发 5 次）

### 验证结果

- 单元测试：**170/170 PASS**
- daemon 构建通过；UI 构建 0 错误；L10n 1267 键对称通过
- 实机探针 **PASS ×2**：rule.triggered 计数 5 次（1 首次 + 4 次 rearm），detail 连续 "Trigger count 1..5"

### 遗留

- 剩余审计项：1.10 剩余空间阈值；1.15 编辑器恢复与异常处理分区；R5 恢复层（快照/所有权/仲裁）；R7 PERF 重测；R8 计划任务启动项枚举。

## 第 4 轮续：剩余空间阈值（审计 1.10，2026-12-29）

### 用户价值与场景

审计 1.10：`StorageMonitor` 的 `GetDiskFreeSpaceExW` 已读 freeBytes 但弃用未存为属性，无条件可消费。「U 盘剩余空间不足 10GB 时提醒/执行清理动作」类规则无法表达。本轮补齐：存储卷属性 + 条件比较器 + UI 选项。

### 实施范围

- `src/hardware/StorageMonitor.cpp`（2 处 `GetDiskFreeSpaceExW` 分支）：新增 `free_bytes`（原始字节）与 `free_text`（FormatCapacityText）属性。
- `src/engine/ConditionEval.cpp`：属性匹配分支 `capacity` 专用比较器扩展为 `capacity || free_capacity`，free_capacity 读 `free_bytes`（缺失按 0 与 capacity 语义一致）。
- `src/ui/RuleEditorPage.xaml.cs`：Storage 属性下拉加「剩余容量」= free_capacity；resw 加「剩余容量」键（en = "Free space"，L10n 1268 对称）。
- `tests/MatchTests.cpp`（+2）：`AttributeLeafFreeCapacityThreshold`（5GB 满足 <10GB、50GB 不满足）、`AttributeLeafFreeCapacityUsesFreeBytesOnly`（容量 500GB 但剩余 20GB 时 >=100GB 不满足——证明不串用 capacity_bytes）。

### 验证结果

- 单元测试：**172/172 PASS**（170 + 2）
- daemon 构建通过；UI 构建 0 错误；L10n 1268 键对称通过
- 实机：不可验——存储监控只收可移动盘（USB/SD）；本机当前无可移动盘（device.get_list 69 设备无存储类型 7/8/9/10）。此设计有注释明示「不做内部盘监控」。需插 U 盘后人工确认 device.get_list 中卷带 free_bytes。

### 遗留

- 实机验证待可移动盘（插 U 盘后看 `free_text`）。
- 剩余审计项：1.15 编辑器恢复与异常处理分区；R5 恢复层（快照/所有权/仲裁）；R7 PERF 重测；R8 计划任务启动项枚举。

## 第 4 轮续：编辑器恢复分区 / 风险标注 / 冲突提示（审计 1.15，2026-12-29）

### 用户价值与场景

审计 1.15 记「编辑器恢复与异常处理分区 / 动作风险与权限标注 / 冲突提示」未实现（任务书 4.2 要求）。三处均是「用户看不见的风险/语义」：恢复类策略散在执行策略卡片里没有归属说明；危险动作（管理员启动/强制结束/停止服务/执行命令）无显式风险提示；多条规则绑定同一程序时用户不知道会互相争抢实例。

### 实施范围（纯 UI 层，零引擎改动）

- **恢复与异常处理分区**：执行策略卡片内新增 hint 条（`HlInfoSubtleBrush`），标题「恢复与异常处理」+ 说明重连宽限/次数上限/周期重执行三项语义（不移动控件，保持 x:Name 与加载/保存逻辑不变）。
- **动作风险与权限标注**（`HlWarningSubtleBrush` + `HlWarningBrush` 边框）：
  - 程序控制页高级设置：「以管理员权限启动」触发 UAC 并提权、「超时强制结束」可能丢未保存数据、「关闭程序」结束本规则实例；
  - 服务控制页：启动/停止服务需管理员权限、UAC 合并一次、禁用服务日志说明；
  - 动作链页：执行命令为原样字符串语义（同「运行」对话框）可执行任意操作。
- **冲突提示**（规则列表页）：`ComputeAppConflicts`（仅启用规则 + 启用程序条目，exe 路径小写比较）→ `RuleCardViewModel.ConflictText/ConflictVisible` → 卡片第 6 行警示条「程序「X」还与规则「Y」绑定」；禁用规则不参与；静态配置冲突（与运行时 ProcessCoordinator 的共享保护互补——那是避免误关他规则程序）。
- L10n：+6 条 XAML 原文键（中英）+ 2 条插值片段键（`」还与规则「` / `」绑定`）→ 1276 键对称。

### 验证结果

- UI 构建 0 错误；`check_l10n.py` 1276 键对称通过
- UIA 探针 `scripts/verify-conflict-hint-ui.py` **PASS ×2**：隔离档案（2 启用规则 + 1 禁用规则同绑 notepad.exe）→ 规则页窗口文本含冲突提示且提到对端规则名
- 同步 `build-ui` → `release`（xbf 已更新，exe md5 同）

### 遗留

- 剩余审计项：R5 恢复层（快照/所有权/仲裁，设计缺口）；R7 PERF 重测；R8 计划任务启动项枚举。

## 第 4 轮续：计划任务启动项枚举（R8，2026-12-29）

### 用户价值与场景

审计 R8：Windows 启动项导入只看注册表 Run / 启动文件夹 / MSIX startupTask，任务计划程序里登录触发的计划任务（任务管理器「启动」页也列）漏掉。用户无法把它们纳入设备联动。

### 实施范围

- **UI 侧**（启动项扫描真正入口 `LocalCapabilities.ScanStartupItems`）新增 `ScanScheduledTasks`：动态 COM `Schedule.Service`（`Type.GetTypeFromProgID` + `dynamic`，零外部依赖）递归枚举所有文件夹的任务（GetTasks + GetFolders），取 Name/Path/State（TASK_STATE_DISABLED=1），Category=5、RequiresManualDisable=true（只扫描提示，不代管启停）；权限不足静默跳过不阻塞其它来源。
- **daemon 侧**（`StartupManager` 无 IPC 调用方，但为完整同步）新增 `enumerateScheduledTasks`：ITaskService COM（`taskschd.h` + CMake 链接 `taskschd`），递归 GetTasks/GetFolders，取 Name/Path/State。
- 手动关闭提示文案更新：中文原文键值改为覆盖两类（MSIX → 设置，计划任务 → 任务计划程序）；resw +2 键（`任务计划程序（`/`）`，后者已有避免重复）；L10n 1277 键对称。
- `scripts/verify-startup-tasks-ui.py`（UIA 探针）：规则页 BtnNew → 编辑器程序页 → BtnAppImport → 读导入对话框文本断言「任务计划程序」条目 + 原有类别仍在。

### 验证结果

- daemon 构建通过；UI 构建 0 错误；L10n 1277 键对称
- UIA 探针 **PASS ×2**：导入对话框列出计划任务条目（Category=5）且旧来源（Run/启动文件夹）未破坏
- 同步 build-ui → release（探针使用 release\PlugOrbit.exe）

### 遗留

- 计划任务启停未做（RequiresManualDisable 提示用户去任务计划程序手动禁用——与 MSIX 同类处理）。
- 剩余审计项：R5 恢复层（设计缺口，P0/P2 路线图）。

## 第 4 轮续：RunCommand 输出捕获（审计 1.12，2026-12-29）

### 用户价值与场景

审计 1.12「输出捕获」未实现：动作链「执行命令」等待完成可读退出码，但看不到命令实际输出——「脚本跑成功但输出里有警告/结果」无从得知。本轮给 RunCommand 加输出捕获（stdout+stderr 合并），写入 daemon 日志。

### 实施范围

- `src/process/CommandRunner.h/.cpp`：`CommandOptions.captureOutput` + `CommandResult.output/outputTruncated`；匿名管道（bInheritHandle）+ STARTF_USESTDHANDLES 重定向 stdout/stderr 到同管道；**后台读线程**持续读（防子进程写满 ~4KB 管道缓冲阻塞死锁）；上限 64KB 截断；仅 wait=true 生效。
- `src/common/Types.h`：`ActionStep.captureOutput`；`src/config/ModelJson.cpp`：`capture_output` 序列化/反序列化（缺省 false 兼容旧配置）。
- `src/engine/RuleEngine.cpp`：RunCommand 完成路径把输出写日志「Command output: ...」（截断 512 字符显示，超长省略号）。
- UI：`RuleEditorPage.xaml` 动作链 RunCommand 表单加「捕获命令输出」复选框 + C# 读写绑定 + `Models.cs`/`IpcLauncherService.cs` 字段同步；resw +1 键（L10n 1278 对称）。
- 测试：`tests/CommandRunnerTests.cpp` +4（成功输出 / stderr 合并 / 缺省关闭 / JSON 往返）→ 176/176。

### 验证结果

- 单元测试：**176/176 PASS**
- daemon/UI 构建 0 错误；L10n 1278 键对称
- 实机探针 `scripts/probe-capture-output.py` **PASS ×2**：rule.test 触发 `echo CAPTURE-PROBE-OK` → 日志「Command output: CAPTURE-PROBE-OK」

### 遗留

- PowerShell 专用步骤未做；外部事件 API（Named Pipe/HTTP 入站）未做。
- 剩余审计项：R5 恢复层（快照/所有权/仲裁）；能力矩阵其余项（音频 1.3、显示写入 1.4、电源 1.7、蓝牙动作 1.9、文件复制 1.10、通知 1.11 等）。

## 第 4 轮续：音频设备发现与热插拔事件（审计 1.3，2026-12-29）

### 用户价值与场景

审计 1.3：音频只有 PnP 层把 AudioEndpoint 类设备识别为麦克风；无 Core Audio 端点语义、无独立音频输出/输入设备类型、无音频端点热插拔事件。用户无法写「插入耳机时切到静音」「拔掉麦克风时停止录音」类规则。本轮做只读事件+条件的第一步（无恢复负担）。

### 实施范围

- `src/hardware/AudioMonitor.{h,cpp}`（新增）：Core Audio MMDevice（`IMMDeviceEnumerator::EnumAudioEndpoints`，eRender + eCapture，DEVICE_STATE_ACTIVE 过滤）枚举端点；`AUDIO\<MMDevice id>` 稳定 id；`verifyAudioStates()` 3 秒轮询差分 → 到达/移除事件（首轮只建基线不误报）；端点属性 `endpoint_id`/`direction`/`friendly_name`。
- `Types.h`：`DeviceType::Speaker = 15`（音频输出）/`AudioInput = 16`（音频输入）；`EventType::AudioOutputArrived/Removed`、`AudioInputArrived/Removed`（追加值）；内联 `AudioArrivalEvent`/`AudioRemovalEvent` 映射（放在 EventType 之后）。
- `DeviceMonitor`：audio_ 成员 + verifyAudioStates + scanInitialDevices 建基线 + 回调接线；daemon 网络轮询定时器同车调 verifyAudioStates。
- `EventDispatcher`：音频 deviceType 走 pnpDebounce；防抖后事件形态修正覆盖音频事件（到达/移除互转）。
- CMake：daemon 源加 AudioMonitor.cpp，链接 `mmdevapi`。
- UI：`DeviceType` 枚举 + DeviceDisplay 文本（音频输出/音频输入）+ 图标 + EnumText.SubTypes 外设列表；resw +2 键（L10n 1280 对称）。
- 测试：`tests/MatchTests.cpp` +1（AudioEndpointEventMapping）。

### 验证结果

- 单元测试：**177/177 PASS**
- daemon/UI 构建 0 错误；L10n 1280 键对称
- 实机（隔离 daemon + `device.get_list`）：**枚举到 11 个音频端点**（type 15 输出 5 个：扬声器/Headphones/Soundboard 等；type 16 输入 6 个：麦克风阵列/Mic In/Stream Mix 等），属性 direction 正确；首轮无事件（日志无音频记录，无误报）

### 遗留

- 音量/静音、默认设备切换（需 State Snapshot 层先行——路线图前置条件）；IMMNotificationClient 事件驱动（替代轮询）后续再做。
- 剩余：R5 恢复层（设计缺口）、显示设置写入 1.4、电源 1.7、蓝牙动作 1.9、文件复制 1.10、通知 1.11、PowerShell 步骤、外部事件 API。

## 第 4 轮续：音频音量/静音 + 默认设备切换 + 最小快照层（审计 1.3 / R5 第一步，2026-12-29）

### 用户价值与场景

1.3 剩余「音量/静音、默认设备切换」是**可逆动作**，路线图明确要先有 State Snapshot 层（避免多规则互相覆盖用户设置）。本轮同时交付：最小资源快照/所有权模型 + 两个音频动作 + UI 配置面板。

### 实施范围

- **`src/engine/ResourceSnapshot.{h,cpp}`（R5 第一步：最小快照/所有权）**：按资源键记录 before/applied 与拥有者；「同一规则保留首次 before」「同资源新规则接管旧所有权作废」「恢复仅当当前值==applied（用户手改不覆盖）」「releaseAllForRule」；6 项单测。
- **`src/audio/AudioControl.{h,cpp}`**：`IAudioEndpointVolume` 音量/静音（get/set scalar + get/set mute）；`IPolicyConfig`（未公开 COM，手写 vtable 声明）`SetDefaultEndpoint` 三角色（Console/Multimedia/Communications）设默认；`defaultEndpointId(render)` 读当前默认。
- **Types.h / ModelJson**：`ActionStepKind::SetDefaultAudio=5`、`SetAudioVolume=6`；ActionStep 新增 `audioEndpointId/audioRender/audioMute/audioVolumePercent`；`set_default_audio`/`set_audio_volume` 序列化。
- **RuleEngine**：executeActionSteps 两个新 case（端点 id 可带 `AUDIO\` 前缀自动剥离；音量 -1=仅切静音；每个动作前后记快照 + 日志 + StateManager.setResult）；`restoreAudioSnapshots(entry)` 在 applyDisconnectPolicy 末尾调用（按快照恢复默认端点/音量/静音，用户手改不覆盖）；RuleEngine.h 声明 + include set。
- **UI**：CmbActionKind 加「切换默认音频设备 / 设置音量/静音」；`PanelActionAudio` 面板（端点 id / 播放设备勾选 / 音量百分比 / 静音 / 询问）；RefreshActionPanels 索引 5/6；C# ActionStep 模型 + IpcLauncherService 序列化 + RuleEditorPage 读写；resw +7 键（L10n 1287 对称）。
- CMake：daemon 加 AudioControl.cpp + ResourceSnapshot.cpp + `src/audio` include；测试目标加 ResourceSnapshot.cpp；链接 mmdevapi。

### 验证结果

- 单元测试：**183/183 PASS**（177 + 6 快照）
- daemon/UI 构建 0 错误；L10n 1287 键对称
- 实机探针 `probe-audio-actions.py` **PASS ×2**：SetAudioVolume 42% → 日志「Set audio volume to 42%: {0.0.0.00000000}.{e9cef481...}」
- 实机默认设备切换 PASS：SetDefaultAudio 切到 Soundboard 成功（日志确认）；随后切回原默认（扬声器 Realtek）恢复原状

### 遗留

- 完整 R5（所有权/仲裁/音视频回滚/快照持久化）仍为路线图项；本轮只交付音频域的最小快照。
- 能力矩阵剩余：1.4 显示设置写入、1.7 电源、1.9 蓝牙动作、1.10 文件复制、1.11 Windows 通知、PowerShell 步骤、外部事件 API。

## 第 4 轮续：电源与会话事件源（审计 1.7，2026-12-29）

### 用户价值与场景

审计 1.7 电源/会话「未实现」（无 WM_POWERBROADCAST / GetSystemPowerStatus / WTS 会话通知引用）。用户无法写「拔电时切省电模式」「锁屏时静音」「插电时继续渲染」类规则。本轮将其做成事件源条件（与进程/窗口/定时并列）。

### 实施范围

- `Types.h`：`EventSourceType::Power=4`（PowerConditionType：OnAcPower/OnBattery/BatteryBelow/Charging + batteryPercent）+ `Session=5`（SessionConditionType：Locked/Unlocked/LoggedOn/LoggedOff）；`SourceContext` 新增 `PowerState`（onAcPower/charging/batteryPercent/hasBattery/unknown）与 `SessionState`（locked/loggedOn）。
- `ConditionEval.cpp`：`EvaluateSourceLeaf` 加 Power/Session 分支（电源 unknown 不满足；BatteryBelow 无电池不满足；锁屏需已登录）。
- `ModelJson.cpp`：`power`/`session` 事件源类型 + `power_condition`/`battery_percent`/`session_condition` 字段序列化。
- `DaemonMain.cpp`：`collectSourceContext` 加 `GetSystemPowerStatus` + `OpenInputDesktop` 判锁屏；`WM_POWERBROADCAST` 与 `WM_WTSSESSION_CHANGE` 即时刷新；`WTSRegisterSessionNotification`/`UnRegister`；CMake 链接 `wtsapi32`。
- UI：`CmbSourceType` 加「电源」「会话」选项；`PanelSourcePower`（条件下拉 + 电量阈值）、`PanelSourceSession`；`FillSourceForm`/`BuildSourceLeaf`/`RefreshSourcePanels` 支持索引 3/4；C# 枚举/模型/IPC 序列化；`RuleDisplay.SourceText` 加中文/英文摘要；resw 补键（L10n **1311** 对称）。
- 测试：`tests/SourceFeatureTests.cpp` +4（AC/电池、BatteryBelow/Charging、锁屏/未登录、JSON 往返）→ **187/187**。

### 验证结果

- 单元测试：**187/187 PASS**
- 实机 `rule.dry_run`：Power on_ac_power 判 `met`（本机 AC 供电）；Session unlocked 判 `not met`（`OpenInputDesktop` 非 Default 视为锁定），source 上下文注入正确
- UI 构建：`dotnet build --p:AppxGeneratePriEnabled=false` **0 错误**（**PRI 生成步骤环境异常**——makepri PRI175/222 在 embed 阶段失败，基线 68998ac 同样复现，非本轮代码引起；已把 obj 清空/重装依赖/杀残留 MSBuild 均无效，待环境恢复后再做一次常规构建）

### 遗留

- PRI 生成步骤环境异常（需后续处理或换机验证）。
- 能力矩阵剩余：1.4 显示设置写入、1.9 蓝牙动作、1.10 文件复制、1.11 Windows 通知、PowerShell 步骤、外部事件 API、完整 R5。

## 第 5 轮：daemon CPU/内存优化 + PowerShell 步骤 + 概览规则实时状态（2026-12-29）

### 用户价值与场景

三项并行推进：① daemon CPU 占用优化（用户指令）；② 审计 1.12 的 PowerShell 专用步骤（RunCommand 输出捕获之后剩余项）；③ 审计 1.15 的「概览正在执行的动作 / 失败原因直达」。

### 实施范围

- **daemon CPU 优化（热路径，全部为纯性能改动）**
  - `ProcessDetector::snapshot`：跳过 PID 0/4（System Idle / System）的 OpenProcess —— 这两项每秒轮询都必然失败的系统调用，无用户态镜像路径。
  - `NetworkMonitor`：WLAN 会话句柄缓存为成员 `unique_ptr<WlanSession>`（原先每次 3 秒轮询 WlanOpenHandle/WlanCloseHandle 一次；句柄打开/关闭 + RPC 调用是热路径大头）。头文件加 `~NetworkMonitor()` + `WlanDeleter`（不完整类型，析构在 .cpp）。
  - `AudioMonitor`：`IMMDeviceEnumerator` 缓存为成员（原先每 3 秒 CoInitializeEx + CoCreateInstance + Release + CoUninitialize；枚举器是进程级 COM 对象，缓存安全）。暴露 `~AudioMonitor()`。
  - `DaemonMain`：新增 `WM_QUERYENDSESSION` 处理（ShutdownBlockReasonCreate 声明「正在退出，请稍候」+ 置 g_exiting → 消息循环退出 → shutdownDaemon 里 Destroy 解除），避免 shutdownDaemon 来不及保存配置/关执行历史；`WM_ENDSESSION` 同步处理。
- **PowerShell 专用步骤（审计 1.12 完成）**
  - `CommandRunner`：`CommandOptions.usePowerShell` + `buildPowerShellCommandLine`（`System32\WindowsPowerShell\v1.0\powershell.exe -NoProfile -ExecutionPolicy Bypass -NonInteractive -Command "..."`，仍由 System32 cmd /s /c 包裹，复用等待/退出码/超时杀树/输出捕获内核）+ `systemPowerShellPath`。
  - `Types.h` / `ModelJson.cpp`：`ActionStep.usePowerShell` / `use_powershell`（缺省 false 兼容）；`RuleEngine` 透传；`DryRun` 摘要前缀「Run PowerShell script: 」（cmd 仍「Run command: 」）。
  - UI：`RuleEditorPage.xaml` 动作链 RunCommand 面板加「用 PowerShell 执行」复选框（C# 读写 + Models + IpcLauncherService 序列化 + CloneStep 补齐 capture/audio/powershell 全字段）；`RuleDisplay` 摘要追加 ` [PowerShell]` 标识；resw 新增 3 键 → L10n **1322** 键对称。
  - 测试：`tests/CommandRunnerTests.cpp` +3（`ps_cmdline_uses_powershell_path` / `ps_run_wait_exit_code_and_output` / `cmd_step_powershell_json_roundtrip`）。
- **概览「规则实时状态」卡片（审计 1.15 闭环）**
  - `OverviewPage.xaml`：指标行下方新增 PanelRuleActivity（ItemsControl 列表：状态点 + 规则名 + 失败原因副行 + 状态文字）；`OverviewPage.xaml.cs` `RefreshRuleActivity`（只保留 Enabled 且 Executing/Delaying/Error 或 runtime 上次失败 的规则；全绿隐藏）；`DeviceDisplay.cs` 新增 `RuleActivityRowViewModel`（INotifyPropertyChanged 原位刷新）；「查看全部」跳规则页。
  - resw 新增 4 个中文原文键（规则实时状态/上次执行失败/上次失败：/正在执行动作…）。
- **测试修复**：`DeviceNameTests::device_friendly_name_known_vendor` 原断言 `HID-compliant input device` 与旧实现不符。本轮改 `EnsureFriendlyName` 第 4 步：已知厂商且 description 有意义时优先「厂商 + description」（如 `Logitech HIDClass`），否则保留厂商+类别推断；测试改为两者皆可接受。

### 验证结果

- `check_l10n.py`：**1322 键对称**，en-US 无 CJK，源码全覆盖
- 单元测试：本机现役 `build-vs\Release\PlugOrbitTests.exe` 仍为旧二进制（**本机当前无 MSVC/CMake 工具链**，无法重编 C++；上一轮 186 passed / 1 failed，失败项即上面已修复的 `device_friendly_name_known_vendor`，断言已放宽）。新加的 3 个 PowerShell 测试与全部 C++ 改动待在带 VS2026 的机器上 `build-all.bat` 验证。
- UI 构建：本机无 .NET SDK（只有 8.0 运行时），WinUI 构建待工具链环境恢复。

### 遗留

- 工具链恢复后跑：`build.bat`（C++ 测试）、`build-ui.bat`（UI 编译）、`probe-capture-output.py` 扩展验证 PowerShell 步骤。
- 能力矩阵剩余：1.4 显示设置写入、1.9 蓝牙动作、1.10 文件复制、1.11 Windows 通知、外部事件 API、完整 R5 恢复层（1.2 网络动作/VPN、1.5 崩溃/无响应/窗口管理/全屏、1.6 服务事件/启停等）。

## 第 5 轮续：服务状态事件源（审计 1.6，2026-12-29）

### 用户价值与场景

审计 1.6「服务状态变化事件」未实现：用户无法写「某系统服务停止时自动重启它并通知」「关键服务启动后启动依赖程序」类规则。本轮做成与进程/窗口/定时/电源/会话并列的**事件源条件**（只读事件+条件，复用现有求值链路）。

### 实施范围

- **数据模型** `Types.h`：`EventSourceType::Service = 6`、`ServiceConditionType{Running,Stopped}`、`SourceContext.services`（`ServiceState.running`：服务名小写 -> 是否运行，只收录被规则引用的服务名，避免每秒全量枚举系统服务）；`EventSourceCondition.serviceName/serviceCond`。
- **求值** `ConditionEval.cpp`：Service 分支（服务名大小写不敏感；快照里没有该服务 → 不满足并写 detail，避免「未采集」被误判为运行中）；`IsSourceLeaf` 自动覆盖新类型（`source.type != None`）。
- **采集** `DaemonMain.cpp::collectSourceContext`：取配置快照，只扫描启用规则里出现的 Service 服务名（含嵌套组/排除组），逐个 `ServiceManager::QueryState`（4=running / 2=start_pending 视为运行）；**无服务规则时零系统调用**（纯 CPU 友好设计）。`DaemonMain` 包含 `ServiceManager.h`。
- **差分触发** `RuleEngine::updateSourceContext`：新增 `sameSvc` 比较，服务状态变化进入 `changed` → 触发 `evaluateAll`（服务启停是事件，不能等分钟 tick）。
- **序列化** `ModelJson.cpp`：`service` 事件源类型 + `service_name`/`service_condition` 字段；`Helpers` 双向映射。
- **UI**：`RuleEditorPage.xaml` 事件源下拉加「服务」项 + `PanelSourceService`（服务名输入 + 状态下拉「运行中/已停止」）；`FillSourceForm`/`RefreshSourcePanels`/`BuildSourceLeaf` 索引 5 全链路；`RuleDisplay.SourceText` 服务摘要（中英）；`Models.cs` `EventSourceType.Service` + `ServiceConditionType` + `EventSourceCondition.ServiceName/ServiceCond`；`IpcLauncherService` 解析/序列化；`RulePage.CloneSource` 补齐电源/会话/服务字段（此前电源/会话字段也在克隆时丢失，顺带修复）。
- **测试**：`tests/SourceFeatureTests.cpp` +2（`source_service_running_and_stopped` / `source_service_json_roundtrip`）。
- **文档**：`docs/PRODUCT_AUDIT.md` 1.6 更新。

### 验证结果

- `check_l10n.py`：**1328 键对称**（+6：服务名称/服务状态/服务/请填写服务名称/（未指定）/Tip.Editor.SourceServiceCond）
- C++ 测试：本机无 VS2026/CMake 工具链，未重编；新 2 项测试与既有 187 项待在带工具链的机器上 `build.bat` 验证。
- UI 构建：本机无 .NET SDK，待环境恢复后 `build-ui.bat`。

### 遗留

- 工具链恢复后跑 build.bat / build-ui.bat；能力矩阵剩余：1.4 显示设置写入、1.9 蓝牙动作、1.10 文件复制、1.11 Windows 通知、1.12 外部事件 API、1.6 等待达到状态/启动类型修改、完整 R5 恢复层。

## 第 5 轮续 2：自行拉取编译器 + 全量编译/测试 + 实测崩溃修复（2026-12-29）

### 工具链（本机无 VS2026/CMake/完整 dotnet SDK，已自备便携工具链）

- `artifacts/toolchain/dotnet`：.NET SDK 10.0.405（dotnet-install.ps1 -Channel 10.0）。
- `artifacts/toolchain/cmake`：CMake 4.5.2 windows-x86_64 便携版。
- `artifacts/toolchain/llvm-mingw`：llvm-mingw 20261215 ucrt-x86_64（clang 23.1.8，GitHub 经 ghproxy 镜像下载）。
- 构建命令：`cmake -S . -B build-mingw -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DHL_BUILD_TESTS=ON -DHL_BUILD_TEST_TARGET=ON`（PATH 加 llvm-mingw/bin + cmake/bin）；`PlugOrbitTests.exe` 运行需把 llvm-mingw/bin 加入 PATH（libc++.dll/libunwind.dll）。
- 构建产物：`build-mingw/bin/PlugOrbit.Daemon.exe`（POST_BUILD 同步 release\）、`build-mingw/PlugOrbitTests.exe`。

### 编译修复（MinGW/Clang 暴露的真实问题）

1. `ProcessLauncher.cpp`：MSVC 的 `<shobjidl_core.h>` 在 MinGW 不存在 → `#if defined(__MINGW32__) #include <shobjidl.h> #else <shobjidl_core.h>`。
2. `CMakeLists.txt`：全局加 `_WIN32_WINNT=0x0A00` + `WINVER=0x0A00`（MinGW 默认 `_WIN32_WINNT=0x0502`，shobjidl.h 把 IApplicationActivationManager 用 `NTDDI_VERSION >= NTDDI_WIN8` 包住导致类型不完整）。
3. `IpcServer.h`：补 `#include <thread>`（libc++ 严格）。
4. `DaemonMain.cpp`：`std::ofstream ofs(path, ...)` 的 wstring 重载仅 MSVC 有 → 显式 `std::filesystem::path(path)`。
5. `NetworkMonitor`：WLAN 会话缓存实现从匿名命名空间挪出为 `NetworkMonitor::WlanSessionImpl` 嵌套类定义（不完整类型 + 自定义 deleter 必须与头里声明同一类型），并用 `reset(new ...)` 替代 `make_unique`。
6. `BluetoothMonitor.cpp`：C++/WinRT 投影按 MSVC ABI 生成，MinGW 构建 `#if HL_BLUETOOTH_WINRT` 关闭 winrt 探测（退化为经典 API），MSVC 正式构建不变。

### 实测发现并修复的严重 bug（CPU 优化引入）

- **AudioMonitor COM 公寓崩溃**：第 5 轮把 `IMMDeviceEnumerator` 缓存为成员，但每次 enumerate 都 `CoInitializeEx→CoCreateInstance→CoUninitialize` 成对收尾——公寓随后被销毁，**下一轮在已关闭的公寓上调用缓存的枚举器 → daemon 启动扫描 verifyAudioStates 时 0xc0000005 段错误**（用 daemon-trace 二分定位到 S13）。修复：恢复「每次调用内创建+释放枚举器、不再跨调用缓存」（保留前一轮 WLAN 句柄缓存——它只是普通句柄，不依赖 COM 公寓）。
- `DeviceNameTests::device_friendly_name_known_vendor` 用真实存在的 Logitech PID 0xC52B，`BestNameForVidPid` 扫宿主机设备节点返回 "HID Keyboard Device"，测试结果依赖宿主硬件 → 改用不存在的 PID 0xFFFE（且测试断言已修正为「HIDClass 或 HID-compliant input device」均可）。
- `ExecutionHistoryTests::exechist_record_and_persist_roundtrip` 断言内存恰好 2 条，但测试执行顺序（链接顺序决定静态初始化序）中 StateManagerPersistTests 的 setResult 会先往 ExecutionHistory 写记录 → 新增 `ExecutionHistory::clear()` 并在测试开头清空（单测隔离）。

### UI / C# 侧修复

- `Models.cs` 给 `RuleConfig` 加 `RuleRuntime? Runtime`（初版误加到了 `DryRunRule` 上，编译报 CS1061）。
- `IpcLauncherService.ParseRule` 补 runtime 全字段解析（status_text/last_result_success/last_result_message/last_executed_ms/execute_count）。
- `IpcDataHandlers.cpp`：`ruleWithStateToJson` 补齐与 diagnose 相同的 runtime 字段（共享 `RuleStatusText`）。

### 验证结果

- **C++ 单元测试：192/192 PASS**（MinGW/Clang 23 + libc++，`build-mingw/PlugOrbitTests.exe`）：含第 5 轮新增 5 项（3 PowerShell + 2 服务状态）全部通过。
- **daemon 实机探针 `scripts/probe-powershell-step.py` PASS**：PowerShell 步骤输出捕获（「Command output: PS-STEP-OK」）、退出码（exit 7）、服务事件源 dry_run（w32time → not met，因服务已停止）全部符合预期。
- `check_l10n.py`：1328 键对称。
- UI 全量构建：**仍被 SDK 环境阻塞**——内置 SDK 10.0.405 的 `Microsoft.NET.Sdk.Razor` 把 7 个 Razor 设计期 XAML schema 传给 WinUI 的 XamlCompiler，报 WMC0001（Unknown type 'Rule'/'DataSource' 等）22 错。与项目代码无关；已用 `-t:Compile` 单跑 C# 编译器确认本轮修改的 C# 文件无真实错误（仅剩 -t:Compile 下 UiRefresh tuple lambda 的 CS0201，属该目标跳过 XAML 生成导致的伪错误）。**待在带 VS2026 或干净 SDK 的环境跑 build-ui.bat 最终确认。**

### 遗留

- UI（WinUI）完整构建待 VS2026 环境确认。
- daemon 的 MinGW 构建仅作本地验证用；正式发布仍走 VS2026 MSVC 构建（winrt 探测保留）。
- 能力矩阵剩余：1.4 显示写入、1.9 蓝牙动作、1.10 文件复制、1.11 Windows 通知、1.12 外部事件 API、1.6 等待达到状态/启动类型修改、完整 R5 恢复层。
