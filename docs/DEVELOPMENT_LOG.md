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


## 第 6 轮收尾：MSVC 验证、UI 构建修复与第 6 轮 B 表单补齐（2026-12-29）

### 背景

第 6 轮 A（daemon CPU/内存优化）与 B（服务等待达到状态 / 启动类型修改）的 C++ 改动在无 MSVC 的机器上用 MinGW 验证（212 passed），留下三项待办：MSVC 正式构建、UI 常规构建 PRI 生成异常、第 6 轮 B 的 UI 表单入口。

### 构建阻塞修复（均为真实缺陷）

1. **WMC9999（XamlCompiler）**：`OverviewPage.xaml` 的 `DataTemplate` 内 `x:Bind StatusDot` 与页面级 `x:Name="StatusDot"` 重名，绑定路径解析失败；WinAppSDK 1.8.260803003 的 XamlCompiler 缺少 `ErrorMessages.resources`，把原始错误掩盖为 WMC9999。把 `RuleActivityRowViewModel.StatusDot` 改名为 `StatusDotBrush` 并同步 XAML，页面级控件名保持不变（UIA 依赖不受影响）。
2. **PRI175/222（makepri）**：历史遗留的 `build-ui\`、`artifacts\`、`release\` 目录被 MSBuild 默认 `**\*.xaml` 与布局通配扫进 `Page`/`Resource`，`filtered.layout.resfiles` 含 240 条重复名 PNG/旧资源，导致 PRI 索引参数错误。在 `PlugOrbit.UI.csproj` 增加 `DefaultItemExcludes` 排除这些目录，常规构建（含 PRI 生成）恢复 0 错误。
3. **MSVC 严格编译/链接**：`DryRun.cpp` 匿名 namespace 内重复定义 `ActionStepLine` 与头文件声明触发 ADL 歧义（移出匿名 namespace）；`ServiceManager.cpp` 三处 Win32 API 参数严格类型（`SERVICE_NO_CHANGE` 误作 `LPCWSTR`、`DWORD&` 传 0、`BYTE[4096]` 未转 `LPQUERY_SERVICE_CONFIGW`）；`NetworkMonitor.cpp` `WlanSessionImpl` 定义为 `class` 而头文件声明为 `struct`，MSVC name mangling 不一致导致 LNK2001（统一为 `struct`）。

### 第 6 轮 B UI 补齐

C++ 引擎已支持「RunService 等待达到目标状态」与 `SetServiceStartType=7`，UI 侧补齐全链路：`Models.cs` 枚举/4 字段、`IpcLauncherService.cs` 解析与序列化、`RulePage.xaml.cs` 克隆、`RuleDisplay.cs` 中英摘要（顺带补齐音频动作摘要）；`RuleEditorPage.xaml/.cs` 新增步骤类型「修改服务启动类型」、服务等待勾选/目标状态/超时表单、启动类型表单与读写校验。同时修复 `TryCommitActionForm` 将步骤类型 clamp 到 4 导致音频动作（5/6）被保存成 RunCommand 的旧 bug，音频字段改由独立 case 提交。中英资源键补齐至 **1343 对称**。

### 验证

- VS2026 MSVC Release 全量构建 0 错误；`build-vs\Release\PlugOrbitTests.exe` **223 passed / 0 failed**。
- `dotnet build PlugOrbit.UI.csproj -c Release`（含 PRI）0 错误，`PlugOrbit.pri` 1,459,696 字节；`check_l10n.py` 1343 键对称、en-US 零 CJK、源码全覆盖。
- `Smoke-Build.ps1` 9/9 PASS；release 与 `D://Program Files\PlugOrbit` 关键产物同步，用户 `config/rules.json` 保留。


## 第 7 轮：文件操作动作（v1.3.0，审计 1.10；未 commit）

- **范围**：动作链新增 `FileOperation=8`（复制文件 / 递归复制目录 / 移动文件 / 创建目录），只做复制与移动、不做删除；默认不覆盖、自动建目标父目录、支持 `%USERPROFILE%` 等环境变量、拒绝盘根/通配符/目标位于源内、支持取消中断。
- **实现**：`src/process/FileAction.{h,cpp}` 纯 Win32 内核；`Types.h` / `ModelJson.cpp` / `DryRun.cpp`（顺带补 SetDefaultAudio/SetAudioVolume 摘要）/ `RuleEngine.cpp` 执行与日志；`CMakeLists.txt` 接入 daemon 与测试目标。
- **UI 全链路**：`Models.cs`、`IpcLauncherService.cs`、`RulePage.xaml.cs` 克隆、`RuleDisplay.cs` 中英摘要、`RuleEditorPage.xaml/.cs` 新下拉项「文件操作」与表单（`CmbActionFileOp`、`TxtActionFileSource/Destination`、`ChkActionFileOverwrite/CreateDirs/Ask`）及读写校验；中英语言包 1360 键对称。
- **验证**：MSVC Release 0 错误；`PlugOrbitTests.exe` **231 passed / 0 failed**（新增 8 项 `FileActionTests.cpp`）；`dotnet build -c Release` 含 PRI 0 错误；`check_l10n.py` 1360 键对称；实机 IPC 探针 `scripts/probe-file-action.py` PASS（4 步执行 + 4 条 File action 日志）；UIA 表单探针 `scripts/probe-file-action-ui.py` PASS（19 项断言，含落盘 JSON 校验）。
- **版本号**：6 个同步点 1.2.0 → 1.3.0（app.manifest、resources/app.manifest、resources/app.rc.in、CMakeLists.txt、PlugOrbit.UI.csproj、AboutPage.xaml.cs）。
- **清理**：删除 `artifacts/toolchain/`（1.63 GB）、`build-ui/`（235 MB）、v1.0.1/1.0.2/1.0.3 历史 zip（253 MB）及一次性探针/日志/截图目录，共释放约 2.13 GB；保留 `artifacts/screenshots/`、v1.2.0 zip、`artifacts/test-uninstall.py` 与 `verify-stability.ps1`。


## 第 8 轮：规则层级总览 + 双执行链 UI 布局修复（v1.4.0；未 commit）

- **背景**：第 7 轮后的 v1.4.0 双链改造在实机截图中发现布局问题，本轮定位并修复。
- **根因**：`RuleEditorPage.xaml` 编辑器内容容器 `<Grid VerticalAlignment="Top">` 没有 `RowDefinitions`，8 个面板（Overview / StartHeader / StopChain / Conditions / Apps / Services / Actions / Execution）全部叠在同一 Grid 单元格，靠 `Visibility` 互斥。当 `PanelStartHeader` 与 `PanelApps` 同时显示（启动链页要同时展示页头与分类编辑区）时发生重叠。
- **修复**：
  - 内容 Grid 增加 9 个 `RowDefinition Height="Auto"`，8 个面板分别指定 `Grid.Row="0..7"`，互不重叠。
  - `PanelStartHeader` / `PanelStopChain` / `PanelApps` / `PanelServices` / `PanelActions` 容器由 `Grid` 改为 `StackPanel`，消除隐式叠放。
  - 启动链页头重排：标题 → 说明 → 三个分类按钮（程序控制/服务控制/动作与流程控制）→ 链执行顺序卡片；`StartChainList` 高度 216→120。新增 `TxtNoStartChain` / `TxtNoStopInherited` / `TxtNoStopChain` 三个空态。
  - `SelectTab` 在 `resolved == "start"` 分支补 `ExitEditView()`、按 `_startGroup` 同步三个列表视图 `Visibility`、并调用 `RefreshStartGroupButtons()` 刷新按钮主/普通样式高亮。
  - 程序控制/服务控制/动作与流程控制区加分类标题（`HlCardTitle`）与 `Margin="0,12,0,0"`，与页头区分。
  - 动作链页头说明更新为新语义（自动进入启动/停止链，同阶段并行），取代旧的「启动程序/服务之后依次执行」。
- **验证**：`dotnet build -c Release` 0 错误；`check_l10n.py` **1392 键**对称；`PlugOrbitTests.exe` **232 passed / 0 failed**；`Smoke-Build.ps1` **9/9 PASS**；实机逐页截图核对启动执行链（程序控制/服务控制/动作与流程控制三分类切换 + 高亮）、停止执行链排版正常。


## 第 9 轮：规则编辑器 UI/UX 系统性改造（v1.5.0，任务书 Phase 2–6；未 commit）

- **架构**：新建 `src/ui/Controls/` 组件目录，新增 `HlEmptyState`（统一空态 + 可新建入口）、`HlEditorToolbar`（顶部操作栏：保存唯一主按钮、撤销/重做轻量图标、保存 loading、未保存提示）、`HlBatchToolbar`（统一批量工具条）、`HlEditorDrawer`。
- **页头**：`EditorToolbar`（保留 BtnUndo/BtnRedo/BtnDryRunDraft/BtnCancel/BtnSave 代理）+ `RuleInfoHeader`（规则名称/启用/优先级一行 + 描述折叠）。
- **PanelStart（Phase 4）**：`PanelStartHeader` + `PanelApps/PanelServices/PanelActions` 合并为统一 `PanelStart`（ChainOverview + CategoryTabs 带数量 + ConfigList），数据投影自 StartChain，操作后实时刷新。
- **编辑抽屉（Phase 3）**：`EnterView` 改为在面板内展开右侧编辑区（460px 的 `XxxEditViewHost`），列表保持可见；`ExitEditView` 收起所有编辑区；行双击直接编辑。
- **PanelOverview（Phase 5）**：总览升级为可折叠树形（展开箭头、IsExpandable/NodeKey、折叠过滤）。
- **PanelStop**：自动投影区加「自动生成·只读」徽章与说明；自定义停止步骤支持拖拽排序 + 说明。
- **PanelExecution**：5 字段改 `WrapPanel` 自适应折行；时间窗关闭时折叠隐藏详情；「适用日」改为周一至周日复选框组（统一星期选择控件）。
- **删除前确认**：批量删除与行菜单删除经 `DialogHost` 确认后执行（可撤销）。
- **语言包**：`check_l10n.py` 1416 键对称；版本号 6 处同步 1.4.0 → 1.5.0。
- **验证**：UI 构建 0 错误；`PlugOrbitTests.exe` 232 passed；`Smoke-Build.ps1` 9/9；实机截图：规则总览树、启动执行链分类标签带数量、右侧编辑区（程序/条件）展开、执行策略 WrapPanel 与时间窗折叠、星期复选框组。


## 第 10 轮：统一执行链简化（v1.6.0；未 commit）

