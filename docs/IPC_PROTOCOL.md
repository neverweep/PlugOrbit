# PlugOrbit IPC 协议规范

## 1. 概述

Daemon 与 UI 通过 **Windows Named Pipe** 通信，不使用 TCP/HTTP/本地 Web 服务。

| 项目 | 值 |
| --- | --- |
| 管道名 | `\\.\pipe\PlugOrbit.Ipc` |
| 传输模式 | 字节流（`PIPE_TYPE_BYTE`），双工（`PIPE_ACCESS_DUPLEX`） |
| 编码 | UTF-8 JSON |
| 协议版本 | 1 |
| 单消息上限 | 4 MiB（`kMaxMessageBytes`），超限拒绝 |
| 权限 | 仅当前用户/授权用户（DACL：`D:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)`） |
| 服务端模型 | 同步监听线程 + 每客户端独立会话线程，多客户端并发 |

> 设计原则：UI 连接后先取完整状态快照，后续通过事件推送增量更新；UI 断开不影响 Daemon；Daemon 重启后 UI 重新同步。
>
> 测试隔离：`HL_IPC_PIPE` 可覆盖管道名并同步隔离 daemon 单实例互斥名，使隔离验收能与应用户真机实例并行运行而不串线；未设置时恒为 `\\.\pipe\PlugOrbit.Ipc` 与 `PlugOrbit.Daemon.Mutex`，生产行为不变。

## 2. 帧格式

每条消息 = **4 字节小端长度前缀** + **UTF-8 JSON body**。

```
┌──────────┬────────────────────────────┐
│ len (4B) │ JSON body (len bytes)      │
│ little-  │ { ... }                    │
│ endian   │                            │
└──────────┴────────────────────────────┘
```

- `len` 为 body 字节数，不含 4 字节头。
- 读写必须循环处理部分读/写（`ReadFile`/`WriteFile` 返回字节数可能小于请求）。
- 长度超过 4 MiB 直接拒绝，防止内存耗尽。

## 3. 消息信封

```json
{
  "protocol_version": 1,
  "message_id": "12345-0",
  "type": "system.ping",
  "payload": {}
}
```

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `protocol_version` | int | 是 | 必须为 1，否则拒绝 |
| `message_id` | string | 是 | 唯一 ID，用于关联请求/响应与去重 |
| `type` | string | 是 | 消息类型（见第 4、5 节） |
| `payload` | object | 是 | 负载，必须是 JSON 对象 |

**校验规则（阶段一实测有效）**：缺少 `message_id` 或 `type`、`protocol_version` 不匹配、payload 非对象、JSON 解析失败——均返回 `error.invalid_message`。所有响应（含错误响应）都必须带 `message_id`。

## 4. UI → Daemon（请求）

