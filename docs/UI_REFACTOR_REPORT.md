# PlugOrbit — 全局 UI 视觉与布局重构 · 交付报告

> 对应任务：《PlugOrbit — 全局 UI 视觉与布局重构任务》
> 完成日期：2026-12-21
> 技术路线：C# WinUI 3 / Windows App SDK（用户拍板保持，不迁移 C++/WinRT）
> 配色：系统 Fluent 资源（用户拍板，任务书色值仅作参考）

---

## 1. 交付内容总览

| 交付物 | 状态 |
| --- | --- |
| 完整 Design System（颜色/字体/间距/控件样式） | ✅ `src/ui/Themes/*.xaml` + `docs/UI_DESIGN_SYSTEM.md` |
| 统一 NavigationView 主窗口框架 | ✅ `src/ui/MainWindow.xaml(.cs)` |
| Overview 仪表盘页 | ✅ 真实 IPC 数据 |
| Devices 设备页 | ✅ 搜索/筛选/真实设备列表 |
| Automation Rules 规则列表页 | ✅ 搜索/状态筛选/新建入口 |
| 规则编辑器（多步骤 + 嵌套条件树） | ✅ 三个阶段选项卡全部可用 |
| Applications / Event Logs / Settings / About | ✅ 全部重构并验收 |
| 全页面截图 | ✅ `artifacts/screenshots/final/`（10 张） |
| 控件复用说明 | ✅ 见本文第 5 节 + 设计系统文档 |
| 编译运行结果 | ✅ 本文第 3 节 |
| 已知问题清单 | ✅ 本文第 6 节 |

## 2. 分阶段执行记录

### Phase 1 — 设计系统
建立 4 个资源字典，App.xaml 按顺序合并；建立统一 NavigationView 主窗口（左侧 220px 导航、顶部 5 项、底部 Settings/About）；窗口尺寸按 DPI 换算（1200×800 默认 / 1000×650 最小）。**编译通过 + 截图验收。**

### Phase 2 — Overview / Devices / Rules 列表
三个页面迁移到 `Hl*` 设计系统，真实 IPC 数据加载。**编译通过 + 逐页截图验收通过。**

### Phase 3 — 规则编辑器
三选项卡结构（触发条件 / 启动程序 / 断开策略）完整可用：
- **触发条件**：AND / OR / NOT 嵌套条件树，可添加设备叶子、条件组、删除、上移/下移；支持手输未连接设备 ID。
- **启动程序**：多程序列表 + 详情表单（路径/工作目录/参数/多实例策略/延迟/启动标志）+ 从 Windows 启动项导入 + 恢复。
- **断开策略**：Keep Running / Close / No Action / Custom Action + 宽限期 + 强制结束 + 自定义动作。
- 全部样式迁移到 `Hl*`，硬编码 `#EF5350` 替换为 `HlErrorBrush`。
**编译通过 + 三选项卡逐页截图验收通过。**

### Phase 4 — Applications / Logs / Settings / About
- Applications：应用列表与高级设置（空态由真实数据驱动）。
- Event Logs：现代化日志列表 + 级别筛选。
- Settings：Expander 分组设置（常规 / 外观与监控 / 日志 / 数据与维护），工作副本 + 保存/放弃 + 主题即时预览。
- About：版本/架构/Daemon 连接状态。
**编译通过 + 逐页截图验收通过。**

### Phase 5 — 全量验收
见本文。

### 补充：规则编辑页布局优化（用户专项任务）

按用户「只优化布局/对齐/间距/空间分配，不改业务逻辑、不换风格」要求，重写 `RuleEditorPage.xaml`：

- **顶部**：操作栏独立（「编辑规则」靠左、取消/保存靠右，统一 36px 高）；规则名称/启用/优先级放入统一 Grid（标签行 + 输入行垂直对齐，列宽 2.4* / Auto / 120），描述独占一行。
- **中间空间分配（核心修复）**：删除原 `PanelConditions` 的 `* + 340` 固定列（表单被钉在最右、中间大片空白），改为纵向单列布局铺满剩余宽度；NavigationView 保持 180px；内容区用 ScrollViewer，内容左对齐。
- **触发条件（纵向）**：条件组卡片（组名 + CmbLogic）→ 条件卡片（CmbDevice + CmbState 等宽）→ 条件列表（240px，空态居中）→ 操作栏（添加类靠左、删除/上移/下移靠右）→ 底部提示条。
- **启动程序 / 断开策略**：左列表 360px + 右详情表单自适应；按钮 `MinWidth=0` 避免窄列截断；断开策略表单左对齐、卡片铺满。
- **间距规范**：页面边距 24、区域 20、卡片内 16、控件 12、标签输入 6、输入/按钮高 36px。

**约束验证**：46 个 x:Name、22 个事件处理器全部保留；code-behind 零修改；编译 0 警告 0 错误。
**验收**：三选项卡 + 最小窗口 1000×650（`--size`）截图，无空白/挤压/截断/重叠；见 `artifacts/screenshots/layout-opt/`。

## 3. 编译与运行结果

| 项 | 值 |
| --- | --- |
| SDK | .NET 11.0.101 |
| 目标框架 | `net10.0-windows10.0.19041.0` |
| 构建方式 | `dotnet build PlugOrbit.UI.csproj -c Release -v:m` |
| 最终结果 | **生成成功，0 警告，0 错误** |
| 界面 EXE | `release/PlugOrbit.exe` |
| Daemon | `release/PlugOrbit.Daemon.exe` |
| 运行验证 | 启动后进程常驻（PID 稳定，约 160MB），`logs\ui-crash.log` 完整走完 `OnLaunched → language → service → window → activated`，无崩溃 |