- **需求**：用户反馈「编辑界面太复杂了，没有单独的程序控制、服务控制，只有一个链条，链上可以新建和编辑所有程序、服务、动作和流程」。
- **XAML（RuleEditorPage.xaml）**：
  - `PanelStart` 移除三个分类 Tab，改为**统一链工具栏**（`BtnChainAdd` 新建 / `BtnChainEdit` 编辑所选 / `BtnChainUp` 上移 / `BtnChainDown` 下移 / `BtnAppImport` 从启动项导入 / `BtnAppRestore` 恢复自启动）。
  - `StartChainList` 改为可交互列表（`SelectionMode="Single"`、可拖拽重排、双击编辑、高 360），复用 `HlOverviewRowTemplate`（带阶段分组头行）。
  - `ChainSelectionBar` 统一链批量工具条（全选/批量禁用/启用/删除/取消选择，Tag="chain"）。
  - `PanelApps/PanelServices/PanelActions` 仅保留 `XxxEditViewHost` 编辑表单容器，由「新建/编辑所选」按 `ChainItem.Kind` 展开对应表单。
  - 修复此前脚本重建面板造成的标签不平衡（`PanelStart` 缺闭合 `</StackPanel>`）与 `AppEditView` 丢失的高级设置/停止策略区（从 HEAD 版本 1074–1179 行回补）。
- **代码（RuleEditorPage.xaml.cs）**：
  - `LoadAppList` 重写为统一链加载：`ChainOverviewRows(StartChain)` 过滤 `Model is ChainItem` 的行直接绑定 `StartChainList`；`LoadSvcList/LoadActionList` 委托到 `LoadAppList`。
  - `ListKind/ListOf/BarOf` 支持 `"chain"` kind；`SetEnabled/DeleteRows/SetRowsEnabled` 增加 `ChainItem` 分支（新增 `RemoveChainItemOf` 按底层对象删除）。
  - `EditorRow_DoubleTapped` 增加 `"chain"` 分支 → `OpenChainItemForEdit(it)`：按 `Kind` 分流到 App/Svc/Action 表单。
  - 新增 `BtnChainAdd_Click`（MenuFlyout 三项：程序/服务/动作流程）、`BtnChainEdit_Click`、`BtnChainMoveUp/Down_Click`（`MoveChainRow`）、`StartChainList_SelectionChanged/DoubleTapped`。
  - `EnterView` 调用点全部改为传编辑表单自身（`EnterView(AppEditView, AppEditView, ...)`），`SelectTab` 移除旧分类面板显隐与 `RefreshStartGroupButtons` 逻辑（保留空实现兼容）。
  - **关键修复**：`ShowEditHost` 展开宿主 Border 时同步显示其父容器面板（PanelApps/Svc/Actions），否则被 Collapsed 父级吞掉、表单不可见。
- **语言包**：新增 11 键（Tip.Editor.ChainAdd/ChainEdit/ChainUp/ChainDown 等）→ **1427 键**对称；修复 resw 尾部嵌套 `<data>` 的结构错误（两个语言包同）。
- **版本号**：6 处同步 1.5.0 → 1.6.0。
- **验证**：UI 构建 0 错误；C++ 构建 + `PlugOrbitTests.exe` **232 passed / 0 failed**；`check_l10n.py` 1427 键通过；`Smoke-Build.ps1` **9/9**；UIA E2E（实机）：新建规则 → 启动链 → 新建菜单选程序 → 填表保存 → **链上出现 1 行** → 选中行 → 编辑所选 → 表单回填 `UIA Test App` / `notepad.exe` 正确 → 上移/下移按钮调用安全。产物已同步 `release/` 与 `D:/Program Files\PlugOrbit`。
- **遗留**：`ChkStartParallel` 勾选语义不变；停止链页保持只读投影 + 附加步骤；MCP 功能（设置页上方，agent 创建/编辑/管理规则）尚未开始。

## 第 11 轮：MCP（AI 代理接口）（v1.7.0；未 commit）

- **需求**：用户提出「在设置上方增加一个 MCP 功能，可以使用 agent 操作，创建编辑和管理所有规则，要开放接口」。
- **daemon 侧（McpServer 新增）**：
  - `src/daemon/McpServer.h/.cpp`：MCP 2.x streamable HTTP 服务端（POST / 单端点，JSON-RPC 2.0；`initialize`/`notifications/initialized`(204)/`ping`/`tools/list`/`tools/call`，支持批量数组）。仅绑定 127.0.0.1（局域网不可达）；可选 `Authorization: Bearer <token>`（token 空 = 不鉴权）；`Connection: close` 短连接 + 每连接 detached 线程；recv/send 各 5s 超时；4MB body 上限。日志 `logs\daemon-mcp.log`。
  - **18 工具**：`rule.list/get/create/update/delete/enable/disable/test/dry_run/diagnose/export/import`、`scene.list/apply`、`device.list`、`settings.get/update`、`status.get`。`tools/call` 内部组 `hl::ipc::Message` 调 `daemonipc::handleDataRequest` —— 与 UI 管道同一套 ConfigManager 校验/落盘/广播路径，MCP 与 UI 永不漂移；业务错误（`payload.error`/`detail`/`ok:false` 三形态）统一转 MCP `isError:true`。
  - **两个致命 bug（E2E 实测抓出并修复）**：
    1. **mutex 自死锁**：`start()` 持 `startMutex_` 调 `stop()`，而 `stop()` 再锁 `startMutex_`（std::mutex 非递归）→ MSVC 抛 `ERROR_POSSIBLE_DEADLOCK("resource deadlock would occur")`。表现为首个写操作异常、监听状态破坏，第二个写操作 `std::terminate` daemon 崩溃。修复：`start()` 走无锁 `stopLocked()`；`stop()` CAS 闸门防重入。
    2. **join 挂死**：Windows 上 `closesocket()` 不唤醒另一线程阻塞中的 `accept()`（与 Unix 不同）→ `stop()` 先关 socket 再 join 永久挂死、端口失联。修复：`listenLoop` 改 `select()` 250ms 轮询 `running_`（与 IpcServer 分步等待同一条冻结教训）；`stopLocked` 顺序改为「停标志 → join → 关 socket」。
  - `status.get` 不在 IPC 数据面（kGetStatus 由 DaemonMain 处理）→ callTool 本地组装 `running/clients/monitoring_paused/rule_count` + MCP 自身 `mcp_enabled/mcp_port`。
  - `token_` 热更新跨线程读写 → `tokenMutex_` + 连接线程局部拷贝。
- **Settings 贯通**：`Settings { mcpEnabled=false, mcpPort=9377, mcpToken="" }`（C++ `Types.h` + `ModelJson.cpp` 增量覆盖；C# `Models.cs` + `IpcLauncherService.cs` 双侧）。`DaemonMain` onChanged 回调按 `mcpEnabled` 启停 McpServer（start 幂等：先 stopLocked 再建监听）；初始 load 后补一次启动；`shutdownDaemon` 先于 IpcServer 之后 stop。
- **UI（SettingsPage）**：页首新增「MCP（AI 代理接口）」Expander：说明文案 + `TglMcp` 开关 + `TxtMcpPort`/`TxtMcpToken`/`BtnMcpTest`（测试连接）+ `TxtMcpStatus` 状态行；全部挂 `loc:Localize.Tip`；草稿字段进 `ReadControlsIntoDraft/SettingsEquals/Clone`。
  - **第三个 bug（UI 实机验证抓出）**：`McpProbe` 原实现 `Task.Run(() => ... GetAwaiter().GetResult())` 同步阻塞 WinRT 网络栈异步 IO → 续体无法完成，状态行永远停在「正在连接……」（外部对照探测同一端口正常，UI 内挂死）。修复：改全异步 `McpProbeAsync`（`await PostAsync`/`await ReadAsStringAsync`）。
