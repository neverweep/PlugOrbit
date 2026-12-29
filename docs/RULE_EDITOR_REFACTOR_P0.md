# RuleEditorPage P0-1 架构分析报告（重构任务书第三章交付）

> 分析基准：v1.8.1（终止程序功能完成后）。实际核实 `RuleEditorPage.xaml`（1883 行）与
> `RuleEditorPage.xaml.cs`（4746 行）源码，不依据文档数字。布局层级详情见
> `docs/RULE_EDITOR_LAYOUT.md`，本报告聚焦状态机与风险。

## 1. 实际布局树（以 XAML 为准）

```
Page
├─ Grid（外层）
│  └─ Grid RowSpacing=20 Margin=24
│     ├─ Row0 顶部区 StackPanel
│     │  ├─ EditorToolbar（HlEditorToolbar 控件：撤销/重做/试运行/取消/保存）
│     │  └─ RuleInfoHeader 卡片：TxtName / ChkEnabled / TxtPriority / ExpDescription>TxtDescription
│     └─ Row1 主体区 Grid
│        ├─ EditorNav（NavigationView Left 180px，5 个 Tag）
│        ├─ EditorScroll（ScrollViewer）> 内容 Grid（13 个 Auto RowDefinition）
│        │  ├─ Row0 PanelOverview        总览树
│        │  ├─ Row1 PanelStart           启动执行链（统一链列表 + 工具栏）
│        │  ├─ Row2 PanelStopChain       停止执行链（自动投影 + 自定义附加）
│        │  ├─ Row3 PanelConditions      触发条件（列表 + 编辑页上下并排，唯一例外）
│        │  ├─ Row4 PanelItemTypePicker  类型选择页（新建流）
│        │  ├─ Row5 PanelAppsPage        程序编辑页（Host>PanelApps>AppEditViewHost 三层包装）
│        │  ├─ Row6 PanelServicesPage    服务编辑页（同上三层）
│        │  ├─ Row7 PanelActionsPage     动作编辑页（同上三层）
│        │  └─ Row8 PanelExecution       执行策略
│        └─ EditorDrawer（HlEditorDrawer，已实质弃用，见 §6）
└─ ToastBorder 浮层（底部反馈，不占布局）
```

注意：文档曾说「14 行」，实际 RowDefinitions 为 **13 个**；顶级面板为 **9 个**（Row0–Row8）。

## 2. 面板显隐控制关系

| 方法 | 职责 |
|---|---|
| `SelectTab(tag)` | 五页签互斥显隐（PanelOverview/Start/StopChain/Conditions/Execution 五选一 Visible）；切页丢弃未保存编辑态（ExitEditView + Toast）；类型选择页开着则 LeaveItemTypePicker |
| `EnterView(list, edit, mode)` | 进入编辑页：HideListPanelFor 隐藏列表面板 → editView.Visible + ShowEditHost 展开三层包装 |
| `HideListPanelFor(mode)` | 按 ViewMode 隐藏对应列表面板（AppEdit/SvcEdit→PanelStart；ActionEdit→PanelStart+PanelStopChain；ConditionEdit→CondListView） |
| `RestoreListPanelFor(mode)` | 退出编辑页恢复列表面板（按 _currentTab + _pendingReturnTab 判断） |
| `ShowEditHost(edit, show)` | 展开编辑页三层包装（Border Host > 容器 Panel > 包装 wrapper）；wrapper 靠**名称字符串匹配** PanelAppsPage/PanelServicesPage/PanelActionsPage |
| `ExitEditView()` | 复位全部编辑态变量 + 收起四个 EditViewHost + LeaveItemTypePicker + RestoreListPanelFor |
| `EnterItemTypePicker()/LeaveItemTypePicker()` | 类型选择页开/关（PanelStart/PanelStopChain ↔ PanelItemTypePicker 换页） |

## 3. 编辑页进入/退出路径（全部入口）

**进入**（全部经 `EnterView` 或 `EnterConditionEdit`→`EnterView`）：
- 条件：新建（BtnAddLeaf/BtnAddGroup/空态入口）、行菜单「编辑」/双击行（OpenConditionForEdit、EditMenuRow）
- 程序：BtnAppAdd/BtnAppEdit、OpenAppForEdit（总览双击）、EditMenuRow、类型选择页 BtnPickItemType("app")、OpenChainItemForEdit(Application)
- 服务：BtnSvcAdd/BtnSvcEdit、OpenSvcForEdit、EditMenuRow、类型选择页("svc")、OpenChainItemForEdit(Service)
- 动作：BtnActionAdd/BtnActionEdit、OpenActionForEdit、EditMenuRow(ActionStep)、类型选择页("action")、OpenChainItemForEdit(Action)、停止链 BtnStopStepAdd/BtnStopStepEdit（设 _actionPhase=Stop + _pendingReturnTab="stop"）

**退出**：各表单 Save/Cancel 按钮（TryCommitXxx + ExitEditView）、SelectTab 切页（丢弃+Toast）、Esc/抽屉关闭（OnDrawerCloseRequested）、顶部保存/试运行先 CommitActiveEdit 提交当前表单。

## 4. 状态变量清单与依赖

