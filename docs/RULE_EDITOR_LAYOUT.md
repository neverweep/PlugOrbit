# 规则编辑器布局层级清单（v1.8.0）

> 用途：AI / 人工分析排布合理性。骨架来自 `RuleEditorPage.xaml`（1861 行），显隐逻辑来自 `RuleEditorPage.xaml.cs`（4687 行）。
> x:Name 前缀约定：`Panel*` = 面板容器｜`Btn*` = 按钮｜`Txt*` = 文本/输入｜`Cmb*` = 下拉｜`Chk*` = 复选｜`*List` / `*Tree` = 列表。

## 一、页面骨架（三级）

```
RuleEditorPage
├─ Row 0 顶部区
│  ├─ EditorToolbar (HlEditorToolbar 控件)
│  │   ├─ BtnUndo 撤销 / BtnRedo 重做（轻量图标）
│  │   ├─ BtnDryRunDraft 试运行草稿
│  │   └─ BtnCancel 取消 │ BtnSave 保存（主按钮，右侧）
│  └─ 基础信息紧凑栏：规则名称 TxtName / 描述 TxtDescription（展开 ExpDescription）
└─ Row 1 主体区
   ├─ EditorNav (NavigationView, 左 180px)  ← 二级页签
   │   ├─ 规则总览   Tag=overview
   │   ├─ 触发条件   Tag=conditions
   │   ├─ 启动执行链 Tag=start
   │   ├─ 停止执行链 Tag=stop
   │   └─ 执行策略   Tag=execution
   └─ EditorScroll (ScrollViewer) > 内容 Grid（14 行，每面板独占一行，Collapsed 行高为 0）
       ├─ Row 0  PanelOverview       总览树
       ├─ Row 1  PanelStart          启动执行链（列表）
       ├─ Row 2  PanelStopChain      停止执行链
       ├─ Row 3  PanelConditions     触发条件（列表 + 编辑页）
       ├─ Row 4  PanelItemTypePicker 类型选择页（新建流）
       ├─ Row 5  PanelAppsPage       程序编辑页
       ├─ Row 6  PanelServicesPage   服务编辑页
       ├─ Row 7  PanelActionsPage    动作编辑页
       └─ Row 8  PanelExecution      执行策略
```

页面级 Resources（全页共享）：链/条件通用**行模板**（多选框 + 文本 + 拖动把手 + 行尾「⋯」菜单 RowMenuButton_Click：编辑/删除/禁用/启用/移入条件组）、总览行模板（展开箭头 OverviewExpand_Click）。

## 二、各页签内部层级与按钮功能

### 1. 规则总览（Row 0）
- OverviewList 层级树（规则 → 条件 → 链 → 条目，缩进展开）
- 行点击 OverviewList_ItemClick → `SelectTab(row.NavigateTag)` **跳转到对应页签**（总览是导航枢纽，不直接编辑）

### 2. 触发条件（Row 3，Grid：列表 CondListView / 编辑页 CondEditViewHost 互斥）
- **CondListView 列表态**
  - 根组逻辑 CmbRootLogic（整条规则判断入口，直接可见可改）
  - 按钮条（列表上方）：新建条件 BtnAddLeaf / 新建条件组 BtnAddGroup / 编辑所选 BtnEditCond
  - 批量条 CondSelectionBar（HlBatchToolbar，选中才出现）：全选 / 移入条件组 BtnBatchMoveToGroup / 批量禁用 / 批量启用 / 批量删除 / 取消选择
  - ConditionTree 条件列表（平铺缩进展示嵌套组 + 拖动把手重排）＋ 空态 TxtNoCondition
  - 排除条件卡（只否决不触发）：清空排除 BtnClearExclusions / ExclusionList / ExclSelectionBar / 空态 TxtNoExclusion