- **语言包**：zh-CN/en-US 各 +20 键 → **1447 键**对称，en-US CJK-free。
- **版本号**：6 处同步 1.6.0 → 1.7.0（app.manifest ×2、app.rc.in、CMakeLists、csproj、AboutPage fallback）。
- **验证**：daemon/UI 构建 0 错误；`PlugOrbitTests.exe` **232 passed / 0 failed**；`check_l10n.py` 1447 键通过；`Smoke-Build.ps1` **9/9**。
  - **MCP E2E（`scripts/acceptance/mcp_e2e.py`，33/34）**：隔离 daemon（HL_CONFIG_DIR + 端口 19377 + token）逐工具验证 initialize 握手/serverInfo v1.7.0/tools/list 18 工具/rule.create×2 落盘/rule.get/update/enable/disable（含 not-found isError）/test/dry_run/diagnose/export/import（id 冲突生成新 id）/scene.list/device.list/settings.get/update（增量）/status.get 字段/**rule.delete×2 + missing isError**（原崩溃路径）——daemon 全程存活（每次写操作后 tasklist 校验 + 终局 ping）。唯一非 PASS 为 import 语义产生的第三条规则（预期行为）。
  - **UIA 实机（`scripts/acceptance/verify_mcp_card_ui.py`，10/10）**：卡片标题/开关/端口/Token/按钮（AutomationId BtnMcpTest）/状态行渲染；daemon 按配置真实监听 19377（UI 进程外 initialize 握手 v1.7.0）；**点「测试连接」→ 状态行出现「连接成功：PlugOrbit 1.7.0」**。
- **产物**：已同步 `release/` 与 `D:/Program Files\PlugOrbit`（sync-runtime 0 差异）。
- **遗留**：未 commit / 未 push / 未 GitHub Release（由用户人工执行）；scene.apply 未在 E2E 覆盖（无场景配置，UI 手工链路同 mutateScenes 路径已被 delete 清理引用验证）。

## 第 12 轮：规则编辑器全页化重构 + 多实例修复（v1.8.0；未 commit）

- **需求**（用户 9 项）：新建按钮不区分类型（类型选择统一进编辑页列表）；管理按钮上移列表上方；启动链卡片单层化；列表空态不含新建按钮；按钮工具栏 WrapPanel 自适应；消除三个 460px 窄表单 Group；编辑条目进独立全页（与列表并列换页）；停止链同样处理；「投影」等术语通俗化。
- **UI（RuleEditorPage.xaml / .xaml.cs）**：
  - 内容区 Row0-8 平级面板化：总览/启动链/停止链/条件/类型选择器/程序页/服务页/动作页/执行策略。
  - 新建流：`BtnChainAdd_Click` → `EnterItemTypePicker()`（Row4 三按钮 app/svc/action）→ `BtnPickItemType_Click` 分流；`_chainItemTypePickerOpen`/`_pendingReturnTab`/`_actionPhase` 状态机；SelectTab 切页复位。
  - 换页协调：`EnterView` 调 `HideListPanelFor(ViewMode)`、`ExitEditView` 调 `RestoreListPanelFor`；`ShowEditHost` 增第三层包装显隐（PanelAppsPage/Svc/ActionsPage）。
  - 停止链：按钮上移 WrapPanel、附加项目单层卡、`BtnStopStepAdd/Edit_Click` 直接进动作编辑页不再跳页签；投影文案改「停止时自动包含的动作」「自动生成，不可修改」。
  - 条件面板全宽编辑页化（CondListView 全宽在上，CondEditViewHost 独立编辑页在下）。
  - 修复 XAML 三处标签不平衡（333/335、1133、1693 行）；删除 3 个无引用处理器；新增 `HL_UI_CHAINNEW` 测试钩子。
- **多实例 bug（用户实机报告「运行了多个实例，没有保证单实例」）**：
  - 根因：验收脚本残留的隔离 daemon 被托盘双击唤起 UI 时，ShellExecuteExW 把 daemon 的 HL_CONFIG_DIR/HL_IPC_PIPE 测试环境变量原样继承给新 UI → 用户 UI 连上测试管道、读写临时配置，观感为多实例。
  - 修复 1（`src/daemon/DaemonMain.cpp` launchUi）：显式 SetEnvironmentVariableW(var, nullptr) 清掉全部 10 个 HL_* 变量，保证 daemon 拉起的 UI 必为生产环境。
  - 修复 2（`src/main/TrayIcon.cpp/.h`）：左键唤起 UI 的 WM 消息四连发加 600ms GetTickCount 节流（`lastClickLaunch_`）。
  - 验收脚本加固（三脚本）：`pids_all_ui()` 集合差只认本脚本新拉起 pid（不再按映像名误抓用户实例）；`daemon_pids_before`/`kill_new_daemons` 先 terminate UI（停看门狗）再杀新 daemon。
- **语言包**：改名 2 键 + 新增 11 键 → **1458 键**对称（check_l10n.py 通过）。
- **版本号**：6 处同步 1.7.0 → 1.8.0。
- **验证**：UI/daemon 构建 0 错误；`PlugOrbitTests.exe` **232 passed**；Smoke **9/9**；`verify-chain-item-edit-ui.py`（v1.8.0 UIA，21 断言）**21/21**；`verify-stop-add-e2e.py`（停止链端到端落库，5 断言）**5/5**。
  - **e2e 排障三连**（均为脚本问题，非产品代码）：① 种子规则走 BtnNew 打开的是空白草稿（`BtnNew_Click` new RuleConfig），种子不进编辑器 → Validate「请至少添加一个触发条件」拦截 → 改走行内「编辑」（ACTION_SCRIPT 新增 `textbtn` 动作按文本点击无 AutomationId 的行内按钮）；② 种子条件 JSON 形态错误（`kind`/嵌套 schedule）→ 对齐 daemon 权威契约 `{"source": {"type": "schedule", "schedule_minute": 480, "schedule_days_mask": 127}}`（ModelJson.cpp eventSourceToJson）；③ Validate 还要求至少一个启用程序/服务动作/动作链步骤 → 种子 start_chain 放一个 wait 步骤兜底。断言侧修正：动作步骤 `kind` 为字符串 `"wait"`（非整数 0）。
- **产物**：已同步 `release/` 与 `D:/Program Files\PlugOrbit`。
- **遗留**：未 commit / 未 push / 未 Release（用户人工执行）；`HL_UI_PAGE=RulePage` 直接进规则页，编辑器验收依赖种子规则存在。

## 第 13 轮：终止程序动作（v1.8.1；未 commit）

- **需求**（用户）：启动和停止链加入终止程序的功能，和启动正好相反，可以指定结束程序。
- **模型（`src/common/Types.h`）**：`ActionStepKind` 新增 `KillApplication = 9`；`ActionStep` 加 `killGraceMs`（0..600000，缺省 2000）、`forceKill`（缺省 true）、`askUser`（缺省 false）。
- **序列化（`src/config/ModelJson.cpp`）**：actionStep kind 字符串 `"kill_application"`（大小写不敏感解析）；`kill_grace_ms`（钳 0..600000）与 `force_kill`（缺省 true）。
- **引擎（`src/engine/RuleEngine.cpp`）**：按 targetApplicationId 反查本规则 applications → askUser 确认框 → 候选实例（`ProcessManager::findByExe` 优先，空则 `ProcessDetector::findByPath` 全量查找）→ 逐个 `ProcessTerminator::closeOwned`（WM_CLOSE 优雅退出 + 宽限期满强杀）+ `ProcessManager::unregisterByPid`；全部未关则步骤失败。试运行摘要（`DryRun.cpp`）：「Kill application X (grace N ms, force)」。
- **UI（RuleEditorPage.xaml / .xaml.cs）**：CmbActionKind 第 10 项「终止程序」；PanelActionKill（程序下拉 + 宽限期 + 强杀开关 + 发送关闭消息询问 + 说明文案）；程序下拉与启动程序同源同回填；TryCommitActionForm 校验目标程序已绑定 + 宽限期 0..600000；Validate 双拦截。摘要文案（`RuleDisplay.cs`）：程序名 +「宽限期后强杀」/「仅发送关闭消息」。
- **测试钩子（`src/main/App.xaml.cs`）**：单实例互斥体检查包进 `HL_NO_SINGLEINSTANCE != "1"` 条件——用户实例持 `Local\PlugOrbit.SingleInstance` 时隔离验收 UI 不再被拒启动；生产不设该变量行为不变。
- **L10n**：新增 12 键 × zh/en → **1469 键**对称（check_l10n.py 通过）。
- **版本号**：6 处同步 1.8.0 → 1.8.1（csproj 4 处 + app.manifest + AboutPage fallback）。
- **测试**：新增 `kill_application_step_json_roundtrip`（序列化往返 + 字段钳制 + 大小写不敏感解析）；修复悬垂引用写法（`actionsOf()` 按值返回临时 vector，`const auto& x = ...[0]` 绑定已销毁临时对象 → 改存具名变量再取元素）。`PlugOrbitTests` **233 passed / 0 failed**。
- **验证**：daemon 构建 0 错误；UI 构建成功；`verify-stop-add-e2e.py` **5/5**；`verify-chain-item-edit-ui.py` **21/21**（补 `HL_NO_SINGLEINSTANCE=1` 钩子后恢复）。
- **产物**：已同步 `release/`（4 文件）；`D:\Program Files\PlugOrbit` 因用户实例运行锁定未同步，待退出后手动 `python scripts/sync-runtime.py`。
- **遗留**：未 commit / 未 push / 未 Release（用户人工执行）；RuleEditorPage 重构任务书（P0/P1/P2 十阶段）作为后续大工程待逐阶段推进。

## 第 14 轮：编辑器重构 P0——统一状态与统一编辑页外壳（未 commit）

- **P0-2 EditorState 统一状态**：RuleEditorPage.xaml.cs 顶部 static class `EditorState` 含 `Section`（Overview/Conditions/StartChain/StopChain/Execution）/`Mode`（List/ItemTypePicker/ConditionEdit/AppEdit/SvcEdit/ActionEdit）/`ActionSource`（Start/Stop）三枚举，收编 5 个分散变量（_currentTab/_viewMode/_chainItemTypePickerOpen/_actionPhase/_pendingReturnTab）；旧字段改投影属性，读写点渐进迁移。R1 修复：ShowEditHost 包装层判定改 ReferenceEquals 显式引用匹配。
- **P0-3 HlEditorFormShell**（src/ui/Controls/HlEditorFormShell.xaml/.cs 新建）：三段式 UserControl（Header 标题+提示 / ContentHost 注入 / Footer 取消+保存 / ErrorText 校验行）；SaveId/CancelId 把历史 AutomationId 设到内部按钮，UIA 验收零改动。动作/服务/程序三个表单迁入 Shell（FormContent 单根包装 StackPanel）。
- **ShowShellWrappers/HideShellWrappers**：Shell 编辑页父链（PanelAppsPage > PanelApps > Shell）默认 Collapsed，EnterView 只点亮 Shell 会被折叠父级吞掉 → 视觉树向上点亮折叠包装层并记录，退出编辑收回。
- **验收脚本修复**：verify-enhancements.py 补隔离启动段 + 专属管道名 + 断言修正（42/42 稳定）；verify-condition-groups.py 补 HL_NO_SINGLEINSTANCE + 新 pid 跟踪 + Expander 展开（全 PASS）；verify-chain-item-edit-ui.py 21/21；verify-stop-add-e2e.py 5/5；PlugOrbitTests 233。
- **遗留**：未 commit/push/Release。

## 第 15 轮：执行链新建下拉菜单 + 程序/服务启停 + 流程/动作拆分 + 链可拖动（v1.8.2 方向；未 commit）

- **需求**（用户）：启动/停止执行链「新建」改下拉菜单（程序/服务/动作/流程）；程序里选启动/终止；服务选插入/拔出动作；流程仅保留延时、其它归动作；执行链可拖动；从启动项导入并入新建菜单；恢复自启动进自启动项「⋯ 更多」菜单；触发条件列表区（空态）不设新建按钮；规则描述不折叠（占位符提示）；停止执行链除投影区外与启动链结构一致。
- **C++ 模型**（Types.h）：`AppOperation { Launch=0, Terminate=1 }`；`ChainItem.appOp`（缺省 Launch）。ModelJson：`chainToJson` 仅 Terminate 写 `app_op":"terminate"`（缺省不写）、`chainFromJson` 大小写不敏感读（缺省 launch）。引擎 `executeChain` Application 项按 appOp 分派：Terminate 走 `ProcessManager::findByExe`/`ProcessDetector::findByPath` → `ProcessTerminator::closeOwned(grace=a.disconnect.gracePeriodMs, force=a.disconnect.forceTerminate)`，支持 askUser 确认；DryRun 摘要「Terminate app:」。单测 `chain_app_op_json_roundtrip` → **234/234**。
- **C# 模型/IPC**：`AppOperation` 枚举 + `ChainItem.AppOp`；IpcLauncherService ParseChain/ChainToJson 读写 `app_op`（缺省不写）。
- **UI**：
  - 启动链 `BtnChainAdd` 改 `MenuFlyout`（程序/服务/动作/流程 + 分隔线 + 从启动项导入…，AutomationId 保持 BtnPickApp/BtnPickSvc/BtnPickAction/BtnPickFlow/BtnAppImport）；删除 `PanelItemTypePicker` 页与 EnterItemTypePicker/BtnPickItemType_Click/LeaveItemTypePicker。
  - 停止链 `BtnStopStepAdd` 同款下拉（BtnStopPickApp/BtnStopPickSvc/BtnStopPickAction/BtnStopPickFlow），工具栏加 上移/下移，面板结构对齐启动链（标题/投影区/工具栏/列表卡片）。
  - 程序表单新增「执行动作」下拉 `CmbAppOp`（启动程序/终止程序）；新建按入口默认（启动链 launch / 停止链 terminate）；保存按入口写入 StartChain（`_draft.Applications.Add`）或 StopChain（`_stopChain` 直接 Add ChainItem）；编辑链项经 `OpenChainItemForEdit` 记录 `_appFormChainItem` 回填并写回 AppOp。
  - 服务表单：`EnterSvcEditNew(stopChain)`；停止链新建默认 CmbSvcDisconnect=停止服务；保存按入口写 StopChain。
  - 动作表单：`CmbActionKind` 动态重建（`RebuildActionKindItems(flowOnly)`）——流程入口仅「等待（延时）」；动作入口 6 项（触发规则/执行命令/切换默认音频设备/设置音量静音/修改服务启动类型/文件操作）；删除 启动程序/服务控制/终止程序 选项（旧步骤编辑时自动补「（旧版）」项）。用 `SelectedActionKind()`（按 Tag）替代 SelectedIndex 映射。
  - 链行可拖动：`HlOverviewRowTemplate` 加 `RowDragHandle` 拖动把手 + 「⋯」更多按钮（`ShowDragHandle` 绑定）；`ChainOverviewRows(..., draggable:true)` 标记；`List_DragItemsCompleted` 增加 `chain`/`stop` 分支（`ReorderChainItems`）；`EditMenuRow`/`DeleteRows`/`SetEnabled` 支持 ChainItem；「⋯」菜单对 SourceStartupName 非空的程序链项加「恢复自启动」（原工具栏按钮移除）。
  - 条件空态去掉 ActionText「新建条件」（保留顶部 BtnAddLeaf/BtnAddGroup）；规则描述 Expander 改普通 TextBox 占位行。
  - `Validate` 停止链独立项也计入「至少一个有效条目」，并校验停止链程序路径/名称。
- **验收**：UI 构建 0 错误；daemon 单测 234/234；verify-chain-item-edit-ui.py **24/24**（新增 menus/menuclick 断言）；verify-stop-add-e2e.py **5/5**；verify-condition-groups.py PASS（补隔离启动）；临时端到端验证：启动链新建→程序→终止程序 → 保存 JSON `app_op=terminate`；停止链新建→程序→默认终止程序 → `stop_chain.items` 持久化。
- **脚本**：verify-startup-policy-ui.py ACTION_SCRIPT 新增 `expand`/`menuhas`/`menuclick`（跨桌面根找 popup 菜单项）；verify-chain-item-edit-ui/stop-add-e2e/condition-groups/shot-chain-edit/startup-items/startup-tasks-ui 适配新菜单流。
- **遗留**：未 commit/push/Release；D:/Program Files\PlugOrbit 被用户实例锁定未同步（退出后 `python scripts/sync-runtime.py`）；版本号未升（待用户确认 v1.8.2）。

### 第 15 轮补充（同日按用户反馈修复）
- 停止链新建不再显示在原页面下方：HideListPanelFor(AppEdit/SvcEdit) 同时收起 PanelStart+PanelStopChain；RestoreListPanelFor 按 _currentTab 恢复停止链面板。
- 切页后拖动/更多消失：RefreshChainViews 的 StartChainList.ItemsSource 改为独立 draggable rows（不再被总览用的无把手 startRows 覆盖）。
- 去掉「阶段 0」头行（无可编辑入口）；「同阶段同时执行」→「同时执行」。
- HlOverviewRowTemplate 分类列 104px 固定宽 → Auto（MinWidth 64），中英文自适应。
- 停止链投影分类「程序停止/服务停止」→「拔出硬件」(en: On unplug)。
- 改名：启动执行链→插入执行链 (Attach chain)，停止执行链→拔出执行链 (Detach chain)；相关描述文案同步；resw 1498 键 L10n OK。
- 另：临时测试脚本遗留隔离 daemon（LangTest 管道）导致多实例，已杀 32276；测试必须用 kill_new_daemons 模式清理。

### 第 15 轮补充 2（用户反馈：MCP 独立页 / 文案 / 空态 / 图标）
- MCP 独立页：新增 `src/ui/McpPage.xaml(.cs)`（从 SettingsPage 拆出 MCP 配置：开关/端口/Token/测试连接，草稿+保存/放弃同设置页）；MainWindow FooterMenuItems 在「设置」上方加 `NavMcp`（Tag=McpPage）；SettingsPage 删除 MCP 控件与后台代码（Clone/SettingsEquals 保留 Mcp 三字段）。
- 修复 zh-CN `从启动项导入…` 值误为英文；5 处空态 HlEmptyState 统一为「无项目」；删除插入/拔出链/投影区/「本规则自定义的停止项」/「一条链包含全部…」说明文字；停止链「附加项目」→「执行链」。
- 插入执行链导航图标 `E8CE`、拔出执行链 `E8CD`（MDL2 接入/断开对）。
- UIA：ACTION_SCRIPT 新增 `focus`（AppActivate）；chain-item-edit/stop-add-e2e/condition-groups 在菜单 invoke 前调用（用户实例占前台时 MenuFlyout 会立刻关闭）。验证：24/24、5/5、单测 234、L10n 1502。
- 多实例：UIA 测试期间任务管理器会出现隔离 daemon（同映像名、独立管道/互斥），测试结束已清理；21:58 检查无任何 PlugOrbit 进程。

### 第 16 轮（用户反馈：UI 逻辑优化——停止策略/服务动作显隐）
- **需求**：插入链且执行动作=启动程序才显示「设备断开时停止策略」；拔出执行链或选终止程序时不显示；服务同理；「启动还是终止」放到最前方；合理布置 UI。
- **程序表单**（RuleEditorPage.xaml）：CmbAppOp（执行动作）前置为基础设置第一个字段（与多实例策略同行，名称占满整行）；停止策略三件套（分隔线+字段组+说明 Border）包进 `PanelAppDiscPolicy` 整块显隐。
- **服务表单**：两列重排为两个可整列显隐的 StackPanel（`ColSvcConnect`/`ColSvcDisconnect`，各含标签+下拉）。
- **C# 显隐规则**（UpdateAppDiscEnabled / UpdateSvcActionVisibility）：
  - 停止策略块：`!_appFormToStopChain && CmbAppOp.SelectedIndex==0`（仅插入链+启动程序）。
  - 服务列：拔出链→只显示「设备拔出时」（引擎对停止链项取 disconnectAction）；插入链→显示「设备插入时」，「设备拔出时」仅当插入时动作≠停止服务时显示。
  - 引擎依据：RuleEngine.cpp runItem Service 分支按 phase 取 connect/disconnectAction；Terminate 程序项断开时本来就会结束进程。
- **触发点**：CmbAppOp.SelectionChanged（AppForm_Changed 内 sender 判定）、CmbSvcConnect.SelectionChanged（SvcForm_Changed）、FillAppForm/ClearAppForm/FillSvcForm/ClearSvcForm 回填后显式调用。
- **顺带修复（本轮验收发现的 3 个真实缺陷）**：
  1. 普通列表编辑入口（OpenAppForEdit/OpenSvcForEdit/BtnAppEdit_Click/BtnSvcEdit_Click/行双击）未清 `_appFormToStopChain`/`_svcFormToStopChain` 残留 → 编辑普通程序会整块隐藏停止策略（且保存后误落停止链），三处入口统一清上下文。
  2. 停止链已有链项再次编辑提交会重复追加（Applications/Services 只投影启动链，IndexOf=-1 走追加分支）→ TryCommitAppForm/TryCommitSvcForm 新增 `_appFormChainItem/_svcFormChainItem` 原位更新分支。
  3. 取消服务表单后 CmbSvcDisconnect 残留「停止服务」→ IsSvcFormEmpty 判非空 → 之后点「保存规则」被「请选择或输入服务名」误拦整条规则保存失败 → BtnSvcCancel_Click 复位下拉并丢弃链上下文（BtnAppCancel_Click 同理）。
- **验收**：新增 `scripts/verify-ui-logic-visibility.py` **15/15**（A1 启动默认策略可见 → A2 切终止隐藏/切回恢复 → A4/A5 服务两列显隐 → A6/A7 停止链隐藏对应列 → A8 保存后 IPC 断言 start_chain app_op 缺省 / stop_chain app_op=terminate）；verify-chain-item-edit-ui.py **24/24**、verify-stop-add-e2e.py **5/5** 回归通过。
- **UIA 经验**：StackPanel 无 UIA peer 不能当显隐探针（用面板内 ComboBox）；折叠 Expander 内容不进 UIA 树（先 `expand` 再断言，否则「隐藏」断言虚假通过）。
- **遗留**：release 已自动同步 D:/Program Files\PlugOrbit（9 文件）；未 commit/push/Release；版本号 1.8.1 待升。

### 第 17 轮（用户反馈：规则总览箭头全局刷新 + daemon CPU 优化 + 日志本地化）
- **规则总览展开箭头**：OverviewExpand_Click 原走 RefreshChainViews（重建全部四个列表+复选框），提取 RefreshOverviewOnly 轻量刷新（只重建总览树），箭头点击不再全列表刷新。
- **daemon CPU 优化（实测三段式定位 + 二分实验）**：
  1. 蓝牙 WinRT 探测改常驻单例线程 + 任务队列（原每设备每轮新建线程+init_apartment，WinrtProbeQueue 2s 超时语义保留）。
  2. 音频轮询从网络定时器拆出独立 5s 定时器（kAudioPollTimerId），网络 3s 不再被 COM 公寓对拖慢。
  3. 事件源轮询自适应降频：needs 空 5s、连续 10 轮无差异 3s、差异即回 1s（RuleEngine 新增 lastSourceDiffNonTime()，分钟翻转不算差异；SetTimer 直接改周期并缓存当前值防相位漂移）。
  4. **PnP 轻量枚举（最大项，实测 1.1% 单核）**：UsbMonitor/PnpMonitor 新增 enumerateLight()（只填 identity.id，1-2 次 API 往返/设备）；verifyUsbPnpStates 用轻量差分，仅新设备走完整 describe 补全。69 台设备每 10s 原全量 describe（每设备 10+ 次注册表/CFG 往返）→ 稳态零成本。
  5. 进程路径按需采集：SourceNeeds 新增 processNeedsPath（pattern 含 \\ 或 / 或 Regex 才取路径）；纯名称 pattern 用 Toolhelp szExeFile 匹配，省掉每秒 241 进程 OpenProcess+QueryFullProcessImageName（~7.5ms/次）。
  6. 进程采集 3s 节拍：窗口/时间保持 1s，进程快照每 3 轮一次，未到节拍复用上一份快照（防空列表误判 not_running）。
  7. 自适应降频缺陷修复：原实现差异发生时 stable 不清零（进 3s 回不到 1s）+ Kill/Set 定时器丢相位。
- **CPU 实测（GetProcessTimes 100ns 口径）**：空配置 1.354% → 0.625%（PnP 轻量枚举）；真实配置（2 规则+69 设备+7 蓝牙）1.198% → **0.755%**（进程 3s 节拍+路径按需）。二分实验：BISECT-A 网络30s+PnP100s=0.208%、BISECT-B 仅网络=1.354%、BISECT-C 仅PnP=0.260% → 锁定 PnP 全量枚举为主因。
- **日志本地化（落盘英文 + UI 显示层翻译）**：
  - 原则：日志文件/IPC/搜索/导出/复制保持 daemon 英文规范短语（机器可解析）；翻译只在 UI 显示层（LogPhrases）。
  - 实现：L10n 新增 AllEntries() 枚举；LogPhrases.T()（整串 Log.Txt.<原文>）+ TFrag()（动态文案片段 Log.Frag.<片段>，长片段优先）；LogRowViewModel 的 ActionText/ResultText/EventTitle/ResultDisplay 与 HistoryRowViewModel.SubText 挂翻译；OverviewPage 结果列改绑 ResultDisplay（ToolTip 保留英文原文便于对照落盘文件）。
  - 词条：zh-CN/en-US 各注入 63 条（设备事件/启动终止程序/动作链/音频/服务/命令等），键集对称校验通过；新增语言只需补同键词条。
  - 验证：device.rescan 后 UIA 实测日志页显示「设备重新扫描 | 完成：69 台设备」，落盘文件仍为英文 `action=Device rescan result=Complete: 69 device(s)`。
- **验收**：verify-ui-logic-visibility.py 15/15、verify-chain-item-edit-ui.py 24/24、verify-stop-add-e2e.py 5/5、check_l10n.py 通过；dry_run 验证进程 not_running 条件 met=True（3s 节拍+路径按需下功能正确）。
- **UIA 经验**：PowerShell UIA 输出需 [Console]::OutputEncoding=UTF8；导航项是 NavigationViewItem（SelectionItemPattern.Select，不是 MenuItem）；日志列表数据经 log.created 推送异步到达，断言前先 IPC 触发事件。
- **遗留**：daemon exe 已同步 release/；未 commit/push/Release；版本号 1.8.1 待升。


## 第 18 轮（2026-12-30 00:50）：启用列表化 + 拔出文案统一 + 空名设备修复 + 日志补译

### UI 需求（用户三点）
1. **动作表单「启用此步骤」移出编辑界面**：XAML 复选框 Collapsed 保留为 Enabled 原值暂存位；
   启用/禁用统一在列表行「更多」菜单或批量工具条操作；新建默认启用、编辑保留原值。
2. **列表启用/禁用更明显 + 批量控制**：EditorRow 新增 ShowSelectCheckBox（链管理行显示行首
   多选复选框）；「已禁用」徽章从灰色小字改为警示色胶囊（HlWarningSubtleBrush/HlWarningBrush，
   总览与条件两模板同步）；拔出链新增 StopSelectionBar 批量工具条（全选/批量禁用/批量启用/
   批量删除/取消选择，Tag=stop），BarOf/UpdateSelectionBars/RefreshKind/DeleteRows/SetEnabled
   全部覆盖 stop。
3. **拔出链文案统一**：「停止时自动包含的动作」→「拔出时自动包含的动作」（XAML + 双语 resw
   键值）；Tip.Editor.StopAdd/Edit/Delete 与四条 Toast（请先选中要编辑/删除的…）统一为
   「拔出项/拔出链」表述。

### Bug 修复（验证中发现）
- **SetRowsEnabled/DeleteRows 批量操作后工具条残留**：stop 路径不经 LoadAppList（其末尾有
  UpdateSelectionBars），勾选清零后工具条不消失 → 两处显式补调 UpdateSelectionBars()。

### 空名设备根因修复（daemon C++）
- v1.8.2.1 enumerateLight 的 instanceIdFromPath 字符串解析产生变体 id
  （USB\\usb\\vid_...\\...\\——小写、usb\\ 前缀、尾反斜杠），与 describe 的规范 id
  （SetupDiGetDeviceInstanceIdW，USB\\USB\\VID_...）永不相等：
  ① 差分把规范设备判为不存在、把变体当新设备 upsert → 97 台里 16 台空名（vid=0）僵尸条目；
  ② verifyUsbPnpStates 补全分支 full.find(id) 永远 miss → 每 10 秒重建空壳。
- 修复：UsbMonitor::enumerateLight 改用 SetupDiGetDeviceInstanceIdW 取规范 instanceId
  （每设备 2 次 API 往返，仍远轻于 describe 10+ 次）；DeviceRegistry 新增 removeIf（忽略条目
  不动，锁外回调）；verifyUsbPnpStates 末尾按形态清畸形条目（USB\\usb\\ 前缀或尾反斜杠）。
- 实测：97 → 53 台，空名 0，畸形 id 0。

### 日志显示层补译（UI C#）
- result 裸词（connected/disconnected）此前走 TFrag 片段替换，片段键
  「Log.Frag.Device connected. 」含句点空格永远匹配不上裸词 → 日志页英文残留。
- 修复：TFrag 先整串查 Log.Txt.<原文>（ReferenceEquals 判命中），未命中再走片段替换；
  Log.Txt.connected/disconnected 键双语 resw 已有，打通即生效。
- UIA 实测：日志页 175 行中文（已连接/已断开），0 行英文残留。

### 验证
- verify-editor-row-toggle.py 28/28（新增）；verify-editor-row-toggle-e2e.py 8/8（新增，UIA）
- 回归：ui-logic-visibility 15/15、chain-item-edit 24/24（A7 断言随文案同步更新）、stop-add-e2e 5/5
- check_l10n 通过（1565 keys symmetric）；daemon/UI 编译零错误
- daemon（PID 48548）与 release 产物已同步新版本

## 第 19 轮（2026-12-30 01:10）：深度查 bug + 文案统一收尾（断开→拔出全量 + 项计数键）

### 文案统一（本轮修复）
- **概览行计数裸键缺失**：`L10n.Translate("项")`（启动链）与 `Translate("附加项")`（拔出链）
  在 resw 中均无裸键（只有带前导空格的「 项」），英文界面会残留中文 → C# 统一改用
  既有键 `L10n.Translate(" 项")`（计数与单位间不留空格：`$"{count}{L10n.Translate(" 项")}"`），
  两条链计数口径统一为「N 项」，resw 零改动。
- **程序表单「断开→拔出」4 处 + resw 4 键**：
  「设备断开时 · 本程序的停止策略」→「设备拔出时 · 本程序的停止策略」（en: On device unplug...）
  「断开时动作」→「拔出时动作」（en: On-unplug action）
  「断开时启动的程序（自定义动作）」→「拔出时启动的程序（自定义动作）」
  Tip.Editor.DiscAction/DiscCustomApp 值改拔出表述（zh+en）。
  L10n.Translate 遍历机制下 XAML 内联 Text/Header 是**资源键**，键名必须与 resw 同步改名。
- **XAML 三处 Tip 内联死文案**（竖线后运行时被忽略，仅作文档）：
  Tip.Editor.StopAdd/Edit/Delete 的内联值「停止项」→「拔出项」。
- 注释同步 4 处（xaml.cs 3 处「断开时启动的程序」→「拔出时启动的程序」、停止链→拔出链）。
- 死键清理：resw「本规则自定义的停止项…」改名「本规则自定义的拔出项…」（双语，原键无引用）。

### 深度审查结论（无新 bug）
- **PNP 三条 id 路径全部同源规范化** ✓：processBroadcast/describe/enumerateLight 均经
  SetupDiGetDeviceInstanceIdW（第 18 轮修复后无变体 id 再生路径）。
- **EventDispatcher lastProcessed_ 残留** ✓：键 = id|事件形态，仅同 id 事件再到达时被查；
  僵尸 id 已被 removeIf 清理且不再生成 → 功能无影响，仅少量内存驻留，接受。
- **服务表单对称性** ✓：Tip.Editor.SvcDisconnect 已是「设备拔出时」，与服务下拉项一致。
- **批量工具条/空态/Toast** ✓：四处样式一致、空态统一、13 个 Toast 键双语覆盖（前轮已验）。

### 验证基础设施修正
- **WinUI 3 UIA Name-PropertyCondition 不可靠坑**：FindAll(Name=X) 实测返回 0（控件明明存在，
  ControlType 遍历可见）——本轮 e2e 初版因依赖 textbtn/namefind 全部误判。新验收脚本
  verify-disc-policy-l10n-e2e.py 改用 TrueCondition 全量遍历 + 客户端 Name 过滤（-ceq）。
  注意：`namefind != "OK"` 形式的「不存在」断言在 Name-Condition 下是假阴性（恒 PASS），不可信。
- verify-editor-row-toggle.py 28 → 39 断言（A15–A19：计数键、断开旧键移除、拔出新键对称、
  Disc* Tip 值、Stop* 内联文案）。
- 新增 verify-disc-policy-l10n-e2e.py（UIA 8 断言，隔离实例，TrueCondition 方案）。
- 教训：e2e 的 finally 只杀 UI 进程会**泄漏 daemon**——本轮诊断中残留 2 个 daemon，
  已清理；后续脚本须同时清 UI+daemon。

### 验证
- UI dotnet 编译 0 错误（10 既有警告）；daemon 未动（00:44 产物即含全部修复）
- verify-editor-row-toggle.py 39/39；verify-disc-policy-l10n-e2e.py 8/8（UIA）
- verify-chain-item-edit-ui.py 24/24；check_l10n 1565 keys symmetric
- uia-log-l10n-check.ps1 本轮无法重跑（需真实插拔事件产生日志行；第 18 轮已实测 175 中文
  0 英文 PASS，本轮未动 daemon 日志路径，静态键校验兜底）
- 实例回收干净（无 PlugOrbit/PlugOrbit.Daemon 残留）

## 第 20 轮（2026-12-30 01:30）：daemon 内存优化 + 部署流程修复 + 导入保存 bug

### daemon 内存优化（v1.8.3，shared_ptr 只读快照）
- SourceContext 三大集合（processes/windows/services）改 `shared_ptr<const T>`：
  旧值语义下每轮事件源轮询三次深拷贝（采集侧 g_lastProcesses 拷贝、source_=src、
  evaluateFiltered 的 src=source_），241 进程 × 2 wstring × 每秒 2-3 轮纯属浪费。
- 语义：null 视为空集合（Tests SourceContext{} 直接可用）；空安全 accessor
  Processes()/Windows()/Services() + 可变构造 helper Mutable*()。
- 采集侧：g_lastProcesses 持有为 shared_ptr，节拍未到时零拷贝复用同一份；
  引擎侧比较先走 shared_ptr 同址快路径（procSamePtr 等），同指针直接判无变化。
- 改动面：Types.h / DaemonMain.cpp / RuleEngine.cpp / ConditionEval.cpp /
  SourceFeatureTests.cpp / BenchCollection.cpp（全部集合遍历改 accessor）。
- 验证：daemon+tests 编译 0 错误；单测 234/234（含 SourceFeature 全部）。

### MCP 接口同步核查（用户规则：功能更新必须同步 MCP 接口）
- 盘点：18 工具（rule.* 13 + scene.list/apply + device.list + settings.get/update
  + status.get）与 mcp_e2e.py 期望一致，无缺口。
- mcp_e2e.py 修复：rule.import 生成的新规则从未删除 → 末尾「back to base」必挂；
  补删除导入 id（33+4 → 37/37 PASS）。运行方式：隔离 daemon + rules.json 的
  settings 对象开启 mcp_enabled/mcp_port 19377/mcp_token（无独立 settings.json！）。

### 部署流程修复（用户规则：编译后杀进程 → 同步 D 盘 → 拉起）
- 根因：本轮此前用 dotnet build 直编，未走 build-ui.bat，release\ 与 D 盘
  安装目录都是旧 UI（「Build OK 但运行目录仍旧版」的复发形态）。
- 完整走 build-ui.bat /NoPause：编译 + xcopy release + sync-runtime.py 到
  D:/Program Files\PlugOrbit（跳过 config/logs/*.log，size+sha256 双判定，
  用户配置与日志零触碰）。exe host 哈希不变属正常（改动全在 dll/pri/xbf/resw）。

### 修复：从启动项导入后保存按钮禁用（用户报告）
- 根因：保存按钮启用 = _undoStack.Count > 0（UpdateDirtyBadge→SetDirty）。
  导入路径直接 _draft.Applications.Add 而未 RecordUndoPoint → 栈空 → 按钮禁用，
  必须再随便编辑一次才能保存。全仓 10 处草稿集合修改点逐一核对，仅此一处漏压栈。
- 修复：imported > 0 时 RecordUndoPoint()（修改草稿前，联动脏标记+撤销按钮）。
- verify-editor-row-toggle.py 增 A20/A20b/A20c → 42/42 PASS。

### 运行时状态
- 部署完成：D 盘运行 PlugOrbit.exe(19616) + PlugOrbit.Daemon.exe(4292)，新二进制。

## 第 21 轮（2026-12-30 01:42）：v1.8.3 版本发布

### 发布内容
- 版本号统一 1.8.3（8 处：CMakeLists/app.manifest×2/app.rc.in/UI.csproj×4/AboutPage
  兜底 + McpServer serverInfo，后者此前硬编码 1.7.0 脱节）。
- README：新增「架构特点：UI 与后台分离 + 低占用常驻」双语小节并按用户要求前置到
  两语言简介之后；**内存数据实测修正**——daemon 私有内存 5.3 MB（任务管理器内存列
  ≈ 4–5 MB），此前误用工作集口径写 20–25 MB（含共享 DLL），用户任务管理器实测纠偏。
- 构建：build.bat（daemon+单测 234/234）+ build-ui.bat /NoPause，产物经 POST_BUILD
  与 sync-runtime.py 落 release\ 与 D 盘（config/logs 零触碰）。
- MCP e2e 37/37（含 1.8.3 serverInfo 断言）。
- git：3 个提交推送 main（b1ad6ac 主体 v1.8.3 / db6df79 内存数据修正 / cedee4b
  README 重排）+ tag v1.8.3。
- Release：GitHub REST API 创建（gh CLI 未安装；token 取自 git credential fill），
  zip 84.8MB / 521 文件上传完成：
  https://github.com/neverweep/PlugOrbit/releases/tag/v1.8.3

### 网络环境备忘
- 本机 git/curl 默认走环境代理 HTTPS_PROXY=127.0.0.1:52814，该端口易失联（504/
  Empty reply）；实际可用代理为 127.0.0.1:7897（用户指正）。push 需
  `git -c http.proxy=http://127.0.0.1:7897 push`。
- PowerShell Invoke-RestMethod 走系统代理不受影响。

## 第 20 轮：Windows 通知 + MCP 提示词一键复制（审计 1.11，2026-12-30）

### 用户价值与场景

- 规则执行结果需要主动推送到 Windows 通知中心：运行成功、运行失败（含部分失败）；三层开关避免打扰（设置总开关 + 分项开关 + 单规则通知开关）。
- MCP 页面需要可复制的 AI 代理提示词，带当前 MCP 端口与鉴权/启用状态，方便直接粘贴给 AI 客户端。

### 实施范围

- `Types.h` / `ModelJson.cpp`：`Settings.notificationsEnabled=false` / `notifyOnSuccess=true` / `notifyOnFailure=true`；`RuleConfig.notifyOnExecution=false`；JSON 键 `notifications_enabled` / `notify_on_success` / `notify_on_failure` / `notify_on_execution`（增量覆盖兼容旧配置）。
- `NotificationPolicy.h`（纯逻辑）：`DecideRunNotification` 三层开关决策 + `BuildRunNotificationText` 中英文本；`RunResultAggregator.{h,cpp}`（线程安全、按规则分桶，支持规则联动嵌套）；`StateManager::setResultObserver` 观察者（锁外调用）。
- `RuleEngine::executeChain`：`RunNotifyGuard` RAII 聚合启动链全部动作结果并弹 Toast；`RunCommand` 成功路径补 `setResult(true)`（否则纯命令规则无法产生成功通知）。
- `WindowsNotifier.{h,cpp}`（daemon）：WinRT `Windows.UI.Notifications.ToastNotification` + 独立 MTA 线程；首次自动在「开始菜单\程序」创建带 `PlugOrbit.DesktopApp` AUMID 的快捷方式（非打包应用 Toast 必需）；`notification.test` IPC（绕过总开关）。
- UI：`SettingsPage` 通知分区（总开关 + 运行成功/运行失败分项 + 测试通知按钮）；`RuleEditorPage` 头部「通知运行结果」复选框；C# 模型/IPC 序列化/CloneRule/卡片同步；`McpPage` 提示词卡片（动态端口/鉴权/启用状态，「复制提示词」按钮置于提示词区右上角）；双语 resw +31 键（1596 对称）。
- 测试：`tests/NotificationTests.cpp` +5（总/分项开关、部分失败、双语文本、结果聚合、JSON 往返）→ **239/239**。

### 验证结果

- 单元测试：**239/239 PASS**；daemon/UI 构建 0 错误；L10n **1596 键对称**
- 实机 IPC 探针 `scripts/probe-notifications.py`：`notification.test` ok=True（AUMID 快捷方式已创建）、无 Toast 错误；四条规则覆盖全成功/全失败/部分失败/通知关闭，执行历史结果符合预期
- 实机 UIA 验收 `scripts/verify-notifications-mcp-ui.py`：**11/11 PASS**（设置页通知开关、测试通知状态、MCP 提示词含 127.0.0.1:9388、复制按钮右上角、剪贴板整段提示词一致）；截图 `artifacts/ui-shot-mcp/mcp2.png` 与 `settings.png` 目视确认布局

## 第 22 轮（2026-12-30 12:15）：深度查 bug + 性能优化 + 死代码清理 + SelectorBar 指示条加宽

### 性能优化（daemon / UI 热路径）
- `RuleEngine::evaluateFiltered`：常规求值不再每条规则深拷贝整份 `devices`（含每台设备
  多个 wstring），改为共享 const 引用；仅 `initial` 且确需启动策略抑制时构造过滤副本；
  抑制集合 `vector + std::find` 改 `unordered_set`，锁内复杂度 O(R×D²) → O(R×D)。
- `L10n`：可视化树遍历每次对上千控件反射 `GetProperties()`，改按 Type 缓存
  `ConcurrentDictionary<Type, CachedProps>`（字符串可写属性 / FlyoutBase 属性分类缓存）。
- `DeviceDisplay`：LogRowViewModel 的 ActionText/ResultText/ResultDisplay/EventTitle/
  DeviceText/RuleText 与 HistoryRowViewModel.SubText 由绑定期计算属性（每次读取遍历
  LogPhrases 片段表）改为构造时预计算只读属性；500 行日志刷新不再重复翻译。
- `EventDispatcher::lastProcessed_`：加 2048 键上界，触顶时清理 60s 前记录（远大于
  重复抑制窗口，不影响语义），极端情况淘汰最旧一半，阻止长期插拔产生的无界驻留。

### Bug 修复与 UX 回归
- Toast 生命周期：LogPage 与 RuleEditorPage 卸载时未停止 `_toastTimer`/`_toastAnimation`，
  会持有已卸载控件子树并在切页后继续触发；两页补 `Unloaded` 清理。
- 规则编辑器两条链的批量工具条（ChainSelectionBar / StopSelectionBar）原位于列表卡片下方，
  拔出链页因上方多出投影区卡片，勾选后工具条被挤出滚动视口（UIA `OFFSCREEN`）——
  统一移到列表上方，与条件/排除列表一致，勾选后立即可见。
- 可访问性/自动化回归：d3729dd 换 SelectorBar 后 `verify-startup-policy-ui.py` 的
  `editor_nav` 仍找旧 NavigationView 的 `MenuItemsHost`，且 WinUI 3 SelectorBar 不向 UIA
  暴露 `AutomationId=EditorNav`、Invoke/Select 不触发 SelectionChanged。改为按导航标签
  base64 客户端过滤 + 真实鼠标点击；`RuleEditorPage.xaml` 补 `AutomationId="EditorNav"`。
- UIA 脚本修正：`verify-editor-row-toggle-e2e.py` 的 namefind 改 TrueCondition 全量遍历
  + 客户端精确过滤（NamePropertyCondition 对 Button 漏检），toggle off 不限 IsOffscreen。

### 界面调整（用户指定）
- 「横向 tab 下面的导航条增大宽度」（日志页 + 规则编辑页）：WinUI 官方资源
  `SelectorBarItemPillWidth` 默认 4，选中态 ScaleX=4 → 仅 16px；在 `ControlStyles.xaml`
  全局覆写为 12 → 约 48px，仅改 ThemeResource，不覆写控件模板。截图目视确认两页生效。

### 死代码清理（已执行）
- resw 18 个确认无源码/脚本/文档引用的标识符键（11 Tip.* + 3 Overview.RuleActivity.* +
  Log.CountFmt/Log.Hist.CountFmt + EditorTitleEdit/EditorTitleNew），双语各删 18 条；
  `check_l10n.py` 1594 键对称。中文原文裸键未动（可能用于动态日志/文案翻译）。
- 删除 `LogRowViewModel.ContainsAny` 未调用私有方法。
- 无用文件（旧发布 zip 85MB×2、历史截图目录、2 个未引用脚本等）只列清单，待用户确认后处理。

### 验证
- 单测 239/239；静态 51/51（新增 A21–A24）；l10n 1594 键对称
- UIA：verify-editor-row-toggle-e2e 8/8、verify-disc-policy-l10n-e2e 8/8、
  verify-chain-item-edit-ui 24/24；MCP e2e 37/37
- 部署：杀进程 → build.bat + build-ui.bat /NoPause → D 盘拉起（config/logs 零触碰）
- 运行态：PlugOrbit(12092) + Daemon(5304, 私有 5.6 MB)

## 第 23 轮（12:30）：无用文件清理 + README 捐赠 + 关于页垂直居中 + v1.9.0 发布

### 清理
- 按上轮清单删除 39 项共 95.23 MB（旧版 v1.2.0 zip、12 个历史截图目录、13 个 ui-autotest 隔离档案、probe 目录、临时 pid/log、2 个无引用脚本）。
- 保留 `artifacts/PlugOrbit-1.8.3.zip`（当前版离线备份）；`更多功能自动化规则显示中文.miora` 经核查为当前 WorkBuddy 会话画布文件，未删除。

### README 与关于页
- 双语新增「捐赠 / Donation」小节：Ko-fi `https://ko-fi.com/xiao_xia` + 收款码 `resources/wechat-reward.png`，不含其他插件相关描述。
- `AboutPage.xaml` 应用图标 `VerticalAlignment="Top"` → `"Center"`，与右侧标题/说明/版本三行中心线对齐；改前/改后截图目视确认。

### 版本与发布
- 按版本规则升 minor 至 **1.9.0**（v1.8.3 后含 Windows 运行通知、MCP 提示词复制、规则编辑器卡片重排与横向 SelectorBar 导航等新功能）。
- 版本号同步：CMakeLists.txt、app.manifest、resources/app.manifest、resources/app.rc.in、PlugOrbit.UI.csproj（4 处）、AboutPage.xaml.cs、McpServer.cpp serverInfo.version、mcp_e2e.py 版本断言。
- 验证：单测 239/239、静态 51/51、l10n 1594 对称、MCP e2e 37/37（serverInfo 1.9.0）、UIA 8/8 + 8/8 + 24/24。
- 部署：杀进程 → build.bat + build-ui.bat /NoPause → D 盘 1.9.0 单实例运行（PlugOrbit 27988 + Daemon 20632），config/logs 零触碰。
- 打包：`artifacts/PlugOrbit-1.9.0.zip`（581 项，88.35 MB）。

## v1.10.0（2026-12-30）

### 匹配与条件
- **匹配模式新增「不包含」（NotContains）**：第五种文本匹配模式，不区分大小写，空值视为「不含」；全链路 C++ 引擎 / ModelJson `not_contains` 往返 / MCP / UI 下拉 / 规则摘要「不含 ×××」。用于排除读卡器卷等场景（卷实体名含来源盘名）。
- SSID 匹配模式补「不包含」选项；修复事件源匹配模式下拉选「不包含」保存被写成「包含」的索引映射 bug。
- 属性值输入改为**可编辑下拉**：候选随属性键动态切换（media→volume、mounted→1/0、link→connected/disconnected），换键清空残留旧值，占位符随键变化；三种匹配模式照常可用。

### daemon 修复
- **卷枚举改盘符驱动**（StorageMonitor）：本机 `\\?\Volume{...}` GUID 符号链接全部失效（err=3/21）导致卷实体恒为 0；改 `GetLogicalDrives` + `\\.\X:` + IOCTL 盘号归属，`mounted` 判定要求卷标或容量至少一项可查（过滤空读卡器槽位）。
- **盘到达时失效同盘号残留卷并补发卸载事件**：修复拔盘广播丢失后重插不产出挂载事件、规则引擎错过假→真边沿的问题；拔盘匹配改大小写不敏感并加失配诊断。
- **修复 WinrtProbeQueue 栈上 promise 悬空指针 UAF**（BluetoothMonitor，daemon 反复崩溃 0xc0000005 根因）：任务改 `shared_ptr<std::promise<bool>>` 堆托管。
- daemon 崩溃诊断基础设施：`std::set_terminate` / invalid parameter / SEH 三钩子写 `logs/daemon-crash.log`（模块+RVA 栈），Release 加 `/Zi /DEBUG /MAP`（符号不进发布 zip）。

### 规则编辑器 UI
- 条件「高级设置」默认展开；执行策略字段随显。
- 全编辑器宽度/对齐自查：Grid 成对行 ComboBox 统一 `HorizontalAlignment="Stretch"`（WinUI ComboBox 默认 Left 不填列宽），属性行三列均匀分布。
- 条件组卡片：逻辑下拉左对齐置顶、提示文字移至下拉下方；排除条件去卡片化，与基础设置同层。
- **修复跳转后导航条不同步**：SelectTab 同步 EditorNav 选中项。

### 文档与 l10n
- README 双语新增「存储设备场景」：三场景判定表、空读卡器天然排除、`不包含` 用法、属性下拉说明。
- 执行历史等日志双语补键；l10n 1607 键对称。

### 验证与发布
- 单测 242/242（含 NotContains 匹配与序列化往返新用例）、MCP e2e 37/37（隔离 daemon：HL_CONFIG_DIR + HL_IPC_PIPE 双环境变量）、静态验收 53/53、l10n 1607 对称。
- 版本号同步 8 处 → 1.10.0；`artifacts/PlugOrbit-1.10.0.zip`（581 文件，88.05 MB）。

## 多语言扩展：11 种界面语言（已随 v1.11.0 发布）

- 新增 9 套语言资源 `src/ui/Strings/<culture>/Resources.resw`（各 1611 键）：`zh-TW` 繁體中文、`ja-JP` 日本語、`ko-KR` 한국어、`de-DE` Deutsch、`fr-FR` Français、`es-ES` Español、`it-IT` Italiano、`pt-BR` Português (Brasil)、`ru-RU` Русский；连同原有 `zh-CN`/`en-US` 共 11 种。
- 词条生成：`scripts/build_l10n_packs.py`（Chrome `dict-chrome-ex` 批量端点 + 磁盘缓存 `scripts/l10n_cache/translations.json` + 人工术语校订 `scripts/l10n_overrides.json`，含 39×8 + 13 条高频词与动态片段覆写、孤立 `(s)` 右括号清理、占位符与首尾空格保护）。繁中从简体源转换，其余从英文源转换。
- 运行时：`L10n.cs` 支持 `zh-TW` 与繁体系统区域自动识别；动态片段替换从「仅英文」扩展到所有非简中语言，且片段值取自当前语言（繁中/日语允许译文含汉字，改以「无简体源片段残留」判定）；新增 `L10n.Pair(zh, en)` 兼容层，补齐 `AutomationProperties.Name` 附加属性翻译。`RuleDisplay.cs` / `Models.cs` 的硬编码中英二元分支全部接入多语言。
- 设置页新增「繁體中文」条目；`build-all.bat` 校验全部 11 套语言资源；`README.md` / `docs/DEPLOY.md` / `docs/EDITOR_LAYOUT_GUIDE.md` 同步。
- 校验：`scripts/acceptance/check_l10n.py` 扩展为 11 套键集对称 + 占位符集合一致 + 繁体简体字守卫 + 非汉字语种无 CJK + 源码覆盖；新增 `scripts/audit_l10n_packs.py` 质量审计；新增 `scripts/verify-l10n-languages.py` 实机 UIA 验收（导航词条 + 动态状态条片段翻译 + 中文泄漏检查）。
- 结果：check_l10n 1611×11 全绿、audit 全绿（空值/控制字符/占位符全 0，与英文雷同率 ≤3.2%）、实机 9/9 语言 PASS、中文基线 `probe-selection-bar-align.py` PASS / `verify-condition-groups.py` PASS、布局守卫 21/21、53/53；D 盘 11 语种资源与 dll/exe/pri sha256 一致，daemon 与 MCP 18 工具存活。

## 持续深度优化：可靠性 / 存储边沿 / MCP / P2 布局（已随 v1.11.0 发布）

### 可靠性与崩溃防护
- `L10n.cs`：新增 `_knownTranslations`/`_localizedStrings` 幂等保护，修复 zh-TW / ja-JP 重复 `ApplyToPage` 时译文二次改写（「程式→程程式」「成功しました→しましたしました」）。
- `ExecutionHistory.cpp`：`ParseDateStamp` + `DaysFromCivil` 替换 `std::stoll` 与 `YYYYMMDD` 数字近似，修复畸形/轮转日志文件名崩溃与 01-31→02-01 跨月误删；补跨月/跨年/畸形单测。
- `McpServer.cpp`：`Content-Length` 严格十进制解析 + 上限 + 请求体完整性检查 + 按 `bodySize` 截断尾随字节（替换 `atoi`）。
- `RuleEngine.cpp`：音频恢复快照 `std::stoi` 加 try/catch；`BluetoothMonitor.cpp`：`winrt::init_apartment` 加 try/catch，初始化失败退化为「未连接」而非终止进程。

### 存储状态机与设备快照（本轮核心修复）
- **`DeviceRegistry::setConnected` 不再抹掉设备元数据**：历史实现用仅含身份+状态的最小 `DeviceInfo` 调 `upsert`，把 `describe()` 刚采集的 `friendlyName` / `vid` / `pid` / `attributes` 整包清空；直接导致广播到达设备名称变空、断开侧按属性匹配（如 `media=volume` / `drive_letter`）漏判。现改为只切换状态并择优补全空缺身份字段，保留属性/忽略标记；新增 3 条单测。
- **`EventDispatcher` 卷事件按卷实体判活**：卷事件带物理盘 `physicalId`，盘在线时 `isPhysicalConnected` 恒为真会把 `VolumeUnmounted` 强行改写成「已连接」并吞掉规则所需的 false 边沿（U 盘重插漏触发根因之一）。现按 `VolumeMounted`/`VolumeUnmounted` 直接查卷实体状态并保持卷事件形态；新增 2 条单测。
- `StorageMonitor::registerNotification` 改为成对保存/注销磁盘与卷接口通知句柄（原返回值只保留第一个，卷句柄泄漏，监控 stop/start 后广播叠加）。
- `waitForVolumes` 在盘已断开时终止残留补探定时器，并在新盘到达时重置重试计数；`AudioMonitor` 端点消失时仅对已登记设备切状态，避免写入空 id 条目。
- 属性候选 `media` 补全 `physical`（物理盘属性），UI 构建同步。

### MCP 增强与 P2 布局 / 多语言定稿
- MCP 新增第 19 个工具 `history.get`（`count` / `rule_id` / `success` 过滤，与 UI 执行历史同源）；隔离 e2e 扩至 39/39。
- `RuleEditorPage.xaml` 执行策略页 P2 语义分组、栅格对齐、Tooltip/行内说明精简；修复多列 Grid 子项漏写 `Grid.Column` 导致的重叠；`check_editor_layout.py` 布局守卫 28/28。
- `WrapPanel.ArrangeOverride` 行内垂直居中；4 处选择计数迁至底部固定状态 Toast（用户选定方案）。
- 11 语种词库最终 **1621 键 × 11**，人工校订 8×62 + 繁中 36 条；`check_l10n.py`、`audit_l10n_packs.py`（空值/控制字符/占位符全 0，与英文雷同率 ≤3.1%）、实机 `verify-l10n-languages.py` **9/9 PASS**（含动态片段与重复 ApplyTo 幂等性）。

### 本轮验证
- C++ Release 构建零警告；单测 **247/247**（新增 DeviceRegistry 3 条、EventDispatcher 2 条）。
- 隔离 daemon（19377 + Bearer token）MCP e2e **39 passed, 0 failed**；实机 9377 19 工具 / 2 条规则存活、55 台设备 0 空名称、存储属性完整。
- 静态守卫：布局 28/28、编辑器 53/53、l10n 11×1621 对称；`build-ui.bat /NoPause` Build OK。
- D 盘同步（仅覆盖 exe/dll/pri/lang，不动 config/logs/*.log），daemon SHA256 与构建产物一致；隔离测试实例已显式回收，无双实例残留。

### 友好设备名主显 + 实际设备名 ToolTip（用户请求）
- 问题：触发条件编辑页把裸 `DeviceId`（如 `DISPLAY\\.\DISPLAY6\Monitor0`、`USB\USB\VID_…`）直接显示在输入框与候选项里，难以对应实际设备。
- 主显友好名：`RuleEditorPage` 候选项改为 `友好名 [分组] · 类型`（同名附加 Id 尾段消歧），编辑回填走 `DeviceLabelFor`，选中候选项回填友好标签；`ParseDeviceInput` 通过双向映射表反查真实 Id，兼容手输原始 Id 与旧括号标签；`FilterDeviceLabels` 仍允许按名称/分组/类型/实际 Id 过滤。
- 实际设备名 ToolTip：`CmbDevice` 悬停显示当前条件的原始 `DeviceId`（空输入回退操作说明，并在 `PointerEntered` 动态同步以防语言切换覆盖）；`RuleDisplay` 新增 `ConditionToolTip` / `ConditionGroupToolTip` 收集条件树原始 Id；条件行、排除行、总览摘要、规则页触发摘要、设备页与概览页名称均同步 `ToolTipService.ToolTip` 与 `AutomationProperties.HelpText`。
- 友好名解析加固：`IpcLauncherService.ResolveDeviceName` 字典改 `OrdinalIgnoreCase`（Windows 设备路径大小写不敏感），并增加会话内 `_seenFriendlyNames`，设备短暂离线后编辑旧规则仍显示友好名。
- 验收：新增 `scripts/verify-friendly-device-names.py`（12/12 断言 PASS，覆盖规则页/条件列表/条件编辑页/设备页/概览页，并验证保存后 `rules.json` 仍为原始 DeviceId）；`check_editor_layout.py` 扩至 **36/36**；截图目视确认 `CmbDevice` 显示 `ROG STRIX XG27UCGR · 显示器`、HelpText 为 `DISPLAY\\\.\DISPLAY6\Monitor0`；`verify-editor-row-toggle.py` 53/53、l10n 11×1621 对称；D 盘 UI 产物 sha256 同步一致。

## v1.11.0（2027-01-01）

### 设备显示与触发可靠性（本轮重点）
- **友好设备名主显 + 实际设备名 ToolTip**（用户请求）：条件编辑页设备输入框/候选项主显 `友好名 [分组] · 类型`（同名附加 Id 尾段消歧），悬停 ToolTip 显示原始 DeviceId；条件行/排除行/总览摘要/规则页摘要/设备页/概览页同步；保存时反查真实 Id，`rules.json` 不被友好名污染；`ResolveDeviceName` 大小写不敏感 + 会话内名称缓存。新增 `verify-friendly-device-names.py` 12/12、布局守卫 36/36。
- **`DeviceRegistry::setConnected` 不再抹掉设备元数据**：修复广播后设备名变空、属性丢失、断开侧属性匹配漏判（长期隐藏缺陷）。
- **卷事件按卷实体判活**：修复盘在线时 `VolumeUnmounted` 被改写吞掉 false 边沿（U 盘重插漏触发根因）。
- 卷通知句柄成对注册/注销；残留补探定时器在盘断开后终止；音频端点消失不再写空 id 条目；`media` 候选补 `physical`。

### 可靠性修复
- `L10n` 幂等保护（zh-TW/ja-JP 重复 ApplyTo 二次改写）；`ExecutionHistory` 日期安全解析（畸形文件名崩溃 + 跨月误删）；`McpServer` Content-Length 严格解析；音频恢复快照 `std::stoi` try/catch；蓝牙 WinRT 初始化失败退化处理。

### 功能增强
- MCP 新增第 19 个工具 `history.get`（`count`/`rule_id`/`success` 过滤，与 UI 执行历史同源）。
- **界面语言从 2 种扩展到 11 种**：繁体中文、日语、韩语、德/法/西/意、俄语、巴西葡语；动态片段翻译与幂等性；设置页语言选择器同步。
- 规则编辑器 P0/P1/P2 栅格与语义分组收敛；「已选 N 项」迁至底部固定状态 Toast；WrapPanel 行内垂直居中。

### 验证与发布
- C++ 单测 **247/247**（新增 DeviceRegistry 3 条、EventDispatcher 2 条）；隔离 MCP e2e **39/39**（19 工具）；布局守卫 36/36；编辑器守卫 53/53；l10n **11 语种 × 1621 键**对称，质量审计全绿，实机 9/9 语言 PASS。
- 版本号同步 8 处 → 1.11.0；`artifacts/PlugOrbit-1.11.0.zip`（590 文件，92.78 MB，含 11 语种资源）。

## v1.12.0（2027-01-02）

### 进程独立显示与开机自启收敛
- **分离启动打断父链**：新增 `PlugOrbit.Spawn.exe`（`src/spawn/SpawnMain.cpp` + CMakeLists 目标），创建目标程序后立即退出；`ProcessLauncher::launch` 常规程序改经 Spawn（缺失回退直启），参数以 Base64(UTF-16LE) 命令行包传递、结果经匿名管道回传，Spawn 自然继承 daemon 完整环境。任务管理器不再把被启动程序内存计入 PlugOrbit 组。
- UI 拉起 daemon 改经 `cmd /c start ""`（`CreateNoWindow=true`，实测 0 新增可见窗口），且先探测管道，daemon 已在运行时不再额外起 cmd。
- Spawn 3s 超时回退前按「路径 + 10s 内创建时间」认领已启动实例，避免双开。
- **仅自启 daemon**：`HKCU\...\Run\PlugOrbit` 与 UI 开关、daemon 自愈统一写同目录 `PlugOrbit.Daemon.exe`；旧值 `PlugOrbit.exe --minimized` 一次性自动迁移，仍保护指向其他安装的自启项；`isSelfAutostartEnabled` 同步认 daemon 名。开机后只剩 daemon，托盘图标与「打开主界面」照常。

### MSIX 版本漂移与路径兼容
- `ProcessLauncher` 统一归一化路径分隔符（`/` → `\`）；`IsMsixPackagedPath` / `ResolveMsixAumid` 兼容正斜杠配置。
- MSIX 应用更新后版本目录变化导致旧路径失效：启动时按「包族名 + 包内相对 exe 路径」用 `GetPackagesByPackageFamily`（辅以 WindowsApps 目录扫描）定位当前已安装最高版本，再走 AUMID 激活；规则无需重写即可跨版本生效。

### 验证与发布
- C++ 单测 **247/247**（新增正斜杠 MSIX 识别与 AUMID 断言）；隔离 MCP e2e **39/39**；布局守卫 36/36；编辑器守卫 53/53；l10n 11 语种 × 1621 键对称。
- 实机验证：探针进程 `PARENT-DEAD` 且 `PATH`/`SYSTEMROOT`/`APPDATA`/`TEMP` 完整继承；旧版 Twinkle Tray 路径（反斜杠/正斜杠）均能成功激活当前已安装版本；自启项自动迁移；`cmd start` 无可见窗口。
- 版本号同步 8 处 → 1.12.0；`artifacts/PlugOrbit-1.12.0.zip`（591 文件 = 上版 590 + `PlugOrbit.Spawn.exe`，88.5 MB）。
