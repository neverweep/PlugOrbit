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
