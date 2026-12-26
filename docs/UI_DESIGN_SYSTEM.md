# PlugOrbit UI 设计系统

> 适用范围：WinUI 3（C# / Windows App SDK）界面层 `src/ui/`。
> 技术路线由用户拍板：**保持 C# WinUI 3**（不迁移 C++/WinRT）；配色**使用系统 Fluent 资源**（任务书色值仅作参考，不硬编码）。

---

## 1. 设计原则

原生 Fluent、布局清晰、信息分层、合理留白、统一控件、操作直观。

- 不重写控件模板、不自绘、不引入第三方控件库。
- 所有视觉属性来自集中资源字典，页面不出现十六进制颜色、不重复写死间距/字号。
- 每个主要操作区域原则上只有一个 Accent 按钮，避免视觉竞争。

## 2. 资源字典与加载顺序

`src/ui/App.xaml` 的 `MergedDictionaries` 顺序即覆盖顺序，**XamlControlsResources 必须第一**：

| 顺序 | 字典 | 职责 | 行数 |
| --- | --- | --- | --- |
| 1 | `XamlControlsResources` | WinUI 3 原生 Fluent 控件样式 | — |
| 2 | `Themes/Colors.xaml` | 语义颜色别名（系统 Brush） | 47 |
| 3 | `Themes/Typography.xaml` | 字体层级 | 88 |
| 4 | `Themes/Spacing.xaml` | 间距 / 尺寸常量 | 49 |
| 5 | `Themes/ControlStyles.xaml` | 统一控件样式 | 138 |

> **WinUI 3 XAML 铁律（踩坑记录）**
> 1. `Style.BasedOn` **只能**用 `{StaticResource ...}`，用 `{ThemeResource ...}` 会触发 `WMC0141: Style BasedOn property must be a Style, not 'ThemeResourceExtension' object` 编译失败。
> 2. 语义色不要用 `SolidColorBrush Color="{ThemeResource XxxColor}"` 重建 —— 部分 Color key 在不同主题字典下类型不一致，会在 XAML 加载期 FailFast。正确做法是用 `<StaticResource x:Key="HlXxxBrush" ResourceKey="系统BrushKey" />` 直接别名系统 Brush。
> 3. XML 注释内不能出现连续 `--`（如分隔线 `-----`），否则 `WMC9999`。
> 4. `x:Double`（不是 `sys:Double`）定义 primitive 资源。

## 3. 颜色系统（Colors.xaml）

全部为系统 Brush 的语义别名，**零硬编码色值**：

| 语义 key | 系统 Brush | 用途 |
| --- | --- | --- |
| `HlContentBackgroundBrush` | `CardBackgroundFillColorDefaultBrush` | 卡片背景 |
| `HlSubtleBackgroundBrush` | `SubtleFillColorSecondaryBrush` | 次级背景 |
| `HlHoverBackgroundBrush` | `SubtleFillColorTertiaryBrush` | 悬停背景 |
| `HlSelectedBackgroundBrush` | `AccentFillColorSelectedTextBackgroundBrush` | 选中背景 |
| `HlPrimaryTextBrush` / `HlSecondaryTextBrush` / `HlTertiaryTextBrush` | `TextFillColor*Brush` | 三级文字 |
| `HlOnAccentTextBrush` | `TextOnAccentFillColorPrimaryBrush` | 强调色上的文字 |
| `HlDividerBrush` / `HlCardBorderBrush` / `HlControlBorderBrush` | `*StrokeColorDefaultBrush` | 描边 / 分隔 |
| `HlSuccessBrush` / `HlWarningBrush` / `HlErrorBrush` / `HlInfoBrush` | `SystemFillColor*Brush` | 状态语义色 |
| `Hl*SubtleBrush` | `SystemFillColor*BackgroundBrush` | 状态浅底（徽章） |
| `HlAccentBrush` / `HlAccentHoverBrush` / `HlAccentPressedBrush` | `SystemControlBackgroundAccentBrush` | 强调色 |

自动跟随 Light / Dark / 系统主题与用户强调色，无需页面参与。

## 4. 字体系统（Typography.xaml）

基于内建 TextStyle `BasedOn`（继承主题字体族与字号缩放）：