- **CondEditView 编辑页**（BtnAddLeaf/BtnAddGroup/BtnEditCond 均进入）
  - 标题行：TxtCondFormTitle + 取消编辑 BtnCondCancel / 保存 BtnCondSave（右上）
  - 设备形态：CmbDevice 设备选择 / PanelDeviceId 手输 Id / PanelAttr 属性匹配
  - 事件源形态 PanelSource（6 子面板按类型切换）：PanelSourceProcess 进程 / Window 窗口 / Schedule 定时 / Power 电源 / Session 会话 / Service 服务
  - 启动策略（随条件保存，绑定设备/设备组条件）

### 3. 启动执行链（Row 1，StackPanel）
- 标题 + 说明
- **管理工具栏（列表上方，WrapPanel 自适应换行）**：
  - 新建 BtnChainAdd → **进入 Row 4 类型选择页**（三选一）
  - 编辑所选 BtnChainEdit → 按选中项类型直接进对应编辑页
  - 上移 BtnChainUp / 下移 BtnChainDown
  - 从启动项导入 BtnAppImport / 恢复自启动 BtnAppRestore
- StartChainList 统一列表（单层卡片）＋ 空态 TxtNoStartChain（不含新建按钮）
- 批量条 ChainSelectionBar：全选 / 批量禁用 / 批量启用 / 批量删除 / 取消选择

### 4. 类型选择页（Row 4，新建流中间页）
- 标题「选择要添加的类型」
- BtnPickApp 程序 / BtnPickSvc 服务 / BtnPickAction 动作·流程控制（Tag=app/svc/action 分流）
- 选完进入对应编辑页（Row 5/6/7）；取消/返回回列表

### 5. 程序编辑页（Row 5）
- 标题行：TxtAppFormTitle + 取消编辑 BtnAppCancel / 保存 BtnAppSave（右上）
- 基础设置：名称 / 多实例策略 / 程序路径 + 浏览 BtnAppBrowse
- 高级设置 Expander（默认折叠）：工作目录 + BtnWdBrowse / 命令行参数 / 启动延迟 / 窗口模式（ChkAppHidden 最小化、ChkAppAdmin 管理员、ChkAppWait 等待完成、ChkAppAskUser 询问用户）
- 停止策略（本程序独享）：AppDisc_Changed 单选组 → 决定停止链自动投影内容

### 6. 服务编辑页（Row 6）
- 标题行 + BtnSvcCancel / BtnSvcSave（右上）
- 服务名 TxtSvcName / 状态 TxtSvcState / 连接动作 / 断开动作 / ChkSvcAskUser 询问用户

### 7. 动作·流程控制编辑页（Row 7）
- 标题行：TxtActionFormTitle + BtnActionCancel / BtnActionSave（右上）
- 步骤类型 CmbActionKind（表单内切换，8 种）→ 对应参数面板（互斥显隐）：
  - PanelActionWait 等待（TxtActionDelayMs）
  - PanelActionApp 启动程序（CmbActionApp）
  - PanelActionSvc 服务控制（启停 + ChkActionSvcWait 等待状态）
  - PanelActionSvcStartType 修改服务启动类型
  - PanelActionRule 触发规则（CmbActionRule）
  - PanelActionCmd 执行命令（命令行/超时/ChkActionCmdWait·Capture·PowerShell）
  - PanelActionAudio 音频（端点/音量/ChkActionAudioMute·Render）
  - PanelActionFile 文件操作（CmbActionFileOp + 源/目标 + 覆盖/建目录）
  - 各类型均带 ChkAction*Ask「执行前询问」开关（危险动作风险标注）

### 8. 停止执行链（Row 2，StackPanel）
- 标题 + 说明（停止链语义 + 与启动链的关系）
- **自动投影区（只读卡）**：标题「停止时自动包含的动作」＋ 徽章「自动生成，不可修改」
  - StopInheritedList（MaxHeight 220 内滚）＋ 空态 TxtNoStopInherited
- **管理按钮（WrapPanel，列表上方）**：新建 BtnStopStepAdd / 编辑所选 BtnStopStepEdit / 删除所选 BtnStopStepDelete
  - 新建/编辑均**直接进动作编辑页 Row 7**（无类型选择页，类型在表单 CmbActionKind 切）
- 附加项目卡（单层）：ChkStopParallel 并行执行开关 / StopChainList / 空态 TxtNoStopChain