| 类型 | 说明 | 状态 |
| --- | --- | --- |
| `system.ping` | 连通性探测，payload 可含 `echo` | 阶段一已实现 |
| `system.get_status` | 取运行状态快照 | 已实现（阶段二扩展 device_count/clients） |
| `system.quit` | 请求 daemon 退出；payload 可带 `save_config`（bool，缺省 `true`）。`false` 时退出流程跳过 `ConfigManager::save`（卸载等「不保存退出」场景），并通知已连接 UI 一起退出；响应 `system.quit_result`（`{ok:true}`）后 daemon 经主线程统一退出 | 已实现 |
| `device.get_list` | 设备列表，支持可选筛选（见 4.2） | 已实现（真实设备名/状态 + 筛选） |
| `device.rescan` | 重新扫描 | 阶段二已实现 |
| `device.resolve` | 解析设备标识 | 阶段三已实现（VID&PID/实例 ID/序列号/友好名 → 真实设备） |
| `device.set_ignored` | 忽略/取消忽略设备 | 已实现 |
| `device.get_meta` / `device.set_meta` | 读取/设置设备别名与分组；`remove=true` 删除元数据。启动策略不再是设备属性（随规则条件保存，见 `rule.*` 条件里的 `startup_policy`），旧客户端携带的 `startup_policy` 字段会被忽略 | 已实现 |
| `rule.get_list` / `rule.create` / `rule.update` / `rule.delete` | 规则管理。v4 起停止策略归属到每个 `applications[].disconnect`；v5 起规则对象含 `execution` 执行策略对象（trigger_delay_ms / cooldown_ms / reconnect_grace_ms / max_triggers / time_window_enabled / time_window_start / time_window_end / time_window_days，缺字段按 0/默认处理），试运行结果含 `execution_summary` 摘要 | 阶段二已实现 |
| `rule.enable` / `rule.disable` / `rule.test` | 规则控制 | 阶段二已实现 |
| `rule.dry_run` | 试运行：只读求值，返回逐条件解释与计划动作；payload 可带未保存的 `rule` 草稿。v3 起规则对象含 `services` 数组（name/display_name/connect_action/disconnect_action，动作取 none/start/stop），试运行结果含人可读 `services` 摘要 | 已实现 |
| `rule.diagnose` | 规则诊断：只读求值 + 引擎运行状态 + 一句话诊断 + 最近相关日志；payload 可带 `id` 只诊断单条规则（见 4.4） | 已实现 |
| `application.get_list` | 应用汇总（从规则内嵌应用汇总） | 阶段二已实现 |
| `application.create` / `application.update` / `application.delete` | 应用独立 CRUD | 不适用（数据模型内嵌在规则中，经 `rule.*` 管理） |
| `monitor.pause` / `monitor.resume` | 监控控制 | 阶段二已实现 |
| `service.get_list` | 列举 Win32 服务（name/display_name/state/start_type，查询无需管理员） | 已实现（v3 服务动作） |
| `service.control` | 启停单个服务（payload: name/action）；权限不足时 daemon 侧经一次 UAC 提权兜底 | 已实现（v3 服务动作） |
| `settings.get` / `settings.update` | 设置；`settings.get` 支持字段级查询（见 4.3）；`settings.update` 为增量覆盖 | 已实现 |
| `notification.test` | 发送一条测试 Windows Toast（绕过总开关），`payload.ok` 表示 WinRT 投递成功 | 已实现 |
| `log.get` / `log.clear` | 日志 | 阶段二已实现 |
| `config.export` / `config.import` | 完整配置（规则 + 设置 + 设备元数据）导入导出；UI 导出走 `config.export`，导入前应先调 `config.preview` 预览差异，两者格式对称 | 已实现 |
| `config.preview` / `config.validate` | 只读导入差异预览 / 配置文件校验（见 4.4） | 已实现 |

### 4.1 设备标识匹配规则

规则条件里的 `device` 字段只接受两种形式（引擎与试运行共用 `ConditionEval` 求值器）：

| 形式 | 示例 | 语义 |
|---|---|---|
| 设备 Id 全等 | `USB\VID_0FD9&PID_00CA\AD0JH5501AY667` | 精确匹配 `device.get_list` 返回的 `id` |
| 分组引用 | `group:直播设备` | 匹配 `device_meta` 中属于该分组的所有设备 |

- 启动策略随规则条件保存，不是设备全局属性：设备或设备组（`group:分组名`）条件叶子在规则 JSON 里携带 `startup_policy`（0=开机补触发一次 1=仅快照 2=模拟刚插入 3/缺省=未设置，按 0 处理），同一设备在不同规则里可设不同策略。开机时对某条规则里的设备，解析顺序为「该规则内的设备条件自身策略 > 该规则内所在设备组的 `group:` 条件策略 > 内置 Trigger（开机补触发一次）」。旧配置 `device_meta` 里的 `startup_policy` 载入时被忽略。

- 不存在的设备、已忽略的设备、**空分组**一律判为不满足。空分组不能因为
  `AllDisconnected` 的"空集合真值"而误触发规则。
