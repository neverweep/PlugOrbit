# 部署说明

> 当前架构：WinUI 3 主程序 + C++ daemon。部署单位是**整个 `release\` 文件夹**，不是单个 EXE。

## 便携部署（推荐）

把 `release\` 整个目录复制到目标位置即可，保持目录内文件相对关系不变：

```text
release/
├── PlugOrbit.exe          # 用户入口：WinUI 3 主程序
├── PlugOrbit.Daemon.exe   # 后台托盘服务
├── PlugOrbit.ico
├── PlugOrbit.pri          # XAML 资源索引，缺失会启动崩溃
├── WindowsAppSDK.dll 等运行时 DLL
└── config/
    ├── rules.json                # 用户配置（首次运行可不存在）
    └── rules.default.json        # 回退模板
```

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
    PlugOrbit = "<release>\PlugOrbit.Daemon.exe"
```

写入的是 daemon 路径，因此登录后就地建立设备监控与 IPC 服务，需要界面时再从托盘打开。关闭该开关会删除此值。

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

- 语言资源：`src\ui\Strings\zh-CN\Resources.resw` 与 `src\ui\Strings\en-US\Resources.resw`，设置页可切换。
- 主题：跟随系统 / 浅色 / 深色，设置页即时预览，保存后生效。
- 资源缺失时 UI 会回退到内置文案，不会因此崩溃。

## 卸载

1. daemon 托盘菜单 → 退出程序。
2. 若开启过自启动，删除 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\PlugOrbit`。
3. 若转移过启动项，在规则编辑器中逐条恢复，或清除 `Explorer\StartupApproved` 下对应的禁用标记（首字节改为 `02`）。
4. 删除整个 `release\` 目录即可；配置与日志随目录一起移除。
