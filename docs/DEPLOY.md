# 部署说明

> 当前架构：WinUI 3 主程序 + C++ daemon。部署单位是**整个 `release\` 文件夹**，不是单个 EXE。

## 便携部署（推荐）

把 `release\` 整个目录复制到目标位置即可，保持目录内文件相对关系不变：

```text
release/
├── PlugOrbit.exe          # 用户入口：WinUI 3 主程序
├── PlugOrbit.Daemon.exe   # 后台托盘服务
├── PlugOrbit.Prompt.exe   # 自绘确认弹窗（动作执行前询问 / 服务提权确认）
├── PlugOrbit.ico
├── PlugOrbit.pri          # XAML 资源索引，缺失会启动崩溃
├── WindowsAppSDK.dll 等运行时 DLL
├── config/                      # 首次运行自动创建（全部设置随 exe 同级）
│   ├── rules.json               # 用户配置（规则 + settings；首次运行可不存在）
│   ├── rules.json.bak*          # 自动备份（轮转保留 3 份）
│   └── rules.default.json       # 回退模板（卸载时保留）
└── logs/                        # 首次运行自动创建（运行日志与诊断文件）
    ├── hardware-launcher-YYYYMMDD.log   # daemon 运行日志（设置页可改目录；留空即此目录）
    ├── tray-trace.log / daemon-ipc.log  # 托盘与 IPC 诊断
    └── ui-*.log / ui.takeover / daemon.stop-requested
```

界面语言与主题保存在 `config\rules.json` 的 `settings.language`（`auto` / `zh-CN` / `en-US`）与 `settings.theme`，不再读写注册表；诊断文件同样落在 `logs\`，不再写 `%LOCALAPPDATA%\PlugOrbit`。

主程序为自包含（self-contained）WinUI 3 应用，不需要目标机器安装 .NET 或 Windows App SDK 运行时。仍然依赖 Windows 系统 DLL 与 WinUI 3 的系统组件。

不要单独复制 `PlugOrbit.exe`；`.pri`、`.ico`、运行时 DLL、同目录 daemon 缺失都会导致功能异常或启动失败。

## 启动与托盘

1. 双击 `release\PlugOrbit.exe`。
2. 主程序探测 `\\.\pipe\PlugOrbit.Ipc`；若 daemon 未运行，自动拉起同目录的 `PlugOrbit.Daemon.exe`。
3. 关闭主窗口后 daemon 继续在托盘运行；托盘菜单的「打开主界面」可再次唤起主程序。
4. 只有从 daemon 托盘菜单选择「退出程序」才会真正结束后台服务。
5. IPC 不可达时 UI 会显示 Demo 数据；Windows 启动项扫描仍由 UI 本地真实执行。

## 随 Windows 启动

设置页 → 常规 → 登录后启动，会写入：

```text
HKCU\Software\Microsoft\Windows\CurrentVersion\Run
    PlugOrbit = "<release>\PlugOrbit.exe" --minimized