- 分组条件按集合整体求值：`Connected`/`AnyConnected` = 至少一台已连接；
  `AllConnected` = 全部已连接；`Disconnected` = 至少一台未连接；
  `AllDisconnected` = 全部未连接。
- UI 的设备下拉同时列出「设备（别名优先）」与「分组：名称」，分组项写入的
  `device` 值形如 `group:名称`。

`device.resolve` 仍可用于把用户输入的 VID&PID / 实例 ID / 友好名解析成规范 Id，
但**解析结果必须回填到条件里**；引擎本身不做模糊匹配。

### 4.2 设备列表字段（阶段三扩充）

`device.get_list` 每项包含：`id` / `instance_id` / `physical_id` /
`hardware_id` / `name` / `description` / `type`（usb|bluetooth|display|pnp）/
`vid` / `pid` / `serial` / `connected` / `ignored`。
顶层另含 `connected_count`（按物理设备去重的已连接数）、`total_count`（筛选前总数）与 `matched_count`（筛选后数量）。

可选筛选参数（均不传时全量返回，向后兼容）：

| payload 键 | 类型 | 说明 |
| --- | --- | --- |
| `state` | string | `connected`（已连接且未忽略）/ `disconnected`（未连接且未忽略）/ `ignored`（已忽略）/ `all` |
| `ignored` | bool | 显式按忽略标记过滤，可与 `state` 叠加 |
| `category` | int | 按设备一级分类（`DeviceCategory`）过滤 |
| `group` | string | 按 `device_meta` 里的分组名过滤 |
| `keyword` | string | 大小写不敏感子串，匹配 id / 实例 ID / 友好名 / 描述 / 别名 |

### 4.3 `settings.get` 字段级查询

`payload.field`（单个 JSON 键名）或 `payload.fields`（键名数组）可选；两者都不传时返回全量对象（兼容旧客户端）。传了未知键名时返回错误响应，`detail` 指明 `未知的设置字段: <key>`。

```json
{"protocol_version":1,"message_id":"...","type":"settings.get","payload":{"fields":["log_level","log_max_file_size_kb"]}}
```

响应 `payload.settings` 只含所选字段，`payload.field_count` 为返回字段数。`settings.update` 始终以当前设置为底做增量覆盖，未发送的字段保持原值。日志单文件上限键名为 `log_max_file_size_kb`（KB，0=不限，默认 1024）。

### 4.4 规则诊断与配置预览 / 校验

- `rule.diagnose`：与 `rule.dry_run` 共用求值器，返回相同的 `rules` 数组，并给每条规则附加 `runtime`（`status` / `status_text` / `last_result_success` / `last_result_message` / `last_executed_ms` / `execute_count`）、`recent_logs`（最近 5 条该规则相关日志）与 `diagnosis`（一句话说明当前触发/未触发原因与最近一次失败原因）。`payload.id` 可选，用于只诊断单条规则。
- `config.preview`：payload 必带 `path`。只读解析该配置文件，与当前配置逐规则/逐设置比对；返回 `ok`、`preview`（`version`、`current_rule_count` / `imported_rule_count`、`current_meta_count` / `imported_meta_count`、`added_rules` / `removed_rules` / `changed_rules` / `changed_settings`、`rule_changes` / `setting_changes` / `warnings`）。不修改内存与磁盘；失败时返回 `ok=false` 与 `error`。
- `config.validate`：payload 可选 `path`（缺省校验当前配置文件）。返回 `ok`、`valid`、`version`、`rule_count`、`device_meta_count`、`errors`、`warnings`。

UI 侧「导入配置」与「从备份还原」均先调用 `config.preview` 展示差异并弹窗确认，确认后才调用 `config.import`。

## 5. Daemon → UI（响应与推送）

响应通过相同连接返回；事件推送在多客户端模型下广播给已连接 UI（阶段二）。

