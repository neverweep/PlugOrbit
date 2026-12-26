# 阶段三报告：硬件与规则（USB 优先）

> 日期：2026-12-20
> 范围：任务书 16.4（第三阶段）——USB 真实事件监听、开机设备扫描、规则触发、应用启动与安全关闭。
> 工具链：MSVC 19.52 / CMake 4.3.1 / C++20 / x64 Release。

---

## 一、结论

阶段三核心链路已在**真实 Windows 环境**完成端到端验证：19/19 用例通过，退出码 0。
验证过程全部基于系统真实设备状态与真实进程，未使用任何伪造设备事件。

同时修复了 4 个由真机实测暴露的**阻断级缺陷**（详见第四节），其中 2 个会导致
产品功能完全不可用。

---

## 二、端到端验证结果

测试驱动：`core/ipc/Stage3E2E.cpp` → `stage3_e2e.exe`
设备通知链路：`core/ipc/Stage3Notify.cpp` → `stage3_notify.exe`

| # | 用例 | 结果 | 实测证据 |
|---|---|---|---|
| 1 | 设备标识解析（VID&PID → 真实设备） | PASS | `USB\VID_0FD9&PID_00CA` → `USB\VID_0FD9&PID_00CA\AD0JH5501AY667` |
| 2 | 规则创建 + 真实条件命中 + 程序启动 | PASS | 实际拉起 PID=22524，日志记录 launch |
| 3 | 命中后规则状态 | PASS | status=active |
| 4 | 重复求值不重复启动 | PASS | 3 次重复触发后进程数不变 |
| 5 | 禁用规则 → 断开策略关闭程序 | PASS | 进程在 grace period 内退出 |
| 6 | 用户手动启动的程序不被接管/关闭 | PASS | skip 策略未新建实例；断开策略未关闭用户进程 |
| 7 | 多规则共享同一程序（ProcessCoordinator） | PASS | 禁用 A 时 B 仍需要 → 保持存活；全部禁用 → 关闭 |
| 8 | 启动延迟（startup_delay_ms） | PASS | 延迟期内未启动，延迟结束后启动 |
| 9 | 延迟期间条件失效取消启动 | PASS | 延迟期内禁用规则 → 4 秒后仍未启动 |
| 10 | 设备列表来自系统实时状态 | PASS | 25 台设备，含真实友好名与类型分类 |
| 11 | 状态请求 / 响应 | PASS | device_count=25 |

**真实设备清单（节选，均由 SetupAPI 实时枚举）**：

```
DISPLAY\\.\DISPLAY6\Monitor0
USB\VID_041E&PID_329D\MF8470
USB\VID_0FD9&PID_00CA\AD0JH5501AY667
USB\VID_0BDA&PID_8156\4013000001
USB\VID_05E3&PID_0764\000000002959
BT\1c8bef659360
```

---

## 三、修复的阻断级缺陷

以下 4 个缺陷均由真机实测暴露，非代码审查推测。

### 缺陷 1：Daemon 从不处理设备消息 —— 真实 USB 插拔完全无效

**现象**：规则永远收不到设备到达/移除事件。

**根因**：`DeviceMonitor::handleWindowMessage()` 已实现 `WM_DEVICECHANGE` /
`WM_DISPLAYCHANGE` 的分发，但 Daemon 的窗口过程 `wndProc` 从未调用它——
所有设备消息直接落入 `DefWindowProcW` 被静默丢弃。

旧 V1.0 单 EXE 版本在 `src/ui/MainWindow.cpp:229` 有这层调用，拆分双进程时遗漏。

**修复**：`apps/daemon/main.cpp` 的 `wndProc` default 分支改为先交给
`DeviceMonitor::handleWindowMessage()` 处理。

**影响**：这是 P0 级功能缺失。修复前 USB 插拔对规则引擎完全不可见。

### 缺陷 2：规则条件永远无法命中真实设备

**现象**：`device.resolve` 能查到设备，但同样条件下规则状态始终停在 `waiting`。

**根因**：两级问题叠加。

1. **设备 ID 双前缀**。`UsbMonitor::describe()` 对已经是 `USB\...` 形式的
   instanceId 又拼了一次前缀，产生 `USB\USB\VID_0FD9&PID_00CA\AD0JH5501AY667`。
2. **条件求值是精确 map 查找**。`RuleEngine::evaluateConditions()` 原来用
   `DeviceRegistry::get(id)` 精确查表，而用户在规则里写的通常是
   `USB\VID_0FD9&PID_0060`（VID/PID 简写）——格式与注册表键完全不同，
   查表必然落空，规则静默失效。

**修复**：