### 本次修复的关键缺陷

1. **启动崩溃**（`Microsoft.UI.Xaml.dll` 0xc000027b / `combase.dll` E_NOINTERFACE）：
   根因是调试期把 `Style.BasedOn` 从 `{StaticResource}` 改为 `{ThemeResource}` —— WinUI 3 中 `BasedOn` 只接受 StaticResource，导致 `WMC0141` 编译失败，`release/` 里实际是旧 exe 造成的假象。恢复 `BasedOn="{StaticResource}"` 后编译与运行均正常。
2. **主内容区空白**：`NavigateTo()` 只设置 `NavView.SelectedItem` 依赖 `SelectionChanged` 驱动导航，但对已选中项重复赋值不触发事件，导致 `ContentFrame.Navigate` 从未调用。改为显式调用 `NavigateToPage()`，并加入 `_syncingSelection` 防止回环。
3. **构建警告**：移除 IpcLauncherService 中永不赋值的 `_disposed` 字段（进程生命周期单例，管道关闭即退出监听线程），最终 0 警告。

## 4. 全页面截图清单

目录：`artifacts/screenshots/final/`，全部 1500×1000 物理像素（125% DPI，逻辑 1200×800）。

| 文件 | 页面 | 关键证据 |
| --- | --- | --- |
| `OverviewPage.png` | 概览 | 4 台在线设备（含真实 VID/PID）、Daemon 已连接、监控正常 |
| `DevicePage.png` | 设备 | 多台真实 USB/蓝牙/显示器设备，VID/PID/最后可见时间 |
| `RulePage.png` | 自动化规则 | 空态 + 新建入口（当前无规则，真实数据） |
| `RuleEditor-conditions.png` | 编辑器·触发条件 | AND/OR/NOT 条件树、设备/状态编辑面板 |
| `RuleEditor-apps.png` | 编辑器·启动程序 | 多程序表单、策略、延迟、启动标志 |
| `RuleEditor-disconnect.png` | 编辑器·断开策略 | 断开动作、宽限期、自定义动作 |
| `ApplicationPage.png` | 应用 | 应用列表空态 |
| `LogPage.png` | 日志 | 日志列表 + 级别筛选 |
| `SettingsPage.png` | 设置 | 四组 Expander 分组设置 |
| `AboutPage.png` | 关于 | 架构信息 + Daemon 连接状态 |

## 5. 控件复用说明

**原则**：页面不写死颜色/字号/间距，一律引用 Design System key；新增页面先查 `docs/UI_DESIGN_SYSTEM.md` 是否有现成样式。

- **卡片**：`<Border Style="{StaticResource HlCard}">`（紧凑用 `HlCardCompact`）。
- **按钮**：主要操作 `HlPrimaryButton`，次要 `HlButton`，工具栏 `HlCompactButton`，危险操作 `HlDangerButton`。
- **文字**：标题 `HlPageTitle` / `HlSectionTitle` / `HlCardTitle`，正文 `HlBody`，表格 `HlTableText`，说明 `HlCaption`，大数字 `HlMetric`。
- **状态色**：语义色用 `HlSuccessBrush` / `HlErrorBrush` 等，徽章用 `HlBadge*`，状态点用 `HlStateDot`。
- **间距**：页面边距 `HlPageMargin`，卡片内边距 `HlCardPadding`，控件间距 `HlSpace*`。
- **分组设置**：`HlExpander`；提示条 `HlInfoBar`。
- **兼容别名**：`CardStyle` / `ToolButtonStyle` 等仅作历史兼容，新代码禁止使用。

## 6. 已知问题清单

| # | 问题 | 影响 | 处理建议 |
| --- | --- | --- | --- |
| 1 | 非交互会话下屏幕 DC 拷贝（`CopyFromScreen` / GDI `BitBlt`）不可用 | 无法用屏幕抓取截图 | 已改用 `PrintWindow(PW_RENDERFULLCONTENT)`，见 `Capture-Ui.ps1` |
| 2 | `PrintWindow` 对 WinUI 3 偶发返回缓存帧 | 截图可能是旧画面 | 截图工具强制重启进程 + `HL_UI_PAGE` 钩子；验收以强制重启后的新帧为准 |
| 3 | Overview 页设备较多时，底部「快捷操作」区需滚动 | 无功能影响 | 已用 `ScrollViewer`，属预期行为 |
| 4 | 规则/日志/应用列表当前为空 | 数据为空，非 UI 缺陷 | 取决于 daemon 是否已有配置；UI 正确显示空态 |
| 5 | 规则编辑器条件树使用 `TreeView` + `Dictionary<TreeViewNode, ConditionNode>` 映射（WinUI 3 TreeViewNode 无 Tag 属性） | 无 | 已封装，见 `RuleEditorPage.xaml.cs` |

> 以上均为环境/数据/预期行为类说明，无阻碍交付的功能缺陷。

## 7. 复现方式

```bat
rem 推荐：统一构建（daemon + UI + release 同步 + 冒烟）
build-all.bat

rem 或仅构建 UI
build-ui.bat

rem 运行
cd release
PlugOrbit.exe

rem 逐页截图验收（脚本自行关闭并拉起主程序）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Capture-Ui.ps1 -OutDir artifacts\screenshots -Page OverviewPage
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\acceptance\Capture-Ui.ps1 -OutDir artifacts\screenshots -Page RuleEditorPage -Tab apps
```
