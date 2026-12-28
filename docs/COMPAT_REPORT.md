# Windows 10 / 11 兼容性报告（历史模板 / 待按当前架构验证）

> **状态说明**：下列「Common Controls v6 / 注册表主题 / DWM 圆角」等条目来自旧 D2D 自绘 UI。
> 当前 UI 使用 WinUI 3 系统 Fluent 资源与 MicaBackdrop，主题与视觉降级行为由 Windows App SDK 决定；
> 需重新真机验证。本文保留为历史对照，不作为当前验收标准。

## 目标平台

- Windows 10 x64（19045 / 22H2 及更新）
- Windows 11 x64（22H2 及更新）

## 兼容性设计

| 特性 | Windows 10 | Windows 11 | 说明 |
|------|-----------|-----------|------|
| 核心功能（设备监控/规则/进程/托盘） | 完整 | 完整 | 使用通用 Win32 API |
| Common Controls v6 视觉 | 支持 | 支持 | manifest 声明 |
| Light / Dark 主题 | 支持 | 支持 | 注册表 + DWM 沉浸式颜色 |
| Mica 背景 | 不支持（自动降级） | 支持 | DWMWA_SYSTEMBACKDROP_TYPE，失败静默忽略 |
| 系统圆角 | 不支持（自动降级） | 支持 | DWMWA_WINDOW_CORNER_PREFERENCE |
| DPI 100%–200% | 支持 | 支持 | PerMonitorV2 manifest + WM_DPICHANGED |
| 蓝牙 API | 支持 | 支持 | BluetoothGetDeviceInfo / 设备接口通知 |
| 显示器 EDID | 支持 | 支持 | 注册表 EDID + EnumDisplayDevices |
| SetupAPI / CM API | 支持 | 支持 | 设备枚举与物理分组 |

## 验证状态（待真机填写）

- [ ] Windows 10 22H2：安装、启动、设备识别、规则触发、托盘
- [ ] Windows 11 22H2：同上 + Mica / 圆角视觉
- [ ] 明暗主题切换
- [ ] 各 DPI 缩放档位

## 已知限制

- New Instance 策略不能突破程序自身的单实例限制（如某些程序强制单实例）。
- 任务计划程序启动项枚举依赖 `schtasks.exe`，为低频查询，不作为高频监控。
- 显示器逻辑禁用与物理断开发生在某些驱动上时可能表现一致，规则按"活动显示器集合"判断。

## 改名迁移（HardwareLauncher → PlugOrbit，2026-12-22）

程序全量改名后的用户可见变化与迁移行为：

| 项目 | 旧值 | 新值 | 迁移 |
|------|------|------|------|
| 主程序 | `HardwareLauncher.exe` | `PlugOrbit.exe` | 全新目录布局，无迁移 |
| 后台服务 | `HardwareLauncher.Daemon.exe` | `PlugOrbit.Daemon.exe` | 任务管理器显示名 = FileDescription「PlugOrbit Daemon」 |
| 命名管道 | `\\.\pipe\HardwareLauncher.Ipc` | `\\.\pipe\PlugOrbit.Ipc` | 新旧版本不能互通（同机共存会各自拉起 daemon，建议卸载旧版） |
| 单实例互斥体 | `HardwareLauncher.Daemon.Mutex` | `PlugOrbit.Daemon.Mutex` | 无需迁移 |
| 开机自启（注册表 Run） | 值名 `HardwareLauncher` | 值名 `PlugOrbit` | daemon 启动时一次性迁移：旧值存在且新值不存在 → 按新 exe 路径写新值并删旧值 |
| 数据目录 | `%LOCALAPPDATA%\HardwareLauncher` / `%LOCALAPPDATA%\PlugOrbit` | exe 同级 `config\` 与 `logs\` | 运行期数据全部随 exe；旧目录仅在卸载时清理，不再写入 |
| 配置目录 | exe 旁 `config\` | 不变 | 配置跟 exe 走，天然无迁移 |
| 便携工具链路径 | `D:/HardwareLauncher/tools` | 首选 `D:/PlugOrbit/tools` | build.bat 保留旧路径回退，改名不破坏构建 |

已知偏差登记：

- 界面语言与主题现保存在 exe 同级 `config\rules.json` 的 `settings.language` / `settings.theme`，旧注册表键 `SOFTWARE\HardwareLauncher\UI` / `SOFTWARE\PlugOrbit\UI` 不再读写（缺键按 `auto`/`system` 处理，卸载时清理旧键）。
- 旧版本自启动注册表值指向的旧 exe 在改名后不存在，若手动删除了新值又保留旧值会出现「开机自启失效」表象——daemon 的迁移逻辑会自动清理旧值。
