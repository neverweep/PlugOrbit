# 性能测试报告（当前架构：C# WinUI 3 主程序 + C++ daemon）

> 架构变更说明：旧单 EXE 模板的「外部运行时 0 / 常驻 ≤20MB」指标已不适用。
> 本报告给出 C++ daemon 的实测基线与优化对照（2026-12-29，本机 Windows 11 x64）。
> UI 进程（.NET 10 + WinUI 3）内存/CPU 需在真机启动后单独测量（本次未测）。

## 0. 测量方法与可信度保障（第 6 轮 A 建立）

优化类结论最容易被「凭直觉改代码」和「机器负载漂移」污染，本轮定下三条规矩：

1. **同机同时刻对照**：用 `git worktree` 拉出未改动的基线副本（HEAD `ca6a9b3`），
   基线与新版用**同一套工具链、同一编译器驱动、同一份构建配置**编译，
   再**交错**运行采样（BASE→AFTER→BASE→AFTER），消除机器负载漂移。
2. **可复现的探针**：`scripts/probe-daemon-idle.py` 用隔离配置目录（`HL_CONFIG_DIR`）
   与唯一 `HL_IPC_PIPE` 启动 daemon，丢弃启动开销后采样 CPU / 工作集 / 私有内存 / 句柄 / 线程。
3. **micro-benchmark 定位成本**：`tests/BenchCollection.cpp`（目标 `PlugOrbitBench`）
   用 `steady_clock` 对真实热路径分段计时，回答「这一秒的开销到底花在哪」。

> 工具链说明：第 6 轮 A 性能对照实验所在机器 MSVC（VS2026）不可用，改用 MinGW
> （llvm-mingw 20261215，`g++` 驱动 → clang 23 后端）。产物依赖 `libc++.dll` / `libunwind.dll`，
> 运行时须把 `artifacts/toolchain/llvm-mingw/llvm-mingw-20261215-ucrt-x86_64/bin` 加入 PATH。
> 回到带 VS2026 的机器后，第 6 轮 B 已完成 MSVC 全量构建与 223/223 单测验证。

## 1. daemon 空闲资源占用：优化前 vs 优化后（实测）

### 1.1 场景 A —— 空配置（绝大多数用户的实际情况）

| 指标 | 基线（ca6a9b3） | 优化后 | 变化 |
|------|------|------|------|
| CPU 总量（30s 采样，第 1 轮） | 0.3906 s = **1.301%** 单核 | 0.1406 s = **0.468%** | **−64.0%** |
| CPU 总量（30s 采样，第 2 轮） | 0.4688 s = **1.560%** 单核 | 0.1406 s = **0.468%** | **−70.0%** |
| CPU 均值 | **1.431%** 单核 | **0.468%** 单核 | **−67.3%** |
| 其中 kernel | 0.2969 / 0.3750 s | 0.0781 / 0.1094 s | **−73.7%** |
| 其中 user | 0.0938 / 0.0938 s | 0.0625 / 0.0312 s | −33.3% |
| Working Set | 14.42 / 13.15 MB | 12.75 / 12.81 MB | −7% |
| Private Bytes | 3.61 / 3.60 MB | 3.07 / 3.12 MB | **−13.3%** |
| 句柄数 | 222 → 224 | 222 → 224 | 持平 |
| 线程数 | 5 → 7 | 5 → 7 | 持平 |

### 1.2 场景 B —— 含进程 / 窗口事件源条件（回归对照）

**这一组是用来证明「按需采集没有偷懒跳过」的。** 配置里放了一条进程条件规则
和一条窗口条件规则，此时进程快照与前台窗口查询**本来就该做**。

| 指标 | 基线（ca6a9b3） | 优化后 | 变化 |
|------|------|------|------|
| CPU 总量（25s 采样，第 1 轮） | 0.4375 s = **1.748%** | 0.3750 s = **1.498%** | −14.3% |
| CPU 总量（25s 采样，第 2 轮） | 0.4375 s = **1.748%** | 0.4375 s = **1.747%** | −0.1% |
| CPU 均值 | **1.748%** 单核 | **1.623%** 单核 | −7.2% |
| Working Set | 13.23 / 13.28 MB | 13.28 / 13.17 MB | 持平 |
| Private Bytes | 3.61 / 3.66 MB | 3.56 / 3.38 MB | −4.5% |

**读法**：场景 B 的 CPU 明显高于场景 A 的优化后（1.62% vs 0.47%），说明优化后的
daemon **在需要时依然完整采集**；场景 B 只比基线低 7%，说明省下的正是
「配置没要求的那部分采集」。

## 2. 这一秒的开销花在哪（micro-benchmark 分段）

`PlugOrbitBench 3 200`，本机约 246 个进程：

| 分段 | 实测 | 性质 |
|------|------|------|
| Toolhelp32 纯遍历（不逐进程 OpenProcess） | ~5.5–6.7 ms | 内核态，**不可避免** |
| Toolhelp32 + OpenProcess + QueryFullProcessImageName | ~9.0–11.1 ms | 逐进程取路径，贵的部分 |
| Toolhelp32 + OpenProcess + GetProcessTimes | ~6.3–7.4 ms | |
| 完整 `ProcessDetector::snapshot()` | ~7.5 ms（基线机况） | |
| 配置深拷贝（20 规则 × 3 条件 × 2 应用） | ~0.055–0.063 ms | 每次调用一次堆分配风暴 |
| 小写化 + SourceContext 构造 | 每进程 2 次堆分配 | |