| 组 | 变量 | 说明 |
|---|---|---|
| 草稿 | `_draft` / `_undoStack` / `_redoStack` / `_undoBaseline` | 草稿对象 + JSON 快照撤销栈（≤30） |
| 页签 | `_currentTab`(string) | 5 值 overview/conditions/start/stop/execution |
| 视图 | `_viewMode`(ViewMode 枚举) | List/ConditionEdit/AppEdit/SvcEdit/ActionEdit |
| 新建流 | `_chainItemTypePickerOpen`(bool) | 类型选择页开着（与 _viewMode 平行的独立 bool） |
| 动作来源 | `_actionPhase`(ChainPhase) + `_pendingReturnTab`(string?) | 动作表单写入哪条链；停止链进入时双双置 Stop/"stop"，保存/取消复位 |
| 条件编辑 | `_condEditKind` / `_condEditTarget` / `_condEditGroup` / `_condEditInExclusion` / `_condLastError` / `_policyTargetForForm` | 编辑目标与落点 |
| 程序编辑 | `_selectedApp` / `_appFormDirty` / `_appListIndex` | 目标行与脏标记 |
| 服务编辑 | `_selectedSvc` / `_svcFormDirty` / `_svcListIndex` | 同上 |
| 动作编辑 | `_selectedAction` / `_actionListIndex` | 当前步骤 |
| 通用 | `_syncing` / `_initialized` / `_dragHandleArmed` / `_menuRow` / `_rowFlyout` / `_overviewCollapsed` / `_editHosts` | 抑制回填触发/初始化/拖拽/菜单/折叠状态 |

依赖关系：`RestoreListPanelFor` 读 `_currentTab`+`_pendingReturnTab`；`ExitEditView` 调 `LeaveItemTypePicker` 后按 `_viewMode` 恢复；`TryCommitActionForm` 按 `_actionPhase` 决定写 StopChain 还是 ActionSteps；`SelectTab` 依赖 `_viewMode`+`_chainItemTypePickerOpen` 判断丢弃。

## 5. 复用关系

- **行模板**：页面级 Resources 定义链/条件通用行模板（多选框+文本+把手+「⋯」菜单），四处列表复用（ConditionTree/StartChainList/StopChainList/StopInheritedList）。
- **批量工具条**：HlBatchToolbar 三处实例（条件/排除/链），BarOf(kind) 映射。
- **编辑表单**：AppEditView/SvcEditView/ActionEditView 三层包装结构相同（Panel*Page > StackPanel > Border Host > Grid View），但保存/取消/标题/提示各自实现一套。
- **Toast/ShowError**：统一反馈入口；`_condLastError` 仅服务条件表单校验回读。

## 6. 状态冲突与数据丢失风险（已核实）

1. **R1 三层包装靠名称字符串匹配**：`ShowEditHost` 硬编码 PanelAppsPage/PanelServicesPage/PanelActionsPage 三个 Name——重命名即静默失效（编辑页永远不可见）。P0-2 收敛为显式引用。
2. **R2 动作来源双变量**：`_actionPhase` 与 `_pendingReturnTab` 表达同一事实但独立赋值/复位；`LoadActionList`（3745 行）与 `TryCommitActionForm`（4089 行）各自读 `_actionPhase`。两处 BtnActionSave/Cancel 的复位都包在 `if (_pendingReturnTab is not null)` 里——若未来出现第三个入口忘记同步两个变量，写错链。P0-2 合并为单一 EditSource。
3. **R3 类型选择页状态平行**：`_chainItemTypePickerOpen` 与 `_viewMode` 是两套真相（viewMode 仍为 List），SelectTab 要同时检查两处。P0-2 并入 EditorMode.ItemTypePicker。
4. **R4 撤销踢出编辑态**：`RestoreDraft` 调 ExitEditView 全量重填——编辑表单里按 Ctrl+Z 会丢弃表单输入并回列表。现状行为，保持（记录在案）。
5. **R5 EditorDrawer 实质弃用**：全页化后无人调用 `Drawer.Open()`；仅剩 CloseRequested 接线 + Esc 链 + XAML 占位。P2 清理（先保留 Esc 行为不回归）。
6. **R6 `_startGroup` 残留**：总览 ItemClick 与 BtnStartGroup_Click 仍在写，UI 已无分类按钮。P2 清理。
7. **R7 校验口径**：Validate 第三道拦截只统计 Applications/Services/ActionSteps，不含 StopChain 自定义动作——「只配停止链自定义动作」的规则会被拒。属既存语义（保守拦截），本次不改，报告备案。
8. **R8 空表单放行防御**：TryCommitAppForm/SvcForm 依赖 IsAppFormEmpty + 脏标记双判定，防 WinUI 延迟事件误标脏。重构表单框架时必须保留该防御。

## 7. 推荐目标结构（P0 落地路径）

- **P0-2**：新增 `EditorState`（Section/Mode/EditSource 三枚举 + 上下文），替换 `_currentTab`/`_viewMode`/`_chainItemTypePickerOpen`/`_pendingReturnTab` 的分散判定；`SelectTab`/`EnterView`/`ExitEditView`/`HideListPanelFor`/`RestoreListPanelFor`/`LeaveItemTypePicker` 内部改读 EditorState，**外部签名不变**（string Tag 兼容、ViewMode 渐进映射）；`ShowEditHost` 去字符串匹配。XAML 骨架不动（Row 结构保留），显隐计算集中化。
- **P0-3**：HlEditorFormShell 统一编辑页外壳（标题/提示/保存/取消/滚动），四个表单迁入；条件编辑页与 Row3 列表解耦为标准换页。
- **P1/P2**：按任务书第六~十一章执行。

## 8. 改造风险点

- 显隐状态机是全页面枢纽：EditorState 必须一次性替换全部读写点，半途混合会出现双真相。
- UIA 验收脚本依赖 AutomationId 与按钮 Name（editor_nav/textbtn 动作），XAML 重排需保持 AutomationId 稳定。
- 三个编辑页包装层展开逻辑（ShowEditHost）改动后必须实测「列表↔编辑页」换页不吞面板。
- `RefreshChainViews` 在 _syncing 下直接 return——EditorState 切换不要依赖它做显隐。