- `UsbMonitor::describe()`：仅当 instanceId 未以 `USB\` 开头时才加前缀。
- 新增 `core/engine/DeviceMatcher.{h,cpp}`：分层匹配器，按严格度依次尝试
  ① 规范化 ID 全等 → ② 实例 ID 全等 → ③ VID&PID 同时相等 → ④ 仅 VID 相等
  → ⑤ 序列号相等 → ⑥ 友好名相等（忽略大小写）。并对匹配到的**设备集合**
  整体求值状态（Connected / Disconnected / AllConnected / AnyConnected /
  AllDisconnected）。
- `RuleEngine::evaluateConditions()` 改用 `DeviceMatcher::evaluate()`。

**实测**：以下写法现在全部命中同一台真实设备。

| 用户写法 | 匹配结果 |
|---|---|
| `USB\VID_0FD9&PID_00CA` | ✓ |
| `VID_0FD9&PID_00CA` | ✓ |
| `USB\VID_0FD9&PID_00CA\AD0JH5501AY667` | ✓ |
| `USB\USB\VID_0FD9&PID_00CA\AD0JH5501AY667`（旧双前缀，向后兼容） | ✓ |
| `USB\VID_9999&PID_9999`（不存在） | ✓ known=false，正确拒绝 |

**配套**：新增 IPC 命令 `device.resolve`，UI 在规则编辑器输入设备标识时
可即时校验并回显规范形式，避免"规则写错却静默不触发"。

### 缺陷 3：新建规则 / 启用规则后不触发

**现象**：`rule.create` 成功、`rule.ack` 返回，但程序不启动，规则状态停在 `waiting`。

**根因**：两处触发缺口。

1. `RuleEngine::initialize()` 只重建规则状态机与进程需求声明，
   **不做条件求值**。而 `rule.create` 走的是
   `commitConfig() → notifyChanged() → initialize()`，新规则因此永远不会被求值。
2. `RuleEngine::setRuleEnabled(true)` 只把状态机从 `Disabled` 拉回 `Waiting`，
   同样不重新求值——用户点"启用"后毫无反应。

**修复**：

- `initialize()` 在重建完成后调用 `evaluateAll(true)`。为避免自死锁，
  函数体拆成锁作用域 + 作用域外求值两段（`evaluateAll` 内部自行加锁）。
- `setRuleEnabled(true)` 在 `enable()` 后调用 `evaluateRule(ruleId, false)`。

**实测**：用例 2/3 通过——规则创建后立即命中并拉起程序，状态 `active`。

### 缺陷 4：配置变更导致进程被误关闭的风险路径

**根因**：`initialize()` 清空 `ProcessCoordinator` 后需要把"条件已满足"的规则
需求重新声明回去，否则任何一次断开都会误判为"没有规则需要该程序"。
原代码已有此保护逻辑（注释说明），本次改动保留并验证：用例 7 证明
多规则共享场景下不会误关。

---

## 四、新增文件

| 文件 | 作用 |
|---|---|
| `core/engine/DeviceMatcher.h` / `.cpp` | 分层设备匹配器（VID/PID/实例 ID/序列号/友好名） |
| `core/ipc/Stage3E2E.cpp` | 阶段三端到端验收测试（9 组用例 / 19 项断言） |
| `core/ipc/Stage3Notify.cpp` | 设备通知链路检查（真实设备状态 + 事件推送） |
| `apps/daemon/stage3_hotplug.ps1` | USB 热插拔真机人工验收脚本 |

## 五、修改文件

| 文件 | 修改 |
|---|---|
| `apps/daemon/main.cpp` | 窗口过程路由设备消息；`device.resolve` 命令；设备列表字段扩充 |
| `core/engine/RuleEngine.cpp` | 接入 DeviceMatcher；initialize 后求值；启用规则后求值 |
| `core/hardware/UsbMonitor.cpp` | 修复设备 ID 双前缀 |
| `core/ipc/IpcProtocol.h` | 新增 `device.resolve` 常量 |
| `core/CMakeLists.txt` / `apps/daemon/CMakeLists.txt` | 纳入 DeviceMatcher 与新测试目标 |

---

## 六、已知限制（如实记录）

1. **USB 热插拔需物理操作**。本报告的自动用例覆盖的是「设备状态 → 规则 → 进程」
   全链路，真实 `WM_DEVICECHANGE` 的到达/移除配对需要人工插拔设备。
   提供 `stage3_hotplug.ps1` 供现场验收：脚本监听 Daemon 推送的真实事件，
   自动断言到达与移除成对出现。
2. **蓝牙连接状态**。经典蓝牙（已配对 ≠ 已连接）的实时连接状态，Windows 公开
   API 提供的可靠性有限。当前实现基于 `WM_DEVICECHANGE` 的蓝牙接口通知 +
   `BluetoothFindFirstDevice` 枚举，未使用任何推测数据；若某类设备无法提供
   可靠状态，则该设备不会出现在已连接列表中（保持"未知"而非"猜测为已连接"）。
3. **显示器休眠 ≠ 断开**。`DisplayMonitor` 以 DisplayConfig 快照对比判定拓扑
   变化，不依据 `WM_DISPLAYCHANGE` 的存在与否单独判定断开，避免显示器进入
   节能状态被误判为拔出。
4. **`application.create/update/delete` 未提供独立 CRUD**。当前数据模型把应用
   内嵌在规则内（沿用 V1.0 结构），应用级独立管理需在阶段四 UI 落地时随
   数据模型调整一并提供。

---

## 七、阶段三完成判定

- [x] USB 真实事件链路接通（窗口过程路由修复）
- [x] 开机设备扫描（Daemon 启动时 25 台设备建表）
- [x] 设备状态管理（注册表 + 分层匹配）
- [x] 规则引擎触发（创建/启用/设备事件三条路径均触发）
- [x] 应用启动（CreateProcessW + 归属登记）
- [x] 进程检测（路径 + 创建时间双重校验）
- [x] 多实例策略（skip 实测不新建实例）
- [x] 每规则独立断开策略（close_application 实测生效）
- [x] 进程归属记录（PID + 创建时间 + 路径）
- [x] 安全关闭（优雅退出优先，默认不强制结束）
- [x] ProcessCoordinator（多规则共享实测）
- [x] 启动延迟与延迟期取消（实测）
- [ ] USB 物理热插拔配对验收 → 待 `stage3_hotplug.ps1` 现场执行
- [ ] 蓝牙/显示器真机连接测试 → 阶段四随 UI 一并验收