| 类型 | 说明 | 状态 |
| --- | --- | --- |
| `system.pong` | ping 响应，回显 `echo` | 阶段一已实现 |
| `system.status` | 状态快照：`running` / `paused` / `uptime_seconds` / `pid` | 阶段一已实现 |
| `system.quit_result` | `system.quit` 的响应：`payload.ok=true`（随后广播 `daemon.exiting`） | 已实现 |
| `daemon.exiting` | daemon 退出前广播的推送；前端收到后关闭主窗口并退出（卸载流程会预置「退出中」状态而不触发自动退出） | 已实现 |
| `error.invalid_message` | 协议校验失败，payload 含 `detail` | 阶段一已实现 |
| `error.unknown_type` | 未知类型，payload 含 `requested` | 阶段一已实现 |
| `device.connected` / `device.disconnected` / `device.updated` | 设备事件 | 阶段二 |
| `rule.state_changed` | 规则状态变化 | 阶段二 |
| `application.started` / `application.failed` / `application.stopped` | 程序事件 | 阶段二 |
| `process.updated` | 进程归属更新 | 阶段二 |
| `log.created` | 新日志 | 阶段二 |
| `daemon.status_changed` | Daemon 状态变化 | 阶段二 |

## 6. 示例交互

请求（ping）：
```json
{"protocol_version":1,"message_id":"22372-0","type":"system.ping","payload":{"echo":"probe-hello"}}
```
响应：
```json
{"protocol_version":1,"message_id":"22372-0","type":"system.pong","payload":{"echo":"probe-hello"}}
```

请求（status）→ 响应：
```json
{"protocol_version":1,"message_id":"22372-1","type":"system.status","payload":{"paused":false,"pid":22372,"running":true,"uptime_seconds":15}}
```

## 7. 错误处理与健壮性

- **超时**：读/写设置超时，UI 侧连接失败自动重连（阶段一 500ms 退避）。
- **重复命令**：以 `message_id` 去重，防止重复启动程序（阶段二）。
- **消息结构校验**：所有入站消息必须通过上述校验。
- **长度限制**：4 MiB 上限。
- **ACL**：阶段二设置 DACL，仅当前用户与 SYSTEM/Administrators 可访问。
- **单客户端限制（阶段一，已由阶段二解决）**：阶段一服务端为单客户端串行模型，断开重建存在竞争空窗，客户端首连可能得到 `ERROR_FILE_NOT_FOUND`。阶段二改为多客户端模型（同步 `ConnectNamedPipe` 监听线程 + 每客户端独立会话线程），已实测消除该窗口。

### 阶段二实测记录（2026-12-20）

| 验证项 | 结果 |
| --- | --- |
| 多客户端并发连接 | PASS（status 返回 clients=2，两个客户端同时在线） |
| 请求-响应（ping / status） | PASS（跨进程） |
| 事件推送（broadcast → device.connected） | PASS（客户端收到 `USB\VID_0FD9&PID_0060`） |
| DACL ACL | 已配置（SDDL 见上表） |
| 编译器 | MSVC 19.52 / C++20 / x64，零警告 |

**关键实现约束（真实缺陷修复）**：同步管道句柄上，一个线程阻塞在 `ReadFile` 时，另一线程对同一句柄 `WriteFile` 会导致对端收不到数据。因此会话线程改用 `PeekNamedPipe` 轮询（确认有数据才读），且所有 `WriteFile`（响应与广播）统一用 `writeMu_` 互斥锁串行化。此缺陷由跨进程事件推送测试暴露并修复。

## 8. 版本演进

- `protocol_version` 不匹配时拒绝并关闭连接，不猜测兼容；UI 侧会校验响应版本并把不兼容原因显示在概览页，不静默回退 Demo。
- 新增字段采用向后兼容方式（旧客户端忽略未知字段）。
- 破坏性变更需递增协议版本。
