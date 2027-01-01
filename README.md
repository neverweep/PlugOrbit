# PlugOrbit

**让硬件插拔自动替你打开软件** · [GitHub](https://github.com/neverweep/PlugOrbit)

[简体中文](#简体中文) | [English](#english)

---

## 简体中文

PlugOrbit 是一个 Windows 桌面工具。它把「设备接入 / 断开」和「软件启动 / 关闭」绑在一起：插上某台设备时自动打开需要的程序，断开时按你设定的策略决定是继续运行、关闭还是做别的动作。

它和普通的「开机启动项」不同——程序不是开机一股脑全开，而是**只在对应硬件出现时才启动**，拔掉之后还能按规则收尾。

### 架构特点：UI 与后台分离 + 低占用常驻

PlugOrbit 采用「**双进程**」架构：WinUI 3 前端（`PlugOrbit.exe`）只负责界面，C++ 后台 daemon（`PlugOrbit.Daemon.exe`）负责设备监控与规则执行，两者通过本地 IPC 通信。

- **关窗不中断**：关闭主窗口后 daemon 继续在托盘常驻监控，规则照常执行；界面卡住或重启也不影响后台。
- **轻量 daemon**：后台进程私有内存约 5 MB（任务管理器「内存」列约 4–5 MB），空闲 CPU 趋近于 0——空闲时轮询自动降频（1s → 3–5s），且严格按需采集：没有进程/窗口/服务/电源类规则时对应系统调用为零。
- **事件驱动优先**：设备插拔走系统广播（PnP 通知）而非轮询扫描；进程快照等开销大的采集按节拍复用同一份只读快照（零拷贝共享），路径解析只在条件真正用到时才做。
- **内置 MCP 接口**：daemon 提供 MCP 服务端（HTTP JSON-RPC，18 个工具），可让支持 MCP 的 AI 助手（如 Claude）直接查询设备、管理规则、试运行与切换场景——自动化规则也可以用自然语言来管。

### 典型用法

| 使用场景 | 触发点 | 自动执行 |
| --- | --- | --- |
| 外接显示器接入 | 显示器连接 | 启动屏幕亮度 / 多屏管理工具 |
| 接上创作外设 | 指定 USB 设备插入 | 启动配套软件及其插件，延迟数秒后依次打开 |
| 插上 U 盘或移动硬盘 | 存储设备接入（按卷标或类型匹配） | 打开备份 / 同步工具 |
| 连上某个 Wi-Fi | 已连接指定 SSID | 启动内网工具或同步客户端 |
| 蓝牙耳机连接 | 蓝牙设备连接 | 启动音频管理程序 |
| 合上扩展坞 / 拔掉设备 | 设备断开 | 关闭不再需要的程序，或保持运行 |

### 界面导览

| 页面 | 能做什么 |
| --- | --- |
| **概览** | 一眼看到已连接设备数、启用规则数、运行中的程序、监控状态与最近事件 |
| **设备** | 查看当前所有设备与连接状态，搜索、按类型/状态/分组筛选，设置别名与分组，忽略不关心的设备，从某台设备直接建规则 |
| **自动化规则** | 规则的列表与总开关，一键试运行全部规则、批量启用/禁用/删除，查看每条规则包含的条件与程序；顶部「场景」卡可保存并切换规则组合 |
| **应用** | 汇总所有规则关联的程序及其运行状态，可按规则筛选 |
| **日志** | 查看硬件事件与规则执行记录，按关键字搜索，导出日志 |
| **设置** | 主题、界面语言、开机自启、托盘行为、防抖与执行参数、日志配置、配置备份还原、卸载 |
| **关于** | 版本信息、组件说明、项目地址与后台服务连接状态 |

程序关闭主窗口后仍会在系统托盘常驻，点托盘图标即可重新打开主界面。

### 如何创建一条规则

1. 打开「**自动化规则**」→ 点「**新建规则**」，给规则起个名字。
2. 在「**触发条件**」页点「**新建条件**」，选择要监视的设备或条件类型（见下方「触发点」）。
3. 切到「**启动程序**」页，点「**新建程序**」选择要启动的 `.exe`，可填参数、工作目录、启动延迟；也可以点「**从启动项导入**」，把原本开机自启的软件直接搬进来。需要同时控制 Windows 服务时，用「**服务控制**」页添加。
4. 在「**断开时动作**」里决定设备拔掉后怎么处理每个程序（见下方「断开策略」）。
5. 需要「先等待再启动」「触发另一条规则」或「执行一段命令」时，用「**动作链**」页按顺序添加步骤。
6. 点「**试运行草稿**」先看一遍：它会逐条解释条件是否命中、列出将要启动的程序和延迟，**不会真的启动或关闭任何东西**。
7. 确认无误后点右上角「**保存**」。

规则列表里可随时开关单条规则；「试运行全部」可以不动系统就检查所有规则在当前设备状态下的求值结果。编辑过程中可用工具栏的「**撤销** / **重做**」（Ctrl+Z / Ctrl+Y）回退条件、程序、服务或动作链的修改。规则卡片上的「**导出**」可把单条规则存成 JSON 文件，「导入规则」则从文件汇入一条规则（Id 冲突自动换新 Id、重名自动加序号，不会覆盖现有规则）。

### 触发点（条件类型）

**按设备状态**

- **指定设备**：选中某台具体设备，判断「已连接 / 已断开 / 已禁用」；也可手动输入设备标识，方便为尚未插上的设备预先建规则。
- **按设备类型**：不绑定某一台设备，而是按「USB / 蓝牙 / 显示器 / 有线网络 / 无线网络 / U 盘 / 移动硬盘 / SD 卡 / 逻辑卷 / 摄像头 / 麦克风 / 键盘 / 鼠标 / 通用 PnP」等类别判断连接状态。
- **按名称或属性匹配**：按设备名、网卡名、别名、卷标、SSID 或设备属性匹配，支持「包含 / 精确 / 通配符 / 正则 / 不包含」五种方式（默认不区分大小写；不包含为负向排除）。新插入的 U 盘、网络等无需记住设备 ID 也能匹配。
- **同类设备接入数量**：例如「显示器 大于 1」表示接上了外接屏；也支持「大于 / 大于等于 / 小于 / 小于等于 / 等于」。
- **按分组**：引用设备页建立的分组，一条条件覆盖整组设备。
- **事件源（进程 / 窗口 / 定时）**：不依赖设备接入的触发方式——检测某个进程是否在运行 / 是否已启动；检测前台窗口的标题或窗口类；或每天指定时刻触发（可选择星期）。事件源条件同样支持 AND/OR/NOT 组合与排除条件。

**按网络与无线**

- 有线网卡连接 / 断开；无线网络连接 / 断开。
- 连接到任意 SSID、连接到指定 SSID、断开指定 SSID、未连接任何 SSID（仅判断当前已连接的 SSID，不扫描附近网络）。

**条件组合与排除**

- 多条条件可用「**全部满足**（AND）/ **任一满足**（OR）/ **取反**（NOT）」组合，并支持嵌套**条件组**。
- **排除条件**：满足包含条件但命中任一排除条件时不触发（例如「接上显示器，但排除某个特定设备」）。
- 条件组是逻辑判断容器，与设备页的「设备组」不是一回事。

### 存储设备场景：U 盘、移动硬盘与读卡器

存储规则的推荐写法是「按设备类型 + 属性筛选 + 同类设备接入数量」，统计的是**已挂载的逻辑卷**：

| 场景 | 判定结果 |
| --- | --- |
| 读卡器已插但没插卡，插入 U 盘 | ✅ 触发（空槽位不产生卷，天然被排除） |
| 没插读卡器，插入 U 盘 | ✅ 触发 |
| 读卡器里插入卡 | ✅ 触发（卡挂载后也是一个逻辑卷） |

- **空读卡器不会干扰规则**：没有介质的槽位查询不到卷标和容量，不会注册为卷实体，计数里根本没有它，无需任何额外排除。
- **区分 U 盘与读卡器里的卡**：卷实体名包含来源盘名（如 `备份卡 (Generic MassStorageClass USB)`）。给计数条件加「**不包含**」匹配即可负向排除——例如名称填 `Generic MassStorageClass`、模式选「不包含」，读卡器里的卡就不再触发，只有真正的 U 盘会触发。
- **属性筛选下拉**：`media = volume`（属性值下拉可直接选）只统计已挂载卷；`mounted = 1` 可进一步限定已挂载标记；卷标、盘符等自由文本属性仍可手动输入。
- **反复触发**：默认只在条件「假 → 真」跳变时触发一次；需要条件持续满足期间周期执行时，在执行策略里设置「重新触发间隔」。

### 执行策略（什么时候触发）

| 策略 | 作用 |
| --- | --- |
| **触发延迟** | 条件满足后等待 N 毫秒再执行；等待期间条件若失效则自动取消 |
| **冷却时间** | 两次实际执行之间至少间隔 N 毫秒 |
| **重连宽限** | 断开后短时间内重新插上，会撤销这次断开动作，不关闭程序也不停止服务 |
| **次数上限** | 本次后台服务运行期间最多触发 N 次 |
| **适用日与时间窗** | 只在指定的星期与起止时间内触发（只拦截触发，不会强行结束窗外已启动的程序） |
| **开机补触发** | 开机时若条件已满足，可选择执行一次、仅记录快照不触发，或完全不处理 |
| **状态稳定次数 / 防抖** | 连续 N 次一致才采信状态，过滤插拔瞬间的抖动 |
| **重复事件抑制** | 抑制短时间内重复上报的同一事件 |
| **执行前询问** | 动作执行前弹出确认窗口，点「是」才继续 |

### 断开策略（设备拔掉以后）

每个程序都可以单独设置：

- **保持运行**：断开后继续运行，不打扰正在做的工作（适合外设配套软件）。
- **关闭程序**：先尝试友好关闭；超过宽限期且勾选「超时强制结束」时结束进程。只关闭 PlugOrbit 自己启动的进程，不会误杀你手动打开的同名程序。
- **不执行动作**：只记录一条断开日志。
- **自定义动作**：改为启动另一个指定的程序。

服务控制同样支持断开时「保持运行 / 停止服务 / 不动作 / 自定义」。

### 程序启动选项

- **多实例策略**：已运行则跳过 / 激活已有窗口 / 新建实例 / 保证单实例 / 询问用户。
- **启动延迟**：按列表顺序依次启动，每条可设独立延迟。
- **命令行参数、工作目录**。
- **以管理员权限启动**：勾选后按程序单独提权；需要免 UAC 自动提权时，可在设置页开启「以管理员身份运行」（首次开启需一次 UAC 确认并重启应用）。
- **等待进程**：需要时等待目标进程就绪。

### 场景（模式）

不同场合往往只需要一套规则生效。场景就是「一组规则的集合」：切换到某个场景后，仅该场景内的规则启用，其余规则自动禁用，规则本身不会被删除。

- **入口**：「**自动化规则**」页顶部的「**场景**」卡（在页面标题下方、搜索/筛选栏上方）。
- **新建场景**：把当前已启用的规则直接保存为一个新场景，适合先把规则开关调好再一键保存。
- **给场景加入规则**：在下拉框选中场景后点「**编辑规则**」，逐条勾选要加入该场景的规则，点「保存」。
- **应用场景**：选中场景后点「**应用场景**」，立即启用场景内规则、禁用其余规则。
- **托盘快速切换**：创建过场景后，右键系统托盘图标即可在「切换场景」子菜单中一键切换，当前场景会带勾选标记。
- **重命名 / 删除场景**：只管理场景清单，不影响规则本身。

### 其他实用功能

- **从 Windows 启动项导入**：扫描注册表 `Run` 与启动文件夹，把现有自启程序批量导入规则；导入时会禁用原启动项，需要时可在设置页一键「恢复自启动」，且不会给启动项改名加后缀。
- **设备别名与分组**：给设备起易记的名字、按用途分组、批量移动，规则里可直接引用分组。
- **Windows 服务控制**：按规则启动或停止本机服务；权限不足时弹出一次系统确认框合并执行本条规则的全部服务动作。
- **配置备份**：自动轮转保留最近 3 份备份，设置页可从备份还原完整配置。
- **日志**：默认写到程序（exe）同级的 `logs` 目录，可在设置页「日志目录」改为其它位置（留空即用默认）。
- **数据跟随程序目录**：配置与设置（含界面语言与主题）都在 exe 同级的 `config\rules.json`，日志与诊断文件都在 exe 同级的 `logs\`；不往注册表或 `%LOCALAPPDATA%` 写运行期数据。
- **一键卸载**：设置页「数据与维护」中的「卸载」按钮会清除开机自启动、后台服务与提权任务、配置备份、日志与注册表残留，并恢复此前被规则禁用的 Windows 启动项；确认后退出应用，即可直接删除整个程序文件夹。
- **动作链**：规则触发后按顺序执行「等待 N 毫秒 / 启动程序 / 服务启停 / 触发另一条规则 / 执行命令」；触发其它规则最多嵌套 8 层并自动拦截循环引用。执行命令默认即发即忘（与旧版本一致），勾选「等待命令完成」后记录退出码（非 0 视为失败写入日志），支持超时与规则断开时终止整个命令进程树。
- **日志快捷过滤**：日志页右键任意一条记录，可「按此设备过滤」或「按此规则过滤」，顶部出现过滤条件条，点「清除过滤」恢复全部。
- **托盘菜单**：右键系统托盘图标可「显示主窗口 / 暂停·恢复监控 / 设备状态 / 切换场景 / 退出程序」，菜单语言跟随界面语言，暂停状态与主界面实时同步。
- **主题与语言**：跟随系统 / 浅色 / 深色；内置简体中文、繁體中文、English、日本語、한국어、Deutsch、Français、Español、Italiano、Português (Brasil)、Русский 共 11 种界面语言，随时切换（切换后重启应用生效）。

### 开始使用

1. 解压到任意文件夹，运行主程序即可；后台服务会自动启动并常驻托盘。
2. 在「设置」中打开「开机自动启动」，以後登录 Windows 就会静默在托盘运行，不弹主窗。
3. 到「设备」页确认需要使用的设备已出现，然后按上面的步骤建第一条规则。

> 提示：英文界面与中文界面切换后需重启应用；设置页的语言选择、开机自启、主题等都会记住（保存在 `config\rules.json`）。首次运行会在程序目录下生成 `config\` 与 `logs\` 两个文件夹。

### 捐赠

如果 PlugOrbit 帮到了你，欢迎通过以下方式支持开发：

- Ko-fi：https://ko-fi.com/xiao_xia
- 收款码：

<img src="resources/wechat-reward.png" alt="收款码" width="200" />

所有功能均免费且不设付费墙，捐赠完全自愿。

---

## English

**Let hardware plug-and-unplug open the right software for you** · [GitHub](https://github.com/neverweep/PlugOrbit)

PlugOrbit is a Windows desktop tool that binds **device connection / disconnection** to **application launch / shutdown**. Plug in a device and the programs you need start automatically; unplug it and each program follows the disconnect policy you chose.

Unlike ordinary "startup items" that launch everything at login, PlugOrbit starts software **only when its hardware appears**, and can tidy up when the hardware goes away.

### Architecture: Split UI/daemon + Lightweight Background Service

PlugOrbit uses a **two-process architecture**: a WinUI 3 front end (`PlugOrbit.exe`) for the interface only, and a C++ background daemon (`PlugOrbit.Daemon.exe`) that handles device monitoring and rule execution, talking over local IPC.

- **Close the window, monitoring continues**: the daemon keeps running in the tray after the main window closes; rules keep firing, and a frozen or restarting UI does not affect the background.
- **Lightweight daemon**: the background process uses only about 5 MB of private memory (roughly 4–5 MB in Task Manager's Memory column) with near-zero idle CPU — polling automatically downshifts when idle (1s → 3–5s), and collection is strictly on-demand: with no process/window/service/power rules, the corresponding system calls never happen.
- **Event-driven first**: device plug/unplug comes from system broadcasts (PnP notifications) instead of polling scans; expensive snapshots (e.g. the process list) are reused as a shared read-only snapshot (zero-copy), and path resolution happens only when a condition actually needs it.
- **Built-in MCP interface**: the daemon exposes an MCP server (HTTP JSON-RPC, 18 tools), so MCP-capable AI assistants (e.g. Claude) can query devices, manage rules, dry-run and switch scenes — your automations can be managed in plain language.

### Typical Use Cases

| Scenario | Trigger | Automatic action |
| --- | --- | --- |
| External monitor connected | Display connected | Start a display brightness / multi-monitor utility |
| Creative peripheral plugged in | Specific USB device connected | Launch its companion app and plugins with a short stagger |
| USB drive or external disk inserted | Storage device connected, matched by type or volume label | Open a backup / sync tool |
| Specific Wi-Fi network joined | Connected to that SSID | Start an intranet or sync client |
| Bluetooth headset connected | Bluetooth device connected | Launch an audio management utility |
| Dock or device unplugged | Device disconnected | Close unneeded programs, or keep them running |

### A Tour of the UI

| Page | What you can do |
| --- | --- |
| **Overview** | At a glance: connected devices, enabled rules, running programs, monitoring status and recent events |
| **Devices** | Inspect all devices and their connection state; search, filter by type/state/group, set aliases and groups, ignore devices you do not care about, or create a rule directly from a device |
| **Automation rules** | Rule list and master toggle, dry-run all rules, batch enable/disable/delete, see conditions and programs per rule; the **Scenes** card at the top saves and switches rule sets |
| **Applications** | All programs referenced by rules and their running status, filterable by rule |
| **Logs** | Hardware events and rule execution history, keyword search, export |
| **Settings** | Theme, UI language, auto-start, tray behavior, debounce and execution parameters, logging, config backup/restore, uninstall |
| **About** | Version, component overview, project home and daemon connection status |

Closing the main window keeps PlugOrbit resident in the system tray; click the tray icon to bring it back.

### Creating Your First Rule

1. Open **Automation rules** → **New rule** and give it a name.
2. On the **Trigger conditions** tab, click **New condition** and pick the device or condition type (see "Triggers" below).
3. On the **Applications** tab, click **New program** and choose an `.exe`; you can set arguments, working directory and startup delay. Use **Import from startup** to bring in existing Windows startup programs in bulk. To control Windows services, add actions on the **Service control** tab.
4. On the **On-disconnect action** section, decide what happens to each program when the device is unplugged (see "Disconnect policies").
5. To "wait then launch", "trigger another rule" or "run a command", add ordered steps on the **Action chain** tab.
6. Click **Dry run draft** to preview: it explains every condition and lists the programs and delays that would run, **without launching or closing anything**.
7. Click **Save** in the top right when satisfied.

You can toggle individual rules on the list at any time, or use **Dry run all** to check every rule against the current device state without touching your system. The editor toolbar offers **Undo / Redo** (Ctrl+Z / Ctrl+Y) for changes to conditions, programs, services and action chains. Each rule card has **Export** to save that single rule as a JSON file, and **Import rule** brings one back (id conflicts get a fresh id, duplicate names get a numeric suffix — existing rules are never overwritten).

### Triggers (Condition Types)

**Device-based**

- **Specific device**: pick a device and check `Connected` / `Disconnected` / `Disabled`; you can also type a device ID manually to prepare a rule before the device is ever plugged in.
- **Device type**: match a whole category instead of one device — USB, Bluetooth, Display, Wired network, Wi-Fi, USB flash drive, Portable hard drive, SD card, Logical volume, Camera, Microphone, Keyboard, Mouse, Generic PnP, and more.
- **Name or property match**: match by device name, adapter name, alias, volume label, SSID or device property, using `Contains` / `Exact` / `Wildcard` / `Regex` / `Not contains` (case-insensitive by default; `Not contains` is a negative/exclusion match). Newly plugged-in drives or networks can be matched without knowing their device ID.
- **Connected count of a device type**: for example, `Displays > 1` means an external monitor is attached; supports greater than, greater or equal, less than, less or equal, and equals.
- **By group**: reference a device group created on the Devices page so one condition covers the whole group.
- **Event sources (process / window / schedule)**: triggers independent of hardware — whether a process is running or just started; the foreground window title or class; or a daily time (pick the weekdays). Event-source conditions combine with AND/OR/NOT and exclusions like any other condition.

**Network & wireless**

- Ethernet adapter connected / disconnected; Wi-Fi connected / disconnected.
- Connected to any SSID, connected to a specific SSID, disconnected from a specific SSID, or not connected to any SSID (checks only the currently connected SSID, never scans nearby networks).

**Combining & excluding**

- Combine conditions with **All met (AND)** / **Any met (OR)** / **Negate (NOT)**, with nested **condition groups**.
- **Exclusion conditions**: if inclusion conditions match but any exclusion also matches, the rule does not trigger (for example, "monitor connected, except this specific display").
- A condition group is a logic container, distinct from a "device group" on the Devices page.

### Storage Scenarios: USB Drives, Portable Disks and Card Readers

The recommended way to write storage rules is "device type + property filter + connected count", counting **mounted logical volumes**:

| Scenario | Result |
| --- | --- |
| Card reader attached without a card, then a USB drive is plugged in | ✅ Triggers (empty slots produce no volumes and are excluded naturally) |
| No card reader attached, a USB drive is plugged in | ✅ Triggers |
| A card is inserted into the attached reader | ✅ Triggers (the card mounts as a logical volume too) |

- **Empty card readers never interfere**: a slot without media exposes no label or capacity, so it never registers as a volume entity — no extra exclusion needed.
- **Telling a USB drive from a card in the reader**: a volume's name embeds its source disk name (e.g. `backup card (Generic MassStorageClass USB)`). Add a `Not contains` match to the count condition — for example, name `Generic MassStorageClass` with mode `Not contains` — and cards in the reader stop triggering while real USB drives still do.
- **Property dropdown**: `media = volume` (pickable directly from the value dropdown) counts mounted volumes only; `mounted = 1` further restricts to mounted media; free-text attributes such as volume label and drive letter can still be typed manually.
- **Repeated triggering**: by default a rule fires once per false→true edge; set the **Rearm interval** in the execution policy to re-run periodically while conditions stay met.

### Execution Policies (When It Triggers)

| Policy | What it does |
| --- | --- |
| **Trigger delay** | Wait N ms after conditions become true; cancels the pending run if conditions stop holding during the wait |
| **Cooldown** | Minimum N ms between two actual executions |
| **Reconnect grace** | If the device reconnects within this window after a disconnect, the disconnect action is undone — no programs or services are stopped |
| **Trigger cap** | Maximum N triggers during the current daemon session |
| **Applicable days & time window** | Trigger only on selected days and within a time range (blocks triggers; does not terminate programs already started outside the window) |
| **Startup behavior** | When conditions are already satisfied at startup: trigger once, take a snapshot only, or do nothing |
| **Stable state count / debounce** | Accept a state only after N consistent checks, filtering plug/unplug flapping |
| **Duplicate event suppression** | Suppress repeated reports of the same event in a short window |
| **Ask user before executing** | Show a confirmation dialog before the action runs; proceeds only on Yes |

### Disconnect Policies (After Unplug)

Each program has its own policy:

- **Keep running**: continue running after disconnect — ideal for companion apps you are actively using.
- **Close program**: attempt a graceful close first; if the grace period expires and "Force terminate on timeout" is checked, end the process. PlugOrbit only terminates processes it launched itself, never an instance you opened manually.
- **Do nothing**: only log the disconnect event.
- **Custom action**: launch a different specified program instead.

Service actions support the same disconnect options: keep running, stop service, do nothing, or a custom action.

### Program Launch Options

- **Instance policy**: skip if running / activate existing window / new instance / single instance / ask user.
- **Startup delay**: launch programs in list order with an individual delay each.
- **Command-line arguments and working directory**.
- **Run as administrator**: set per program; for UAC-free elevated launches, enable "Run as administrator" in Settings (first-time setup requires one UAC confirmation and an app restart).
- **Wait for process**: wait for the target process when needed.

### Scenes (Modes)

Different situations usually need only one set of rules active. A scene is a **collection of rules**: applying a scene enables the rules inside it and disables all others, without deleting any rule.

- **Where to find it**: the **Scenes** card at the top of the **Automation rules** page (below the page title, above the search/filter bar).
- **New scene**: saves the currently enabled rules as a new scene — handy when you have already toggled the rules you want.
- **Add rules to a scene**: select a scene in the dropdown, click **Edit rules**, tick the rules to include, and click **Save**.
- **Apply scene**: select a scene and click **Apply scene** to enable its rules and disable the rest immediately.
- **Quick switch from tray**: once you have scenes, right-click the system tray icon and pick one under **Scenes**; the active scene is marked with a check.
- **Rename / Delete scene**: manages the scene list only; the rules themselves are untouched.

### More Useful Features

- **Import from Windows startup**: scan registry `Run` entries and Startup folders, then import existing startup programs into a rule in bulk. Original startup entries are disabled on import and can be restored with one click in Settings — without renaming them or adding suffixes.
- **Device aliases & groups**: give devices friendly names, group them by purpose, move them in bulk, and reference groups directly in rules.
- **Windows service control**: start or stop local services by rule; when elevated rights are needed, a single system confirmation prompt authorizes all service actions of that rule together.
- **Config backups**: rotate the latest 3 backups automatically; restore a full configuration from Settings.
- **Logs**: written by default to the `logs` folder next to the executable; change it in Settings → Log directory (leave empty to use the default).
- **Data follows the program folder**: configuration and settings (including UI language and theme) live in `config\rules.json` next to the executable; logs and diagnostics live in `logs\` next to it. No runtime data is written to the registry or `%LOCALAPPDATA%`.
- **One-click uninstall**: the **Uninstall** button under **Data & maintenance** in Settings removes startup entries, the background service and elevation task, configuration backups, logs and registry leftovers, and restores Windows startup items previously disabled by rules. After confirming, the app exits and you can delete the whole program folder.
- **Action chain**: after a rule triggers, run ordered steps — wait N ms, launch a program, start/stop a service, trigger another rule, or run a command; rule-to-rule triggers nest at most 8 levels and loops are rejected.
- **Quick log filters**: right-click any log row to filter **by this device** or **by this rule**; a filter bar appears at the top and **Clear filter** restores the full list.
- **Tray menu**: right-click the tray icon for **Show main window / Pause·Resume monitoring / Device status / Scenes / Exit**; the menu follows the UI language and the pause state stays in sync with the main window.
- **Themes & languages**: follow system / light / dark; 11 built-in UI languages — Simplified Chinese, Traditional Chinese, English, Japanese, Korean, German, French, Spanish, Italian, Brazilian Portuguese and Russian (restart the app for the language change to take effect).

### Getting Started

1. Extract the folder and run the main program — the background daemon starts automatically and stays in the tray.
2. Enable **Start automatically with Windows** in Settings so PlugOrbit silently stays in the tray at login without popping up the main window.
3. Open the **Devices** page to confirm your hardware is listed, then create your first rule as described above.

> Note: switching the interface language requires restarting the app. Language, auto-start and theme choices are remembered (stored in `config\rules.json`). On first run the program creates `config\` and `logs\` next to the executable.

### Donation

If PlugOrbit helps your workflow, you can support development here:

- Ko-fi: https://ko-fi.com/xiao_xia
- Payment QR code:

<img src="resources/wechat-reward.png" alt="Payment QR code" width="200" />

No features are paywalled; donations are completely optional.