### 9. 执行策略（Row 8）
- 卡片「规则级执行策略」：说明（作用整条规则，与程序级相互独立）
- 触发与执行限制（WrapPanel 折行 5 输入框）：触发延迟 / 冷却时间 / 重连宽限 / 次数上限 / 周期重执行（毫秒，0=不限制）
- 恢复与异常处理说明条（解释后三项语义）
- 时间窗：ChkExecTimeWindow 开关 → ExecTimeWindowPanel（开始/结束 TxtExecTimeStart·End + 适用日 ChkExecDayMon…Sun 七复选）

## 三、全局浮层（不占布局）
- EditorDrawer（HlEditorDrawer）：右侧编辑抽屉（总览行双击等入口）
- ToastBorder/ToastDot/ToastText：底部操作反馈与校验错误浮层

## 四、显隐状态机（xaml.cs 控制的换页关系）

```
SelectTab(tag)            ← EditorNav 选择 / 总览树点击 / 代码跳转
  overview|conditions|start|stop|execution → 五面板互斥显隐
  切页时：编辑态未保存 → ExitEditView + Toast「已退出编辑并放弃未保存的更改」
  类型选择页开着 → LeaveItemTypePicker 复位

EnterView / ExitEditView  ← 列表态 ↔ 编辑页换页（v1.8.0 全页化）
  进入：HideListPanelFor(mode) 隐藏当前页签列表面板 → 编辑页 Host 三层包装展开
  退出：RestoreListPanelFor(mode) 恢复列表面板

新建流（启动链）：BtnChainAdd → EnterItemTypePicker(Row4) → BtnPickItemType → ShowEditHost(编辑页)
停止链新建/编辑：BtnStopStepAdd/Edit → 直接 ShowEditHost(动作编辑页)
```

## 五、布局控制文件清单（AI 分析布局时读这些）

| 文件 | 控制范围 |
|------|----------|
| **`src/ui/RuleEditorPage.xaml`** | **布局主文件**：页面骨架、Row 平级面板、五个页签内容、全部表单/列表/按钮排布（层级见上文） |
| `src/ui/RuleEditorPage.xaml.cs` | 布局行为：SelectTab / EnterView / ExitEditView / ShowEditHost / HideListPanelFor 显隐状态机 |
| `src/ui/Controls/HlEditorToolbar.xaml` | 顶部操作栏（保存/撤销/重做/试运行/取消） |
| `src/ui/Controls/HlEditorDrawer.xaml(.cs)` | 右侧编辑抽屉 |
| `src/ui/Controls/HlBatchToolbar.xaml` | 多选批量工具条（链/条件/排除三处复用） |
| `src/ui/Controls/HlEmptyState.xaml` | 列表空态提示组件 |
| `src/ui/Themes/Colors.xaml` `ControlStyles.xaml` `Typography.xaml` `Spacing.xaml` | 视觉规范：画刷/控件样式（HlCard、HlPrimaryButton 等）/字体/间距 |
| `src/ui/RulePage.xaml` | 规则列表页（编辑器入口，行内「编辑」按钮 Frame.Navigate 进来） |
| `src/ui/Strings/zh-CN/Resources.resw` | 全部可见文案与 ToolTip（loc:Localize 键，1458 键对称） |

## 六、排布分析备注（已知设计取舍）

1. 编辑页与列表**互斥换页**（不同屏并列），Row 4-7 只在编辑态可见——宽度给足，消除旧版 460px 窄表单。
2. 管理按钮统一在**列表上方**、WrapPanel 折行，窄窗口不遮挡；行内只留「⋯」菜单与拖动把手做低频操作。
3. 停止链「自动投影区」放最上（只读、来源说明），用户自定义「附加项目」在下——强调"先看自动、再加自定义"。
4. 条件面板例外：编辑页在 Row 3 **内部**上下排列（非独立 Row），列表全宽在上、编辑页在下，与其余页签的"换页"模型不完全一致——分析时注意这一处差异是否合理。
5. 旧页签 Tag（apps/services/actions）映射到 start（代码 263-264 行），保留兼容不再有独立面板。