**关键结论**：进程快照是采集层的绝对主项（其中 Toolhelp32 遍历本身约占 6 成，
且在内核态），而**配置深拷贝 + 小写化**是可以通过「窄快照」和「零分配匹配」消掉的。

## 3. 四项优化的逐项实测收益

| # | 优化 | 实测收益 | 依据 |
|---|------|------|------|
| 1 | **按需采集**（`src/engine/SourceNeeds.*`）：由配置推导「实际要采什么」，无进程条件就不做进程快照、无窗口条件就不查前台窗口、无服务条件就零 `QueryState` | 空配置下 **10.06 ms → 0.00 ms**（整段跳过）；实机 CPU **−67%** | `PlugOrbitBench [8]`、probe 场景 A |
| 2 | **窄快照**（`ConfigManager::settingsSnapshot()` / `deviceMetasSnapshot()` / `ruleNameById()`）：消除 EventDispatcher（每设备事件）、RuleEngine（每求值轮）、ExecutionHistory（每历史记录）、IpcDataHandlers 的全量配置深拷贝 | settings-only vs 全量深拷贝 **~4000–7500×**（0.00001 ms vs 0.055 ms） | `PlugOrbitBench [7]` |
| 3 | **`hasSourceRules_` 缓存**（`RuleEngine`）：消除每秒遍历全部规则条件树的 `std::function` 递归 | 叠加在 #2 之上；消掉每秒 N 次条件树遍历 | 代码路径 + 场景 B 的 user 态降幅 |
| 4 | **`ContainsI` 零分配**（`src/common/Utils.cpp`）：手写大小写不敏感子串扫描，替代 `ToLower(a).find(ToLower(b))` | **1.20×–1.90×**（74–76 条真实路径扫描） | `PlugOrbitBench [6]` |

> #4 的两个实现都内联在 bench 里（`ContainsIOld` / `ContainsINew`），
> 保证基线与新版 bench 测的是**同一段代码**，对比不受 Utils.cpp 版本影响。

## 4. 工具与复现方式

| 工具 | 位置 | 用途 |
|------|------|------|
| daemon 资源探针 | `scripts/probe-daemon-idle.py` | 空闲 CPU / WS / Private / 句柄 / 线程采样；`--config-dir` 可切换配置场景 |
| 采集层 benchmark | `tests/BenchCollection.cpp` → 目标 `PlugOrbitBench` | 分段计时，定位每秒开销落点 |
| 采集需求单测 | `tests/SourceNeedsTests.cpp` | 20 个用例：禁用规则、禁用条件、嵌套组、排除条件、服务名去重小写 |

```bash
# 构建（MinGW）
export PATH="artifacts/toolchain/cmake/cmake-4.5.2-windows-x86_64/bin:$PATH"
export PATH="artifacts/toolchain/llvm-mingw/llvm-mingw-20261215-ucrt-x86_64/bin:$PATH"
cmake --build build-mingw --target PlugOrbitTests PlugOrbitBench PlugOrbit.Daemon -j 4

# 单测（期望 212 passed / 0 failed）
./build-mingw/PlugOrbitTests.exe

# 资源探针
python scripts/probe-daemon-idle.py --seconds 30 --warmup 6 --label "AFTER"
python scripts/probe-daemon-idle.py --config-dir scripts/fixtures/probe-source-rules --seconds 25 --warmup 6 --label "AFTER-src"

# benchmark
./build-mingw/bin/PlugOrbitBench.exe 3 200
```

## 5. UI 进程（待真机测）

WinUI 3 主程序为 .NET 10 + WinUI 3 双进程架构，内存基线显著高于旧单 EXE 模板（.NET 运行时 + WinUI 框架加载）。测量项：
- 启动后空闲 10s 的 Working Set / Private Bytes / 线程数 / 句柄数；
- 启动耗时（冷启动 / 热启动）；
- 页面切换（7 页）的响应时延。

## 6. 待观察项（长期）

- 72 小时后台运行内存增长（内存泄漏检查）；
- 高频插拔压力下句柄是否及时释放（DeviceRegistry / Monitor 的差分轮询）；
- 执行历史 JSONL 落盘与日志轮转（大小上限 / 保留天数）；
- 进程数持续增长（>500）时 Toolhelp32 遍历耗时是否线性上升，必要时再评估增量采集方案。

## 7. 历史模板（已弃用，留档对照）

旧单 EXE 模板的指标（空闲 5–15MB / 常驻 ≤20MB / 外部运行时 0 / 线程 1–2）已在当前架构下失效：
旧模板的「外部运行时 0」在 .NET + WinUI 3 架构下不成立；「基础线程 1–2」在 daemon 多监听模块下为 12 线程。
本文件不作为当前验收标准，仅保留 daemon 实测基线供回归对照。

> 附：更早一轮（MSVC `build-vs` 产物、PowerShell `Get-Process` 采样）记录的基线为
> Working Set 20.9 MB / Private Bytes 4.9 MB / 线程 12 / 句柄 282 / 8s 空闲 CPU 0.45 s。
> 该组数据与本轮 MinGW 产物不可直接比较（编译器、采样方式、配置场景均不同），
> 仅作历史留档。