```

写入的是主程序路径并以 `--minimized` 启动：登录后静默常驻托盘，不弹主窗口；主程序再探测/拉起同目录的 daemon。关闭该开关会删除此值。该值只管理「指向当前 exe」的自启动项，另一安装实例仍存在时不改写。

转移现有启动项时，规则编辑器会把原启动项禁用，由设备规则接管；取消编辑或点击「恢复 Windows 启动项」时还原。

## 启动项支持范围

| 类别 | 支持情况 | 说明 |
| --- | --- | --- |
| 自身自启动 | 支持 | HKCU Run，值为 daemon 完整路径 |
| 注册表启动项 | 支持 | HKCU / HKLM 的 `Run`、`RunOnce` |
| 开始菜单启动文件夹 | 支持 | 当前用户与公共启动文件夹中的 `.lnk`；由 UI 通过 WScript.Shell 解析目标、参数与工作目录 |
| 任务计划程序 | 暂不支持 | 仅保留类型定义，未实现枚举与禁用 |
| 已转移至设备关联 | 支持 | 原项禁用，来源标记由规则接管 |

禁用采用 Windows 标准可逆方式：写 `Explorer\StartupApproved\Run` / `StartupApproved\StartupFolder` 的 12 字节二进制标记（首字节 `03` 禁用、`02` 启用），不重命名注册表值或 `.lnk` 文件，与任务管理器「启动」页一致。HKLM 项的启停需要管理员权限；旧版遗留的 `DISABLED_` 前缀项会在禁用/恢复时自动还原为原名。

## 配置文件

- 运行时目录：`release\config\rules.json`（或 `HL_CONFIG_DIR` 指定的目录）。
- 源码模板：`config\rules.json` / `config\rules.default.json`。构建脚本只同步 `rules.default.json`，不会覆盖运行时已修改的 `rules.json`。
- 写入：临时文件 + 原子替换，备份轮转保留 `.bak`、`.bak.1`～`.bak.3`；设置页「从备份还原」可把任一备份导入并落盘。
- 导入/导出：设置页提供入口；导入前校验，版本不兼容拒绝覆盖。
- 隔离：`HL_CONFIG_DIR` 环境变量可把配置目录指向临时目录，验收脚本用它避免污染用户真实配置。

## 多语言与主题

- 语言资源：`src\ui\Strings\<culture>\Resources.resw`，构建时按 `lang\<culture>\Resources.resw` 复制到输出目录，由 `L10n` 直接读取（非打包 WinUI 3 不走 MRT/PRI）。
- 内置 11 种语言：`zh-CN` 简体中文、`zh-TW` 繁體中文、`en-US` English、`ja-JP` 日本語、`ko-KR` 한국어、`de-DE` Deutsch、`fr-FR` Français、`es-ES` Español、`it-IT` Italiano、`pt-BR` Português (Brasil)、`ru-RU` Русский；设置页可切换，切换后重启生效。
- 词条生成与校验：`scripts/build_l10n_packs.py`（带磁盘缓存的增量翻译生成），`scripts/acceptance/check_l10n.py`（11 套键集对称、非中文无 CJK、占位符一致、源码覆盖）。
- 主题：跟随系统 / 浅色 / 深色，设置页即时预览，保存后生效。
- 所选语言文件缺失或损坏时 UI 回退 `en-US`（不回退中文原文），不会因此崩溃。

## 卸载

推荐使用设置页「数据与维护」→「卸载」按钮（需二次确认）：

1. 先让 daemon 以「不保存配置」的方式退出（`system.quit` 携带 `save_config=false`，退出流程跳过写盘），未退出时按进程可执行路径匹配本目录的 `PlugOrbit.Daemon.exe` 强制结束。
2. 恢复被规则转移（处于禁用状态）的 Windows 启动项，写回 `StartupApproved` 启用标记（MSIX 启动项不代管，需到系统「设置 → 应用 → 启动」开启）。
3. 删除自身自启动：只清指向当前 exe 的 `Run\PlugOrbit`、旧值 `Run\HardwareLauncher`（指向本目录或已失效时）以及 `StartupApproved\Run\PlugOrbit`。
4. 删除免 UAC 提权计划任务 `PlugOrbit.AdminLaunch`（若存在）。
5. 删除 `config\` 下的 `rules.json` 及 `.bak*` / `.tmp` / 损坏副本 / 旧 `settings.json`（保留 `rules.default.json`）。
6. 删除 `logs\` 下所有 `.log` 与标记文件（`daemon.stop-requested`、`ui.takeover`），以及自定义日志目录中的 `hardware-launcher-*.log`；清理旧版 `%LOCALAPPDATA%\PlugOrbit`。
7. 删除旧注册表键 `HKCU\SOFTWARE\PlugOrbit`。
8. 应用退出。任何无法删除/恢复的项会在退出前弹窗列出，随后可直接删除整个程序文件夹。

手工兜底（按钮不可用时按顺序执行）：

1. daemon 托盘菜单 → 退出程序（结束所有 `PlugOrbit*.exe`）。
2. 删除 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\PlugOrbit`（以及 `StartupApproved\Run\PlugOrbit`）。
3. 若转移过启动项，在规则编辑器中逐条恢复，或清除 `Explorer\StartupApproved` 下对应禁用标记（首字节改为 `02`）。
4. 删除 `%USERPROFILE%\AppData\Local\PlugOrbit`（旧版诊断目录）与 `HKCU\SOFTWARE\PlugOrbit`。
5. 若开启过「以管理员身份运行」，在设置页关闭开关，或在注册计划任务中删除 `PlugOrbit.AdminLaunch`。
6. 删除整个 `release\` 目录即可；配置与日志随目录一起移除。