| Style | 字号 | 用途 |
| --- | --- | --- |
| `HlPageTitle` | 28 | 页面标题 |
| `HlPageSubtitle` | 13 | 页面副标题 |
| `HlSectionTitle` | 20 | 区域标题 |
| `HlCardTitle` | 15 | 卡片标题 |
| `HlBody` | 14 | 正文 |
| `HlTableText` | 13 | 表格 / 列表内容 |
| `HlCaption` | 12 | 辅助说明 |
| `HlMetric` | 32 | 仪表盘大数字 |
| `HlFieldLabel` | 13 | 表单字段标签 |

## 5. 间距系统（Spacing.xaml）

| 类别 | 资源 |
| --- | --- |
| 基础间距 | `HlSpaceXs` 6 / `HlSpaceSm` 8 / `HlSpaceMd` 12 / `HlSpaceLg` 16 / `HlSpaceXl` 24 / `HlSpaceXxl` 32 |
| 页面边距 | `HlPageMargin` 24 / `HlPageMarginTop` |
| 区域间距 | `HlSectionMargin` / `HlCardGapMargin` |
| 卡片内边距 | `HlCardPadding` 16 / `HlCardPaddingCompact` 12 / `HlCardHeaderPadding` |
| 控件间距 | `HlControlMargin` / `HlLabelMargin` / `HlIconTextGap` |
| 控件尺寸 | `HlControlHeight` 36 / `HlTitleBarHeight` 40 / `HlStatusDotSize` 10 |

## 6. 控件样式（ControlStyles.xaml）

| Style | TargetType | 说明 |
| --- | --- | --- |
| `HlCard` / `HlCardCompact` | Border | 单一背景 + 1px 描边，圆角来自 `ControlCornerRadius` |
| `HlDivider` | Rectangle | 1px 分隔线 |
| `HlButton` / `HlPrimaryButton` | Button | 基于 `DefaultButtonStyle` / `AccentButtonStyle` |
| `HlCompactButton` / `HlDangerButton` | Button | 紧凑 / 错误色前景 |
| `HlTextBox` / `HlComboBox` / `HlNumberBox` | 输入控件 | 统一 36px 最小高度 |
| `HlBadgeBase` + `HlBadgeSuccess/Warning/Error/Info` | Border | 状态徽章 |
| `HlStateDot` | Ellipse | 设备连接状态圆点 |
| `HlListRow` | Border | 列表行（底部分隔线） |
| `HlExpander` | Expander | 分组设置 |
| `HlInfoBar` | InfoBar | 提示条 |

兼容别名 `CardStyle` / `ToolButtonStyle` / `ToolPrimaryButtonStyle` / `ToolCompactButtonStyle` 保留指向 `Hl*`，供未迁移页面使用；**新页面一律使用 `Hl*` 命名**。

## 7. 窗口框架

`MainWindow.xaml`：统一 `NavigationView`，`PaneDisplayMode=Left`，`OpenPaneLength=220`。

- 主导航（MenuItems）：概览 / 设备 / 自动化规则 / 应用 / 日志。
- 底部固定（FooterMenuItems）：设置 / 关于。
- 默认窗口 1200×800、最小 1000×650（逻辑像素，`MainWindow.xaml.cs` 用 `GetDpiForWindow` 换算为物理像素）。
- Mica 背景（`MicaBackdrop`），标题栏扩展内容 + 自定义拖拽区。
- 导航实现：`NavigateTo(tag)` 同步选中项并**显式调用** `ContentFrame.Navigate` —— 不能只设置 `SelectedItem` 依赖 `SelectionChanged`，因为对已选中项重复赋值不会触发事件，会导致 Frame 空白（已修复）。

## 8. 测试钩子（生产不设变量，行为不变）

| 环境变量 | 作用 |
| --- | --- |
| `HL_UI_PAGE` | 启动即切到指定页 Tag（OverviewPage / DevicePage / RulePage / ApplicationPage / LogPage / SettingsPage / AboutPage / RuleEditorPage） |
| `HL_UI_TAB` | 规则编辑器指定选项卡（conditions / apps / disconnect），配合 `HL_UI_PAGE=RuleEditorPage` |
| `HL_UI_EDITOR` | 兼容旧钩子（延迟打开编辑器） |
| `HL_UI_DRYRUN` | 设为 `1` 时规则页自动打开试运行报告，供截图验收 |

截图工具：`scripts/acceptance/Capture-Ui.ps1`（`-Page` / `-Tab` / `-Exe` / `-OutDir`），纯 PowerShell，不依赖 Python。
