using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Input;
using Microsoft.UI.Xaml.Media.Animation;
using Microsoft.UI.Xaml.Navigation;
using Windows.ApplicationModel.DataTransfer;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace PlugOrbit;

/// <summary>
/// 编辑器统一状态（重构任务书 P0-2）：Section（当前主导航页签）、Mode（当前内容视图）、
/// ActionSource（动作表单写入哪条链）。三个枚举替代此前分散的 _currentTab(string) /
/// _viewMode / _chainItemTypePickerOpen(bool) / _actionPhase / _pendingReturnTab 五个变量，
/// 消除「同一事实多处表达」的双真相风险（RULE_EDITOR_REFACTOR_P0.md R2/R3）。
/// 兼容策略：_currentTab 等 legacy 字段保留为 EditorState 的只读投影，既有读写点渐进迁移。
/// </summary>
public static class EditorState
{
    /// <summary>主导航页签（保留原五 Tag 字符串语义）。</summary>
    public enum Section { Overview, Conditions, StartChain, StopChain, Execution }

    /// <summary>内容区当前视图：列表 / 类型选择页 / 四类编辑页。</summary>
    public enum Mode { List, ItemTypePicker, ConditionEdit, AppEdit, SvcEdit, ActionEdit }

    /// <summary>动作表单来源链：Start=动作链/启动链条目，Stop=停止链自定义动作。</summary>
    public enum ActionSource { Start, Stop }

    /// <summary>当前页签（Section 的字符串投影，等值于原 _currentTab 的五个合法值）。</summary>
    public static string CurrentTab { get; private set; } = "conditions";

    /// <summary>当前内容视图。</summary>
    public static Mode CurrentMode { get; private set; } = Mode.List;

    /// <summary>动作表单写入哪条链。</summary>
    public static ActionSource CurrentActionSource { get; private set; } = ActionSource.Start;

    /// <summary>页签字符串 → Section（非法值回退 Conditions，对齐原默认 _currentTab="conditions"）。</summary>
    public static Section ParseSection(string tag) => tag switch
    {
        "overview" => Section.Overview,
        "conditions" => Section.Conditions,
        "start" => Section.StartChain,
        // 旧分类页签兼容映射：apps/services/actions → 启动执行链（保留原兼容逻辑）
        "apps" or "services" or "actions" => Section.StartChain,
        "stop" => Section.StopChain,
        "execution" => Section.Execution,
        _ => Section.Conditions,
    };

    /// <summary>Section → 页签字符串（旧分类 Tag 不再产出，一律解析为 start）。</summary>
    public static string TabOf(Section s) => s switch
    {
        Section.Overview => "overview",
        Section.Conditions => "conditions",
        Section.StartChain => "start",
        Section.StopChain => "stop",
        _ => "execution",
    };

    /// <summary>切换页签（传入原始 Tag，内部完成兼容解析与记录）。</summary>
    public static void SetSection(string tag)
    {
        var s = ParseSection(tag);
        CurrentTab = TabOf(s);
        SectionValue = s;
    }

    /// <summary>切换内容视图。</summary>
    public static void SetMode(Mode m) => CurrentMode = m;

    /// <summary>设置动作来源链。</summary>
    public static void SetActionSource(ActionSource src) => CurrentActionSource = src;

    /// <summary>Section 的枚举值（避免调用方再自己 Parse 一次）。</summary>
    public static Section SectionValue { get; private set; } = Section.Conditions;
}

/// <summary>
/// 规则编辑页（内嵌主界面，主题与布局天然继承主窗口）。功能对齐老 UI（RuleEditor.cpp）：
/// 触发条件（AND/OR/NOT 嵌套树）/ 启动程序（多程序 + Windows 启动项导入）/ 断开策略。
/// 通过 Frame.Navigate(typeof(RuleEditorPage), draft) 进入；保存即写回服务层并返回。
/// </summary>
public sealed partial class RuleEditorPage : Page
{
    private RuleConfig _draft = new();
    private IReadOnlyList<DeviceInfo> _devices = [];
    private List<DeviceMeta> _deviceMetas = new();
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    private bool _syncing;          // 抑制表单回填时的双向触发
    private bool _initialized;      // XAML 加载完成后才允许事件处理器访问控件
    private ApplicationConfig? _selectedApp;
    private bool _appFormDirty;     // 程序详情表单是否有未保存的输入
    private int _appListIndex = -1; // 当前表单对应的列表行（用于校验失败时回退选中）
    // v1.8.2：程序表单的链上下文——新建的程序项要写到哪条链（null = 启动链），
    // 以及当前编辑的是哪个链项（用于写回 AppOp 与定位停止链项）。
    private ChainItem? _appFormChainItem;
    private bool _appFormToStopChain;
    private ServiceActionConfig? _selectedSvc;
    private bool _svcFormDirty;     // 服务动作表单是否有未保存的输入
    private int _svcListIndex = -1;
    // v1.8.2：服务表单的链上下文（停止链新建 → 写 StopChain）
    private ChainItem? _svcFormChainItem;
    private bool _svcFormToStopChain;
    private ActionStep? _selectedAction;  // 动作链：当前编辑的步骤
    private int _actionListIndex = -1;
    private List<RuleConfig>? _allRulesForChain;  // 触发规则下拉：全部规则（后台加载）
    private string _currentTab => EditorState.CurrentTab;   // P0-2：改为 EditorState 投影
    private string _startGroup = "apps";          // 启动执行链页内当前展开的分类编辑区（残留，P2 清理）
    private ChainPhase _actionPhase               // P0-2：改为 EditorState 投影（原：动作表单写入哪条链）
    {
        get => EditorState.CurrentActionSource == EditorState.ActionSource.Stop ? ChainPhase.Stop : ChainPhase.Start;
        set => EditorState.SetActionSource(value == ChainPhase.Stop
            ? EditorState.ActionSource.Stop : EditorState.ActionSource.Start);
    }
    private string? _pendingReturnTab             // P0-2：由 ActionSource 推导（stop 链进入动作表单时非 null）
    {
        get => EditorState.CurrentActionSource == EditorState.ActionSource.Stop ? "stop" : null;
        set
        {
            if (value == "stop") EditorState.SetActionSource(EditorState.ActionSource.Stop);
            else EditorState.SetActionSource(EditorState.ActionSource.Start);
        }
    }
    private DispatcherTimer? _toastTimer;
    private Storyboard? _toastAnimation;

    // 三个分页统一采用「列表视图 / 编辑视图」双层结构：
    // 列表页选中只定位操作目标，点「新建」或「编辑所选」才转入编辑页；
    // 编辑页右上「保存 / 取消编辑」决定是否写回草稿，再返回列表页。
    private enum ViewMode { List, ConditionEdit, AppEdit, SvcEdit, ActionEdit }
    private enum ConditionEditKind { None, NewLeaf, NewGroup, EditLeaf, EditGroup }

    /// <summary>P0-2：视图模式改为 EditorState.Mode 投影（读写均映射到统一枚举）。</summary>
    private ViewMode _viewMode
    {
        get => EditorState.CurrentMode switch
        {
            EditorState.Mode.ConditionEdit => ViewMode.ConditionEdit,
            EditorState.Mode.AppEdit => ViewMode.AppEdit,
            EditorState.Mode.SvcEdit => ViewMode.SvcEdit,
            EditorState.Mode.ActionEdit => ViewMode.ActionEdit,
            _ => ViewMode.List,
        };
        set => EditorState.SetMode(value switch
        {
            ViewMode.ConditionEdit => EditorState.Mode.ConditionEdit,
            ViewMode.AppEdit => EditorState.Mode.AppEdit,
            ViewMode.SvcEdit => EditorState.Mode.SvcEdit,
            ViewMode.ActionEdit => EditorState.Mode.ActionEdit,
            _ => EditorState.Mode.List,
        });
    }

    /// <summary>P0-2：类型选择页状态并入 EditorState.Mode.ItemTypePicker（消除平行 bool 双真相）。</summary>
    private bool _chainItemTypePickerOpen
    {
        get => EditorState.CurrentMode == EditorState.Mode.ItemTypePicker;
        set
        {
            if (value) EditorState.SetMode(EditorState.Mode.ItemTypePicker);
            else if (EditorState.CurrentMode == EditorState.Mode.ItemTypePicker)
                EditorState.SetMode(EditorState.Mode.List);
        }
    }
    private ConditionEditKind _condEditKind = ConditionEditKind.None;
    private ConditionNode? _condEditTarget;     // 编辑已有条件/条件组时的原节点
    private ConditionGroup? _condEditGroup;     // 保存条件时要写入的目标组
    private bool _condEditInExclusion;          // 编辑的是排除条件列表中的节点

    private bool _dragHandleArmed;   // 仅按住行尾把手时才允许 ListView 启动重排
    private EditorRow? _menuRow;     // 当前打开的「更多」菜单所属行（同一时刻只有一个菜单打开）
    private MenuFlyout? _rowFlyout;  // 动态菜单需保持强引用并设置 XamlRoot，否则 ShowAt 后不显示

    public RuleEditorPage()
    {
        InitializeComponent();
        Unloaded += (_, _) =>
        {
            // 与日志页一致：切页时停掉 Toast 动画/定时器，防止持有已卸载的控件子树。
            _toastAnimation?.Stop();
            _toastTimer?.Stop();
        };
    }

    protected override async void OnNavigatedTo(NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        _draft = e.Parameter as RuleConfig ?? new RuleConfig();
        // GetDevices / GetDeviceMetas 在快照有效时是纯内存操作（由推送/写操作后失效维护）；
        // 快照无效时首次会回源 IPC，放后台线程做，避免进入编辑页时 UI 线程被同步请求卡住。
        var loaded = await Task.Run(() => (_service.GetDevices(), _service.GetDeviceMetas().ToList()));
        _devices = loaded.Item1;
        _deviceMetas = loaded.Item2;

        FillHeader();
        FillConditionPanel();
        FillAppPanel();
        FillActionPanel();
        LoadConditionRows();
        LoadAppList(selectFirst: true);
        LoadSvcList(selectFirst: true);
        LoadActionList();
        RefreshChainViews();
        // 选中「设备」页签（触发 SelectionChanged → SelectTab，同时高亮导航项）。
        EditorNav.SelectedItem = FindNavTag("conditions");
        // 测试钩子：HL_UI_TAB=apps|services|execution 让截图验收可直接定位到指定选项卡。
        var tab = Environment.GetEnvironmentVariable("HL_UI_TAB");
        if (!string.IsNullOrWhiteSpace(tab))
        {
            var target = FindNavTag(tab);
            if (target is not null) EditorNav.SelectedItem = target;
        }
        // 测试钩子：HL_UI_ADV=1 展开当前编辑表单的高级设置，便于截图验收；
        // 生产环境不设该变量，所有高级设置保持默认折叠。
        if (Environment.GetEnvironmentVariable("HL_UI_ADV") == "1")
        {
            ExpCondAdvanced.IsExpanded = true;
            ExpAppAdvanced.IsExpanded = true;
            ExpSvcAdvanced.IsExpanded = true;
        }
        // 测试钩子：HL_UI_MATCHKIND=attr 让截图验收直接进入「新建条件」编辑页并切到属性匹配形态。
        var matchKind = Environment.GetEnvironmentVariable("HL_UI_MATCHKIND");
        if (matchKind == "attr")
        {
            EnterConditionEdit(ConditionEditKind.NewLeaf);
            CmbMatchKind.SelectedIndex = 1;
        }
        // 测试钩子（v1.8.2）：HL_UI_CHAINNEW=1 直接打开「新建 ▾」下拉菜单，
        // 便于截图/UIA 验收菜单项（程序/服务/动作/流程/从启动项导入）（生产不设变量，行为不变）。
        if (Environment.GetEnvironmentVariable("HL_UI_CHAINNEW") == "1")
        {
            SelectTab("start");
            _chainMenuForStop = false;
            try { ChainAddFlyout.ShowAt(BtnChainAdd); } catch { }
        }
        // 测试钩子：HL_UI_TOAST=文案 让截图验收可直接查看底部 Toast 外观（生产不设变量，行为不变）。
        var toast = Environment.GetEnvironmentVariable("HL_UI_TOAST");
        if (!string.IsNullOrWhiteSpace(toast))
        {
            ShowToast(toast, ToastKind.Error);
            if (_toastTimer is not null) _toastTimer.Interval = TimeSpan.FromSeconds(60);
        }
        WireEditorToolbar();
        _initialized = true;
    }

    /// <summary>接上 EditorToolbar 的事件（任务书 Phase 2）：保持原保存/撤销/重做/试运行/取消逻辑不变。</summary>
    private void WireEditorToolbar()
    {
        if (EditorToolbar is null) return;
        EditorToolbar.UndoClicked += (_, _) => DoUndo();
        EditorToolbar.RedoClicked += (_, _) => DoRedo();
        EditorToolbar.DryRunClicked += BtnDryRunDraft_Click;
        EditorToolbar.CancelClicked += BtnCancel_Click;
        EditorToolbar.SaveClicked += BtnSave_Click;
        EditorToolbar.UndoAccelerated += (_, _) => DoUndo();
        EditorToolbar.RedoAccelerated += (_, _) => DoRedo();
        // P0-3：动作/服务编辑页已迁入 HlEditorFormShell，保存/取消事件接线到原处理函数（逻辑不变）。
        ActionFormShell.SaveClicked += BtnActionSave_Click;
        ActionFormShell.CancelClicked += BtnActionCancel_Click;
        SvcFormShell.SaveClicked += BtnSvcSave_Click;
        SvcFormShell.CancelClicked += BtnSvcCancel_Click;
        AppFormShell.SaveClicked += BtnAppSave_Click;
        AppFormShell.CancelClicked += BtnAppCancel_Click;
        if (EditorDrawer is not null)
        {
            EditorDrawer.CloseRequested += (_, _) => OnDrawerCloseRequested();
            EditorDrawer.IsTabStop = true;
            EditorDrawer.KeyDown += Drawer_KeyDown;
        }
        KeyDown += Page_KeyDown;
        UpdateUndoButtons();
        UpdateDirtyBadge();
    }

    /// <summary>关闭右侧编辑区（点 ✕ / Esc）：丢弃未保存表单并回到列表。</summary>
    private void OnDrawerCloseRequested()
    {
        if (_viewMode == ViewMode.List) return;
        ExitEditView();
        ShowToast(L10n.Translate("已关闭编辑。"), ToastKind.Info);
    }

    private void Drawer_KeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs e)
    {
        if (EditorDrawer is not null && EditorDrawer.HandleEscape()) e.Handled = true;
    }

    private void Page_KeyDown(object sender, Microsoft.UI.Xaml.Input.KeyRoutedEventArgs e)
    {
        if (e.Key == Windows.System.VirtualKey.Escape && EditorDrawer is not null && EditorDrawer.HandleEscape())
            e.Handled = true;
    }

    /// <summary>未保存标记（任务书 Phase 2）：有可撤销的修改时显示「有未保存更改」并启用保存。</summary>
    private void UpdateDirtyBadge()
    {
        if (EditorToolbar is null) return;
        bool dirty = _undoStack.Count > 0;
        EditorToolbar.SetDirty(dirty);
    }


    // ================================================================ 底部 Toast

    private enum ToastKind { Info, Success, Warning, Error }

    /// <summary>底部浮层提示：成功/校验错误统一入口，淡入后自动消失，不占据布局空间。</summary>
    private void ShowToast(string msg, ToastKind kind = ToastKind.Info)
    {
        if (string.IsNullOrWhiteSpace(msg)) return;
        // Toast 是动态弹出文本，不会经过 ApplyToPage 的可视化树翻译，必须在此按当前语言翻译
        // （Translate 幂等：已是英文/数字/用户数据时原样返回）。
        ToastText.Text = L10n.Translate(msg);
        ToastDot.Fill = Helpers.HlBrush.Get(kind switch
        {
            ToastKind.Error => "HlErrorBrush",
            ToastKind.Warning => "HlWarningBrush",
            ToastKind.Success => "HlSuccessBrush",
            _ => "HlInfoBrush",
        }, this);
        ToastBorder.Visibility = Visibility.Visible;

        _toastAnimation?.Stop();
        var sb = new Storyboard();
        var fadeIn = new DoubleAnimation
        {
            From = 0, To = 1,
            Duration = new Duration(TimeSpan.FromMilliseconds(160)),
            EnableDependentAnimation = true,
        };
        Storyboard.SetTarget(fadeIn, ToastBorder);
        Storyboard.SetTargetProperty(fadeIn, "Opacity");
        sb.Children.Add(fadeIn);
        sb.Begin();
        _toastAnimation = sb;

        if (_toastTimer is null)
        {
            _toastTimer = new DispatcherTimer();
            _toastTimer.Tick += (_, _) =>
            {
                _toastTimer.Stop();
                ToastBorder.Visibility = Visibility.Collapsed;
            };
        }
        _toastTimer.Interval = TimeSpan.FromSeconds(kind == ToastKind.Error ? 5 : 3.5);
        _toastTimer.Start();
    }

    /// <summary>在横向页签条中按 Tag 查找页签（与日志页 SelectorBar 同构）。</summary>
    private SelectorBarItem? FindNavTag(string tag)
    {
        foreach (var o in EditorNav.Items)
        {
            if (o is SelectorBarItem item && item.Tag is string t && t == tag) return item;
        }
        return null;
    }

    /// <summary>横向页签切换：仅显示对应内容面板。</summary>
    private void EditorNav_SelectionChanged(SelectorBar sender, SelectorBarSelectionChangedEventArgs args)
    {
        if (sender.SelectedItem is SelectorBarItem item && item.Tag is string tag)
        {
            SelectTab(tag);
        }
    }

    private void SelectTab(string tag)
    {
        // 列表页是各分页的默认入口；切换分页时丢弃未显式保存的编辑态（有 Toast 提示，不静默）。
        if (_viewMode != ViewMode.List && tag != _currentTab)
        {
            ExitEditView();
            ShowToast("已退出编辑并放弃未保存的更改。", ToastKind.Info);
        }
        // v1.8.0：类型选择页打开时切走也要复位（v1.8.2：类型选择页已取消，保留状态复位以防遗留）
        // 旧分类页签统一映射到「启动执行链」（统一链后无独立分类面板）。
        if (tag is "apps" or "services" or "actions") _startGroup = tag;
        // P0-2：页签写入 EditorState.SetSection（内部完成旧 Tag 兼容解析与投影同步）。
        EditorState.SetSection(tag);
        var resolved = EditorState.CurrentTab;
        // 代码路径跳转（总览行点击、启动分组等）时同步横向页签条选中项，
        // 否则导航条停留在旧页签、内容区却已换页。设置 SelectedItem 会再入本方法一次，幂等。
        var navItem = FindNavTag(resolved);
        if (navItem is not null && !ReferenceEquals(EditorNav.SelectedItem, navItem))
            EditorNav.SelectedItem = navItem;
        PanelOverview.Visibility = resolved == "overview" ? Visibility.Visible : Visibility.Collapsed;
        PanelConditions.Visibility = resolved == "conditions" ? Visibility.Visible : Visibility.Collapsed;
        PanelStart.Visibility = resolved == "start" ? Visibility.Visible : Visibility.Collapsed;
        PanelStopChain.Visibility = resolved == "stop" ? Visibility.Visible : Visibility.Collapsed;
        PanelExecution.Visibility = resolved == "execution" ? Visibility.Visible : Visibility.Collapsed;
        if (resolved == "start")
        {
            // 统一链：切页总是收起编辑表单（三个分类面板仅作编辑容器，由「编辑所选」按类型展开）。
            ExitEditView();
            EnsureRuleListForChainAsync();
            EnsureServiceCatalogAsync();
        }
        if (resolved == "stop") EnsureServiceCatalogAsync();
        if (resolved is "overview" or "start" or "stop") RefreshChainViews();
        // 切换选项卡时回到内容顶部，避免沿用上一个选项卡的滚动偏移
        EditorScroll?.ChangeView(null, 0, null, disableAnimation: true);
    }

    /// <summary>统一链后无分类按钮，此方法保留为空实现以兼容既有调用点。</summary>
    private void RefreshStartGroupButtons()
    {
    }

    // ================================================================ 列表视图 ↔ 编辑视图

    /// <summary>
    /// 进入编辑页（v1.8.0）：隐藏列表面板，只显示对应的全宽编辑页——
    /// 条目编辑是独立一页，不再与列表同屏并列。
    /// P0-3：两参均改 FrameworkElement（动作编辑页已迁入 HlEditorFormShell UserControl，
    /// 不再有独立的 Grid 编辑视图）。
    /// </summary>
    private void EnterView(FrameworkElement listView, FrameworkElement editView, ViewMode mode)
    {
        // 1) 隐藏「当前页签的列表面板」：编辑页独占内容区（真正的换页体验）。
        //    listView 即列表面板（PanelConditions 内的 CondListView / PanelStart / ...），
        //    这里按 viewMode 映射到各自的列表面板收起。
        HideListPanelFor(mode);
        // 2) 显示编辑视图（Shell 自带 Card 框架，无需 ShowEditHost 三层包装）。
        editView.Visibility = Visibility.Visible;
        if (editView is Grid grid)
            ShowEditHost(grid, true);
        else
            ShowShellWrappers(editView);
        _viewMode = mode;
        // 编辑页从内容区顶部开始阅读
        EditorScroll?.ChangeView(null, 0, null, disableAnimation: true);
    }

    /// <summary>按编辑模式隐藏对应列表面板（列表 ↔ 编辑页互斥显示）。</summary>
    private void HideListPanelFor(ViewMode mode)
    {
        switch (mode)
        {
        case ViewMode.AppEdit:
        case ViewMode.SvcEdit:
            // v1.8.2：程序/服务项也可从停止链新建/编辑 —— 两个列表面板一并收起（与 ActionEdit 一致）
            PanelStart.Visibility = Visibility.Collapsed;
            PanelStopChain.Visibility = Visibility.Collapsed;
            break;
        case ViewMode.ActionEdit:
            // 动作编辑可能从启动链或停止链进入；两个列表面板一并收起，返回时按 _pendingReturnTab 恢复
            PanelStart.Visibility = Visibility.Collapsed;
            PanelStopChain.Visibility = Visibility.Collapsed;
            break;
        case ViewMode.ConditionEdit:
            // 条件编辑：收起列表区，编辑页独占条件面板
            CondListView.Visibility = Visibility.Collapsed;
            break;
        }
        // 动作编辑从停止链进入时不切页签（v1.8.0）：仍停留在 stop 页签，
        // 只把停止链面板换成动作编辑页。
    }

    /// <summary>编辑页保存/取消后恢复对应列表面板。</summary>
    private void RestoreListPanelFor(ViewMode mode)
    {
        switch (mode)
        {
        case ViewMode.AppEdit:
        case ViewMode.SvcEdit:
            // v1.8.2：停止链新建/编辑程序或服务后，回到停止链面板（按当前页签判定）
            if (_currentTab == "stop") PanelStopChain.Visibility = Visibility.Visible;
            else if (_currentTab == "start") PanelStart.Visibility = Visibility.Visible;
            break;
        case ViewMode.ActionEdit:
            if (_pendingReturnTab == "stop")
            {
                if (_currentTab == "stop") PanelStopChain.Visibility = Visibility.Visible;
            }
            else if (_currentTab == "start") PanelStart.Visibility = Visibility.Visible;
            break;
        case ViewMode.ConditionEdit:
            CondListView.Visibility = Visibility.Visible;
            break;
        }
    }

    /// <summary>收起所有面板的右侧编辑区。</summary>
    private void CollapseEditHosts()
    {
        // P0-3：程序/动作/服务三个编辑页已迁入 HlEditorFormShell（无 Border Host 包装）。
        foreach (var host in new FrameworkElement?[] { CondEditViewHost })
            if (host is not null) host.Visibility = Visibility.Collapsed;
        AppFormShell.Visibility = Visibility.Collapsed;
        ActionFormShell.Visibility = Visibility.Collapsed;
        SvcFormShell.Visibility = Visibility.Collapsed;
    }

    /// <summary>展开/收起对应编辑视图右侧的编辑区（抽屉宿主 Border）。</summary>
    private void ShowEditHost(Grid editView, bool show)
    {
        // 结构：Border(x:Name=XxxEditViewHost) > Grid(x:Name=XxxEditView)；EditView 的 Parent 就是 Border。
        DependencyObject? node = editView.Parent;
        while (node is not null && node is not Border) node = (node as FrameworkElement)?.Parent;
        if (node is Border host)
        {
            host.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
            // 统一链（v1.6.0）：三个编辑表单容器默认 Collapsed，展开 Host 时同时显示其容器面板，
            // 否则 Host 被折叠的父级吞掉、表单永远不可见。
            if (host.Parent is FrameworkElement panel)
            {
                panel.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
                // v1.8.0：表单容器外面还有一层「编辑页包装」（PanelAppsPage/PanelServicesPage/
                // PanelActionsPage），也必须一并显隐，否则 Host 被折叠包装层吞掉。
                // P0-2（R1 修复）：包装层改为显式引用匹配（不再按 Name 字符串比对——重命名即静默失效）。
                if (panel.Parent is FrameworkElement wrapper &&
                    (ReferenceEquals(wrapper, PanelAppsPage) || ReferenceEquals(wrapper, PanelServicesPage) ||
                     ReferenceEquals(wrapper, PanelActionsPage)))
                    wrapper.Visibility = show ? Visibility.Visible : Visibility.Collapsed;
            }
        }
    }

    /// <summary>
    /// P0-3：点亮 Shell 编辑页父链上的折叠包装层（PanelAppsPage > PanelApps > Shell）。
    /// Shell 是 UserControl，不走 ShowEditHost 的 Border 宿主路径；其 XAML 包装层默认
    /// Collapsed，若不逐层展开，Shell 即使 Visible 也会被折叠父级吞掉（按钮全部 NOTFOUND）。
    /// 记录本次点亮的层，退出编辑时统一收回。
    /// </summary>
    private readonly List<FrameworkElement> _shellWrappersShown = new();

    private void ShowShellWrappers(FrameworkElement shell)
    {
        _shellWrappersShown.Clear();
        DependencyObject? node = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(shell);
        while (node is FrameworkElement fe)
        {
            // 只记录并点亮「因折叠而挡住 Shell」的层；已经 Visible 的层（如内容区根）停止向上。
            if (fe.Visibility == Visibility.Collapsed)
            {
                fe.Visibility = Visibility.Visible;
                _shellWrappersShown.Add(fe);
            }
            else if (_shellWrappersShown.Count > 0)
            {
                break;
            }
            node = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(fe);
        }
    }

    private void HideShellWrappers()
    {
        foreach (var fe in _shellWrappersShown) fe.Visibility = Visibility.Collapsed;
        _shellWrappersShown.Clear();
    }

    /// <summary>编辑视图原先所在的宿主面板（抽屉关闭时把表单放回，保持 XAML 归属稳定）。</summary>
    private readonly Dictionary<Grid, Panel> _editHosts = new();
    private void RememberEditHost(Grid editView)
    {
        if (_editHosts.ContainsKey(editView)) return;
        if (editView.Parent is Panel owner) _editHosts[editView] = owner;
    }

    /// <summary>（保留占位）右侧编辑区已改为面板内右列，不再移动编辑视图。</summary>
    private void RestoreEditHost() { }

    private string EditDrawerTitle(ViewMode mode) => mode switch
    {
        ViewMode.ConditionEdit => L10n.Translate("条件"),
        ViewMode.AppEdit => L10n.Translate("程序"),
        ViewMode.SvcEdit => L10n.Translate("服务"),
        ViewMode.ActionEdit => L10n.Translate("动作步骤"),
        _ => L10n.Translate("编辑"),
    };

    private string EditDrawerHint(ViewMode mode) => mode switch
    {
        ViewMode.ConditionEdit => L10n.Translate("编辑条件后点保存，列表保持可见"),
        ViewMode.AppEdit => L10n.Translate("编辑程序后点保存，列表保持可见"),
        ViewMode.SvcEdit => L10n.Translate("编辑服务后点保存，列表保持可见"),
        ViewMode.ActionEdit => L10n.Translate("编辑动作步骤后点保存，列表保持可见"),
        _ => "",
    };

    /// <summary>返回当前分页的列表视图，并复位编辑态。</summary>
    private void ExitEditView()
    {
        _condEditKind = ConditionEditKind.None;
        _condEditTarget = null;
        _condEditGroup = null;
        _condEditInExclusion = false;
        CondListView.Visibility = Visibility.Visible;
        CondEditView.Visibility = Visibility.Collapsed;
        AppFormShell.Visibility = Visibility.Collapsed;    // P0-3：程序编辑页已迁入 Shell
        SvcFormShell.Visibility = Visibility.Collapsed;   // P0-3：服务编辑页已迁入 Shell
        ActionFormShell.Visibility = Visibility.Collapsed; // P0-3：动作编辑页已迁入 Shell
        // 收起右侧编辑区（各面板的 EditViewHost Border）。
        CollapseEditHosts();
        HideShellWrappers();   // P0-3：收回 Shell 编辑页父链上被点亮的包装层
        // v1.8.0：恢复被编辑页取代的列表面板（换页体验的另一半）。
        RestoreListPanelFor(_viewMode);
        _viewMode = ViewMode.List;
        EditorScroll?.ChangeView(null, 0, null, disableAnimation: true);
    }

    /// <summary>
    /// 顶部「保存 / 试运行」前先提交当前正在进行的编辑；返回 false 表示校验未通过。
    /// 这样用户不必先点编辑页保存，也不会出现「编辑页内容被忽略」的静默行为。
    /// </summary>
    private bool CommitActiveEdit(out string error)
    {
        error = "";
        switch (_viewMode)
        {
        case ViewMode.ConditionEdit:
            return TryCommitConditionEdit(out error);
        case ViewMode.AppEdit:
            if (!TryCommitAppForm(silent: false, out error)) return false;
            ExitEditView();
            return true;
        case ViewMode.SvcEdit:
            if (!TryCommitSvcForm(silent: false, out error)) return false;
            ExitEditView();
            return true;
        case ViewMode.ActionEdit:
            if (!TryCommitActionForm(silent: false, out error)) return false;
            ExitEditView();
            return true;
        default:
            return true;
        }
    }

    // ================================================================ 头部

    private void FillHeader()
    {
        TxtName.Text = _draft.Name;
        TxtDescription.Text = _draft.Description;
        ChkEnabled.IsChecked = _draft.Enabled;
        ChkNotify.IsChecked = _draft.NotifyOnExecution;
        TxtPriority.Text = _draft.Priority.ToString();

        var ex = _draft.Execution ??= new ExecutionPolicy();
        TxtExecTriggerDelay.Text = ex.TriggerDelayMs.ToString();
        TxtExecCooldown.Text = ex.CooldownMs.ToString();
        TxtExecReconnectGrace.Text = ex.ReconnectGraceMs.ToString();
        TxtExecMaxTriggers.Text = ex.MaxTriggers.ToString();
        TxtExecRearm.Text = ex.RearmIntervalMs.ToString();
        ChkExecTimeWindow.IsChecked = ex.TimeWindowEnabled;
        TxtExecTimeStart.Text = string.IsNullOrWhiteSpace(ex.TimeWindowStart) ? "09:00" : ex.TimeWindowStart;
        TxtExecTimeEnd.Text = string.IsNullOrWhiteSpace(ex.TimeWindowEnd) ? "18:00" : ex.TimeWindowEnd;
        // 统一星期选择控件（任务书 Phase 5）：按 DaysMask 逐位回填 周一~周日
        var execDayChecks = new[] { ChkExecDayMon, ChkExecDayTue, ChkExecDayWed, ChkExecDayThu, ChkExecDayFri, ChkExecDaySat, ChkExecDaySun };
        for (int i = 0; i < 7; i++) execDayChecks[i].IsChecked = (ex.DaysMask & (1 << i)) != 0;
        UpdateExecEnabled();
    }

    private void UpdateExecEnabled()
    {
        bool on = ChkExecTimeWindow.IsChecked == true;
        TxtExecTimeStart.IsEnabled = on;
        TxtExecTimeEnd.IsEnabled = on;
        ChkExecDayMon.IsEnabled = on;
        ChkExecDayTue.IsEnabled = on;
        ChkExecDayWed.IsEnabled = on;
        ChkExecDayThu.IsEnabled = on;
        ChkExecDayFri.IsEnabled = on;
        ChkExecDaySat.IsEnabled = on;
        ChkExecDaySun.IsEnabled = on;
        // 关闭时折叠隐藏时间窗详细设置（任务书 Phase 5）
        if (ExecTimeWindowPanel is not null)
            ExecTimeWindowPanel.Visibility = on ? Visibility.Visible : Visibility.Collapsed;
    }

    private void ChkExecTimeWindow_Changed(object sender, RoutedEventArgs e) => UpdateExecEnabled();

    // ================================================================ 触发条件

    private void FillConditionPanel()
    {
        _syncing = true;
        var logicOptions = new[] { LogicOp.And, LogicOp.Or, LogicOp.Not }
            .Select(EnumText.Logic).ToList();
        CmbLogic.ItemsSource = logicOptions;
        CmbRootLogic.ItemsSource = logicOptions;
        // 设备 Id 形态的状态选项（保留旧的全组聚合态，兼容老规则）
        CmbState.ItemsSource = EnumText.ConditionValues.Select(EnumText.Condition).ToList();
        // 根组逻辑直接展示在列表页，默认与草稿一致
        CmbRootLogic.SelectedItem = EnumText.Logic(RootGroup.Logic);
        CmbLogic.SelectedItem = EnumText.Logic(LogicOp.And);
        CmbState.SelectedItem = EnumText.Condition(ConditionState.Connected);
        // 设备候选：主显友好名（别名 > FriendlyName > Description > 类型），不把裸 Id 塞进主文本；
        // 实际 DeviceId 由输入框 ToolTip 与映射表承载。末尾追加分组项，让一条条件即可引用整组设备。
        var metas = _deviceMetas;
        // DeviceId → 元数据字典：一次构建，避免每台设备都线性扫一遍 metas
        var metaById = new Dictionary<string, DeviceMeta>(StringComparer.OrdinalIgnoreCase);
        foreach (var m in metas) metaById[m.DeviceId] = m;
        var deviceEntries = _devices.Select(d =>
        {
            metaById.TryGetValue(d.Identity.Id, out var meta);
            // 名称回退链：别名 > FriendlyName > Description > 类型文案
            var name = meta is { Alias.Length: > 0 } m ? m.Alias
                : d.Identity.FriendlyName is { Length: > 0 } fn ? fn
                : d.Identity.Description is { Length: > 0 } desc ? desc
                : DeviceDisplay.TypeText(d.Identity.Type);
            var type = DeviceDisplay.TypeText(d.Identity.Type);
            var group = string.IsNullOrWhiteSpace(meta?.Group) ? "" : $" [{meta!.Group}]";
            return (Id: d.Identity.Id, Base: $"{name}{group} · {type}");
        }).ToList();
        // 同名同类型设备附加 Id 尾段消歧，仍以友好名为主
        var baseCounts = deviceEntries.GroupBy(e => e.Base, StringComparer.OrdinalIgnoreCase)
            .ToDictionary(g => g.Key, g => g.Count(), StringComparer.OrdinalIgnoreCase);
        var usedLabels = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        _deviceIdByLabel = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        _deviceLabelById = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        var deviceLabels = new List<string>();
        foreach (var e in deviceEntries)
        {
            var label = e.Base;
            if (baseCounts.TryGetValue(e.Base, out var count) && count > 1)
            {
                var tail = e.Id.Length > 16 ? "…" + e.Id[^16..] : e.Id;
                label = $"{e.Base} ({tail})";
                int seq = 2;
                while (!usedLabels.Add(label)) label = $"{e.Base} ({tail} #{seq++})";
            }
            else usedLabels.Add(label);
            _deviceIdByLabel[label] = e.Id;
            _deviceLabelById[e.Id] = label;
            deviceLabels.Add(label);
        }
        var groupEntries = metas.Select(m => m.Group)
            .Where(g => !string.IsNullOrWhiteSpace(g))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .OrderBy(g => g, StringComparer.OrdinalIgnoreCase)
            .Select(g => (Label: $"分组：{g}", Id: $"group:{g}"))
            .ToList();
        foreach (var g in groupEntries)
        {
            _deviceIdByLabel[g.Label] = g.Id;
            if (!_deviceLabelById.ContainsKey(g.Id)) _deviceLabelById[g.Id] = g.Label;
        }
        _deviceLabels = deviceLabels.Concat(groupEntries.Select(g => g.Label)).ToList();
        CmbDevice.ItemsSource = _deviceLabels;

        // 属性匹配形态的下拉：一级/二级分类、名称/属性模式、属性键
        CmbCategory.ItemsSource = EnumText.CategoryValues.Select(EnumText.Category)
            .Prepend("任意分类").ToList();
        FillSubTypes(DeviceCategory.Unknown);
        CmbNameMode.ItemsSource = new[] { MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex, MatchMode.NotContains }
            .Select(EnumText.MatchModeText).ToList();
        CmbPropertyMode.ItemsSource = CmbNameMode.ItemsSource;
        // v3 事件源表单：进程/窗口的匹配模式下拉同用匹配模式文案；事件源类型默认「进程」
        CmbSourceProcessMode.ItemsSource = CmbNameMode.ItemsSource;
        CmbSourceWindowTitleMode.ItemsSource = CmbNameMode.ItemsSource;
        CmbSourceWindowClassMode.ItemsSource = CmbNameMode.ItemsSource;
        CmbSourceType.SelectedIndex = 0;
        CmbSourceProcessEvent.SelectedIndex = 0;
        foreach (var chk in new[] { ChkDayMon, ChkDayTue, ChkDayWed, ChkDayThu, ChkDayFri, ChkDaySat, ChkDaySun })
            chk.IsChecked = true;
        RefreshSourcePanels();
        // 形态列默认显示（新建条件时「指定设备」形态）
        TxtStateLabel.Visibility = Visibility.Visible;
        CmbState.Visibility = Visibility.Visible;
        CmbPropertyKey.ItemsSource = PropertyKeyOptions(DeviceCategory.Storage).Select(k => k.Label).ToList();
        _syncing = false;
        RefreshSpecificPanel();
        LoadExclusions();
    }

    /// <summary>按一级分类填二级分类下拉（首位「任意」= Unknown）。</summary>
    private void FillSubTypes(DeviceCategory category)
    {
        var labels = EnumText.SubTypes(category).Select(DeviceDisplay.TypeText).Prepend("任意").ToList();
        CmbSubType.ItemsSource = labels;
        CmbSubType.SelectedIndex = 0;
    }

    /// <summary>匹配属性键选项：按一级分类给出可匹配的属性集合。</summary>
    private record PropKeyOption(string Label, string Key);

    private static IReadOnlyList<PropKeyOption> PropertyKeyOptions(DeviceCategory category) => category switch
    {
        DeviceCategory.Storage => new PropKeyOption[]
        {
            new("（不限属性）", ""), new("卷标", "volume_label"), new("盘符", "drive_letter"),
            new("容量", "capacity"), new("剩余容量", "free_capacity"),
            new("介质", "media"), new("已挂载", "mounted"),
            new("容量文本", "capacity_text"), new("设备ID", "device_id"),
        },
        DeviceCategory.Network => new PropKeyOption[]
        {
            new("（不限属性）", ""), new("SSID", "ssid"), new("IP 地址", "ip"),
            new("MAC 地址", "mac"), new("链路", "link"), new("网卡名", "adapter"),
            new("设备ID", "device_id"),
        },
        DeviceCategory.Display => new PropKeyOption[]
        {
            new("（不限属性）", ""), new("型号", "model"), new("设备ID", "device_id"),
        },
        _ => new PropKeyOption[]
        {
            new("（不限属性）", ""), new("型号", "model"), new("VID", "vid"),
            new("PID", "pid"), new("设备ID", "device_id"),
        },
    };

    private ConditionGroup RootGroup => _draft.Conditions;

    /// <summary>选中行的条件节点（勾选的行取第一个；行内复选框承载选择）。</summary>
    private ConditionNode? SelectedNodeModel => SelectedCondRow?.Model as ConditionNode;

    private EditorRow? SelectedCondRow =>
        (ConditionTree.ItemsSource as IEnumerable<EditorRow> ?? Enumerable.Empty<EditorRow>())
        .FirstOrDefault(r => r.IsSelected);

    private string NodeText(ConditionNode n) => L10n.Translate(RuleDisplay.ConditionText(n));

    /// <summary>把嵌套条件组平铺为带缩进的行列表，供多选 / 拖动 / 更多菜单统一操作。</summary>
    private void LoadConditionRows()
    {
        var rows = new List<EditorRow>();
        FlattenGroup(RootGroup, 0, rows);
        _syncing = true;
        ConditionTree.ItemsSource = rows;
        _syncing = false;
        TxtNoCondition.Visibility = rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        UpdateSelectionBars();
        RefreshInsertTarget();
    }

    /// <summary>列表页直接修改根组逻辑：整条规则的判断入口，不必借「新建条件」顺带改。</summary>
    private void CmbRootLogic_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || CmbRootLogic is null) return;
        var op = EnumText.ParseLogic(CmbRootLogic.SelectedItem?.ToString() ?? "");
        if (RootGroup.Logic == op) return;
        RecordUndoPoint();
        RootGroup.Logic = op;
        LoadConditionRows();
    }

    /// <summary>
    /// 明确告诉用户「新建条件」会落到哪个组：无勾选 → 根组；勾选组 → 该组；勾选叶子 → 其父组。
    /// 此前没有任何可视提示，导致「设备放不进条件组」的错觉。
    /// </summary>
    private void RefreshInsertTarget()
    {
        if (TxtInsertTarget is null || CmbRootLogic is null) return;
        var target = InsertTarget();
        var selected = SelectedRows("condition").Count;
        var prefix = selected > 1 ? $"已勾选 {selected} 项（按首个勾选定位）；新条件将加入：" : "新条件将加入：";
        TxtInsertTarget.Text = L10n.Translate(
            ReferenceEquals(target, RootGroup)
            ? prefix + $"根组（{EnumText.Logic(RootGroup.Logic)}，整条规则顶层）"
            : prefix + $"条件组「{EnumText.Logic(target.Logic)}，{target.Children.Count} 项」（可在组行「⋯ → 编辑条件组」改本组逻辑）")
;
        _syncing = true;
        CmbRootLogic.SelectedItem = EnumText.Logic(RootGroup.Logic);
        _syncing = false;
    }

    private void FlattenGroup(ConditionGroup g, int depth, List<EditorRow> rows)
    {
        foreach (var n in g.Children)
        {
            rows.Add(new EditorRow
            {
                Kind = "condition",
                Model = n,
                Text = NodeText(n),
                ToolTip = RuleDisplay.ConditionToolTip(n),
                Enabled = n.Enabled,
                IsGroup = n.IsGroup,
                Depth = depth,
                ParentGroup = g,
            });
            if (n.IsGroup) FlattenGroup(n.Group, depth + 1, rows);
        }
    }

    /// <summary>按平铺行顺序与缩进深度重建嵌套组，支持拖动手柄调整顺序。</summary>
    private void RebuildConditionGroups(List<EditorRow> ordered)
    {
        RootGroup.Children.Clear();
        var stack = new Stack<(int Depth, ConditionGroup Group)>();
        stack.Push((-1, RootGroup));
        foreach (var row in ordered)
        {
            if (row.Model is not ConditionNode node) continue;
            while (stack.Count > 1 && stack.Peek().Depth >= row.Depth) stack.Pop();
            var parent = stack.Peek().Group;
            if (node.IsGroup)
            {
                node.Group.Children.Clear();
                parent.Children.Add(node);
                stack.Push((row.Depth, node.Group));
            }
            else
            {
                parent.Children.Add(node);
            }
        }
    }

    /// <summary>列表页选中项只用于「编辑所选 / 批量操作」定位目标，不内联回填表单。</summary>
    private void ConditionTree_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    /// <summary>把已有条件节点的值回填到编辑页表单（在 _syncing 保护下调用，不触碰草稿）。</summary>
    private void FillConditionFormFields(ConditionNode n)
    {
        _syncing = true;
        bool attr = n.IsAttribute;
        bool src = n.IsSource;
        // 三种形态互斥：0=指定设备 1=按属性匹配 2=事件源
        CmbMatchKind.SelectedIndex = src ? 2 : attr ? 1 : 0;
        PanelDeviceId.Visibility = src || attr ? Visibility.Collapsed : Visibility.Visible;
        PanelAttr.Visibility = attr ? Visibility.Visible : Visibility.Collapsed;
        PanelSource.Visibility = src ? Visibility.Visible : Visibility.Collapsed;
        UpdateCondAdvancedVisibility(false, attr, src);
        CmbState.ItemsSource = (attr ? EnumText.AttributeConditionValues : EnumText.ConditionValues)
            .Select(EnumText.Condition).ToList();
        CmbState.SelectedItem = EnumText.Condition(n.State);
        CmbLogic.SelectedItem = EnumText.Logic(
            _condEditGroup?.Logic ?? (n.IsGroup ? n.Group.Logic : RootGroup.Logic));
        ChkAsExclusion.IsChecked = _condEditInExclusion;
        ChkAsExclusion.IsEnabled = !_condEditInExclusion;   // 编辑排除条件时不允许改成包含条件
        if (src)
        {
            FillSourceForm(n);
        }
        else if (attr)
        {
            FillAttrForm(n);
        }
        else
        {
            CmbDevice.ItemsSource = _deviceLabels;
            CmbDevice.Text = DeviceLabelFor(n.DeviceId);
            UpdateDeviceInputToolTip(n.DeviceId);
            // 启动策略随条件保存：编辑已有设备/设备组条件时回填它自己的策略
            SelectDeviceStartupPolicy(n.StartupPolicy);
        }
        // 事件源形态下「设备状态」列不参与（隐藏标题与下拉，避免 UI 误导）
        TxtStateLabel.Visibility = src ? Visibility.Collapsed : Visibility.Visible;
        CmbState.Visibility = src ? Visibility.Collapsed : Visibility.Visible;
        _syncing = false;
    }

    /// <summary>把事件源条件的值回填到表单字段（进程 / 窗口 / 定时）。</summary>
    private void FillSourceForm(ConditionNode n)
    {
        var s = n.Source ?? new EventSourceCondition();
        CmbSourceType.SelectedIndex = s.Type switch
        {
            EventSourceType.Process => 0,
            EventSourceType.Window => 1,
            EventSourceType.Schedule => 2,
            EventSourceType.Power => 3,
            EventSourceType.Session => 4,
            EventSourceType.Service => 5,
            _ => 0,
        };
        RefreshSourcePanels();
        TxtSourceProcess.Text = s.Process.Pattern;
        CmbSourceProcessMode.SelectedIndex = IndexOf(new[]
        {
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex, MatchMode.NotContains,
        }, s.Process.Mode);
        if (CmbSourceProcessMode.SelectedIndex < 0) CmbSourceProcessMode.SelectedIndex = 0;
        CmbSourceProcessEvent.SelectedIndex = s.ProcessEvent == ProcessEventKind.NotRunning ? 1 : 0;
        TxtSourceWindowTitle.Text = s.WindowTitle.Pattern;
        CmbSourceWindowTitleMode.SelectedIndex = IndexOf(new[]
        {
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex, MatchMode.NotContains,
        }, s.WindowTitle.Mode);
        if (CmbSourceWindowTitleMode.SelectedIndex < 0) CmbSourceWindowTitleMode.SelectedIndex = 0;
        TxtSourceWindowClass.Text = s.WindowClass.Pattern;
        CmbSourceWindowClassMode.SelectedIndex = IndexOf(new[]
        {
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex, MatchMode.NotContains,
        }, s.WindowClass.Mode);
        if (CmbSourceWindowClassMode.SelectedIndex < 0) CmbSourceWindowClassMode.SelectedIndex = 0;
        TxtSourceTime.Text = s.ScheduleTimeText;
        ChkDayMon.IsChecked = (s.ScheduleDaysMask & 0x01) != 0;
        ChkDayTue.IsChecked = (s.ScheduleDaysMask & 0x02) != 0;
        ChkDayWed.IsChecked = (s.ScheduleDaysMask & 0x04) != 0;
        ChkDayThu.IsChecked = (s.ScheduleDaysMask & 0x08) != 0;
        ChkDayFri.IsChecked = (s.ScheduleDaysMask & 0x10) != 0;
        ChkDaySat.IsChecked = (s.ScheduleDaysMask & 0x20) != 0;
        ChkDaySun.IsChecked = (s.ScheduleDaysMask & 0x40) != 0;
        CmbSourcePowerCond.SelectedIndex = s.PowerCond switch
        {
            PowerConditionType.OnBattery => 1,
            PowerConditionType.BatteryBelow => 2,
            PowerConditionType.Charging => 3,
            _ => 0,
        };
        TxtSourceBatteryPercent.Text = s.BatteryPercent.ToString();
        CmbSourceSessionCond.SelectedIndex = s.SessionCond switch
        {
            SessionConditionType.Unlocked => 1,
            SessionConditionType.LoggedOn => 2,
            SessionConditionType.LoggedOff => 3,
            _ => 0,
        };
        TxtSourceServiceName.Text = s.ServiceName;
        CmbSourceServiceCond.SelectedIndex = s.ServiceCond == ServiceConditionType.Stopped ? 1 : 0;
    }

    /// <summary>事件源类型切换：显示对应子面板（进程 / 窗口 / 定时 / 电源 / 会话）。</summary>
    private void CmbSourceType_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || PanelSourceProcess is null) return;
        RefreshSourcePanels();
    }

    private void RefreshSourcePanels()
    {
        if (PanelSourceProcess is null) return;
        int idx = Math.Clamp(CmbSourceType.SelectedIndex, 0, 5);
        PanelSourceProcess.Visibility = idx == 0 ? Visibility.Visible : Visibility.Collapsed;
        PanelSourceWindow.Visibility = idx == 1 ? Visibility.Visible : Visibility.Collapsed;
        PanelSourceSchedule.Visibility = idx == 2 ? Visibility.Visible : Visibility.Collapsed;
        PanelSourcePower.Visibility = idx == 3 ? Visibility.Visible : Visibility.Collapsed;
        PanelSourceSession.Visibility = idx == 4 ? Visibility.Visible : Visibility.Collapsed;
        PanelSourceService.Visibility = idx == 5 ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>把属性匹配叶子的值回填到编辑器字段。</summary>
    private void FillAttrForm(ConditionNode n)
    {
        // 一级/二级分类（注意触发下拉联动时的重建，用 _syncing 保护）
        int catIdx = n.Category == DeviceCategory.Unknown ? 0
            : IndexOf(EnumText.CategoryValues, n.Category) + 1;
        CmbCategory.SelectedIndex = Math.Clamp(Math.Max(0, catIdx), 0, CmbCategory.Items.Count - 1);
        // 关键：_syncing=true 时 CmbCategory_SelectionChanged 被抑制，不会联动重建二级分类下拉。
        // 必须在这里手动重建，否则按 n.Category 算出的 typeIdx 会超出旧二级列表长度而抛
        // ArgumentException(0x80070057) —— 「有线网卡自动创建规则 → 更多 → 编辑」必现卡死。
        FillSubTypes(n.Category);
        var subTypes = EnumText.SubTypes(n.Category);
        int typeIdx = n.Type == DeviceType.Unknown ? 0 : IndexOf(subTypes, n.Type) + 1;
        CmbSubType.SelectedIndex = Math.Clamp(Math.Max(0, typeIdx), 0, CmbSubType.Items.Count - 1);

        TxtNamePattern.Text = n.Name.Pattern;
        CmbNameMode.SelectedItem = EnumText.MatchModeText(n.Name.Mode);
        CmbState.SelectedItem = EnumText.Condition(n.State);

        var options = PropertyKeyOptions(n.Category == DeviceCategory.Unknown && n.Type != DeviceType.Unknown
            ? DeviceDisplay.CategoryOf(n.Type) : n.Category);
        CmbPropertyKey.ItemsSource = options.Select(k => k.Label).ToList();
        int keyIdx = IndexOf(options.Select(k => k.Key).ToList(), n.PropertyKey);
        CmbPropertyKey.SelectedIndex = Math.Clamp(Math.Max(0, keyIdx), 0, CmbPropertyKey.Items.Count - 1);
        CmbPropertyValue.Text = n.Property.Pattern;
        CmbPropertyValue.IsEnabled = n.PropertyKey.Length > 0;
        CmbPropertyMode.IsEnabled = n.PropertyKey.Length > 0;
        CmbPropertyMode.SelectedItem = EnumText.MatchModeText(n.Property.Mode);
        FillPropertyValueSuggestions(n.PropertyKey);

        // 设备类型专有设置回填（索引与 SpecificCondition 一致）
        CmbSpecificKind.SelectedIndex = (int)n.Specific;
        CmbLinkState.SelectedIndex = n.LinkConnected != 0 ? 0 : 1;
        CmbWifiMode.SelectedIndex = (int)n.WifiMode;
        CmbSsidMode.SelectedIndex = n.Ssid.Mode switch
        {
            MatchMode.Exact => 0, MatchMode.Contains => 1,
            MatchMode.NotContains => 2, MatchMode.Wildcard => 3, MatchMode.Regex => 4, _ => 0,
        };
        TxtSsid.Text = n.Ssid.Pattern;
        CmbKnownSsid.Text = n.Ssid.Pattern;
        CmbCountOp.SelectedIndex = (int)n.CountOp;
        TxtCountValue.Text = n.CountValue.ToString();
        RefreshSpecificPanel();
    }

    /// <summary>IReadOnlyList 上的线性查找（CategoryValues/SubTypes 都不是数组，不能用 Array.IndexOf）。</summary>
    private static int IndexOf<T>(IReadOnlyList<T> list, T value)
    {
        for (int i = 0; i < list.Count; i++)
        {
            if (EqualityComparer<T>.Default.Equals(list[i], value)) return i;
        }
        return -1;
    }

    // ---- 匹配方式 / 分类联动 ----

    /// <summary>匹配方式切换：设备 Id / 属性匹配 / 事件源三形态（面板可见性 + 状态选项切换）。</summary>
    private void CmbMatchKind_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 会在 InitializeComponent 解析期间触发本事件，
        // 此时 PanelDeviceId/PanelAttr 还未赋值，直接跳过
        if (_syncing || PanelDeviceId is null || PanelAttr is null) return;
        int kind = Math.Clamp(CmbMatchKind.SelectedIndex, 0, 2);
        bool attr = kind == 1;
        bool src = kind == 2;
        PanelDeviceId.Visibility = kind == 0 ? Visibility.Visible : Visibility.Collapsed;
        PanelAttr.Visibility = attr ? Visibility.Visible : Visibility.Collapsed;
        PanelSource.Visibility = src ? Visibility.Visible : Visibility.Collapsed;
        // 事件源形态下设备状态列无意义：隐藏标题与下拉
        TxtStateLabel.Visibility = src ? Visibility.Collapsed : Visibility.Visible;
        CmbState.Visibility = src ? Visibility.Collapsed : Visibility.Visible;
        UpdateCondAdvancedVisibility(false, attr, src);
        // 属性叶用单设备状态集合（不含全组聚合态，避免「全部已连接」在属性叶上误导）
        CmbState.ItemsSource = (attr ? EnumText.AttributeConditionValues : EnumText.ConditionValues)
            .Select(EnumText.Condition).ToList();
        CmbState.SelectedIndex = 0;
    }

    /// <summary>
    /// 条件页层级同步：属性筛选（PanelProperty）已上移至基础设置，仅「按属性匹配」可见；
    /// 高级设置合并为单一容器并默认折叠，内部按匹配形态切换「启动策略 / 设备专有设置」。
    /// 组条件与事件源形态均不显示高级设置（组逻辑在列表页维护，事件源无设备策略）。
    /// </summary>
    private void UpdateCondAdvancedVisibility(bool groupMode, bool attr, bool src = false)
    {
        if (ExpCondAdvanced is null || PanelCondAdvancedDevice is null
            || PanelCondAdvancedAttr is null || PanelProperty is null) return;
        bool leafDevice = !groupMode && !attr && !src;
        bool leafAttr = !groupMode && attr && !src;
        ExpCondAdvanced.Visibility = (leafDevice || leafAttr) ? Visibility.Visible : Visibility.Collapsed;
        PanelCondAdvancedDevice.Visibility = leafDevice ? Visibility.Visible : Visibility.Collapsed;
        PanelCondAdvancedAttr.Visibility = leafAttr ? Visibility.Visible : Visibility.Collapsed;
        PanelProperty.Visibility = leafAttr ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>一级分类变化：二级分类、属性键下拉、提示文案全部联动重建。</summary>
    private void CmbCategory_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 在解析期间触发，此时联动控件尚未创建
        if (_syncing || CmbSubType is null || CmbPropertyKey is null) return;
        var category = SelectedCategory();
        FillSubTypes(category);
        CmbPropertyKey.ItemsSource = PropertyKeyOptions(category).Select(k => k.Label).ToList();
        CmbPropertyValue.IsEnabled = CmbPropertyMode.IsEnabled = false;
        TxtAttrHint.Text = HintFor(category);
        RefreshSpecificPanel();
    }

    /// <summary>二级分类变化：刷新提示文案与专有设置可用项。</summary>
    private void CmbSubType_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || TxtAttrHint is null) return;
        TxtAttrHint.Text = HintFor(EffectiveCategory());
        RefreshSpecificPanel();
    }

    /// <summary>属性键变化：选中「（不限属性）」时禁用属性值/模式输入，并按键刷新常用值候选。</summary>
    private void CmbPropertyKey_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 在解析期间触发，CmbPropertyValue 尚未创建
        if (_syncing || CmbPropertyValue is null || CmbPropertyMode is null) return;
        string key = SelectedPropertyKey();
        bool hasKey = key.Length > 0;
        CmbPropertyValue.IsEnabled = hasKey;
        CmbPropertyMode.IsEnabled = hasKey;
        FillPropertyValueSuggestions(key);
        // 用户手动换键时清掉旧值：旧值大概率与新属性键不匹配（如 media 的 volume 对盘符无意义）
        if (CmbPropertyValue.Text.Length > 0) CmbPropertyValue.Text = "";
    }

    /// <summary>属性键 -> 常用取值候选（可编辑下拉仍允许任意输入）。</summary>
    private static IReadOnlyList<string> PropertyValueSuggestions(string key) => key switch
    {
        "media" => new[] { "volume", "physical" },           // 卷实体 / 物理盘（见 StorageMonitor）
        "mounted" => new[] { "1", "0" },                     // 卷挂载标记
        "link" => new[] { "connected", "disconnected" },     // 网卡链路状态
        _ => Array.Empty<string>(),                          // 卷标/盘符/容量等自由文本
    };

    /// <summary>属性键 -> 示例占位符（提示该键的典型取值；留空类键给中性提示）。
    /// volume/connected 是属性字面值不翻译；提示语走 resw。</summary>
    private static string PropertyValuePlaceholder(string key) => key switch
    {
        "media" => "volume",
        "mounted" => L10n.Translate("1 或 0"),
        "link" => "connected",
        _ => L10n.Translate("留空不限"),
    };

    /// <summary>把当前属性键的常用取值填入可编辑下拉（不覆盖用户已输入的文本）。</summary>
    private void FillPropertyValueSuggestions(string key)
    {
        var suggestions = PropertyValueSuggestions(key);
        _syncing = true;
        CmbPropertyValue!.ItemsSource = suggestions.Count > 0 ? suggestions : null;
        CmbPropertyValue.PlaceholderText = PropertyValuePlaceholder(key);
        _syncing = false;
    }

    /// <summary>一级分类下拉的当前值（索引 0 = 「任意分类」→ Unknown）。</summary>
    private DeviceCategory SelectedCategory() =>
        CmbCategory.SelectedIndex <= 0 ? DeviceCategory.Unknown
            : EnumText.CategoryValues[CmbCategory.SelectedIndex - 1];

    /// <summary>二级分类下拉的当前值（索引 0 = 「任意」→ Unknown）。</summary>
    private DeviceType SelectedSubType()
    {
        var list = EnumText.SubTypes(SelectedCategory());
        int idx = CmbSubType.SelectedIndex;
        return idx <= 0 || idx > list.Count ? DeviceType.Unknown : list[idx - 1];
    }

    /// <summary>属性键下拉的当前键（「（不限属性）」为空串）。</summary>
    private string SelectedPropertyKey()
    {
        var options = PropertyKeyOptions(EffectiveCategory());
        int idx = CmbPropertyKey.SelectedIndex;
        return idx < 0 || idx >= options.Count ? "" : options[idx].Key;
    }

    /// <summary>一级分类选「任意」时，用二级分类反推所属一级分类（决定可选属性集合）。</summary>
    private DeviceCategory EffectiveCategory()
    {
        var cat = SelectedCategory();
        return cat == DeviceCategory.Unknown ? DeviceDisplay.CategoryOf(SelectedSubType()) : cat;
    }

    /// <summary>按分类给出属性匹配提示文案（与分类能力一一对应）。</summary>
    private static string HintFor(DeviceCategory category) => category switch
    {
        DeviceCategory.Storage => "提示：U盘/移动硬盘/SD 卡以卷标、盘符、容量匹配；卷实体继承物理盘分类，插入后等待挂载完成再匹配卷标。下方「接入数量」按物理设备去重统计同类台数（同一 U 盘的接口与卷只计 1 台）。",
        DeviceCategory.Network => "提示：有线网卡可选「已连接/未连接」链路条件；无线网卡可选「连接到/断开指定或任意 SSID」。所有网络类型也支持「同类设备接入数量」。名称/SSID 支持包含、精确、通配符、正则、不包含五种模式。",
        DeviceCategory.Display => "提示：显示器以型号或设备 ID 匹配；下方「同类设备接入数量」可设置如「大于 1」（外接屏接入，按物理设备去重）。",
        DeviceCategory.Peripheral => "提示：鼠标/键盘/摄像头/麦克风以设备名或设备 ID 匹配；下方「接入数量」可限定同类外设接入台数（按物理设备去重）。",
        _ => "提示：选择一级分类后可选属性与专有设置随之变化；所有分类都支持「同类设备接入数量」（按物理设备去重），卷标/SSID 支持包含、精确、通配符、正则、不包含五种模式（默认不区分大小写）。",
    };

    // ---- 设备类型专有设置（按分类/类型启用适用项，回填与提交）----

    /// <summary>按当前分类/类型刷新专有设置下拉的可用项与各参数面板可见性。</summary>
    private void RefreshSpecificPanel()
    {
        if (CmbSpecificKind is null || PanelLink is null || PanelWifi is null || PanelCount is null) return;
        var category = EffectiveCategory();
        var subtype = SelectedSubType();
        bool allowLink = category == DeviceCategory.Network && subtype != DeviceType.WirelessNetwork;
        bool allowWifi = category == DeviceCategory.Network && subtype != DeviceType.WiredNetwork;
        // 索引与 SpecificCondition 枚举一致：0=无 1=有线链路 2=WiFi SSID 3=接入数量
        if (CmbSpecificKind.Items.Count >= 4)
        {
            if (CmbSpecificKind.Items[1] is ComboBoxItem linkItem) linkItem.IsEnabled = allowLink;
            if (CmbSpecificKind.Items[2] is ComboBoxItem wifiItem) wifiItem.IsEnabled = allowWifi;
            if (!allowLink && CmbSpecificKind.SelectedIndex == 1) CmbSpecificKind.SelectedIndex = 0;
            if (!allowWifi && CmbSpecificKind.SelectedIndex == 2) CmbSpecificKind.SelectedIndex = 0;
        }
        int kind = CmbSpecificKind.SelectedIndex;
        PanelLink.Visibility = kind == 1 ? Visibility.Visible : Visibility.Collapsed;
        PanelWifi.Visibility = kind == 2 ? Visibility.Visible : Visibility.Collapsed;
        PanelCount.Visibility = kind == 3 ? Visibility.Visible : Visibility.Collapsed;
        if (TxtSpecificCaption is not null)
        {
            TxtSpecificCaption.Text = L10n.Translate(
                kind switch
            {
                1 => "按有线网卡物理链路判断，取代上方设备状态；禁用的网卡不计入「未连接」。",
                2 => "按无线网卡当前连接的 SSID 判断，不扫描附近网络；没有无线网卡时本条件不成立。",
                3 => "统计满足上方分类/名称/属性筛选且已接入的物理设备台数（同物理设备多接口/卷只计一次），再与阈值比较。",
                _ => "专有设置会取代上方的「设备状态」逐台判断，直接对整个设备类别求值。",
            })
;
        }
        // 已知 SSID 下拉：从当前设备快照中收集（仅当前连接，不扫描附近网络）
        if (CmbKnownSsid is not null)
        {
            var ssids = _devices.Where(d => d.Identity.Type == DeviceType.WirelessNetwork &&
                                            d.Attributes.TryGetValue("ssid", out var s) && !string.IsNullOrWhiteSpace(s))
                .Select(d => d.Attributes["ssid"]).Distinct(StringComparer.OrdinalIgnoreCase).ToList();
            CmbKnownSsid.ItemsSource = ssids;
        }
        if (kind == 2 && TxtSsid is not null && CmbWifiMode is not null)
        {
            bool needSsid = CmbWifiMode.SelectedIndex <= 1;
            TxtSsid.IsEnabled = needSsid;
            CmbKnownSsid!.IsEnabled = needSsid;
            CmbSsidMode!.IsEnabled = needSsid;
        }
    }

    private void CmbSpecificKind_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 在解析期间触发，此时参数面板尚未赋值
        if (_syncing || PanelLink is null) return;
        RefreshSpecificPanel();
    }

    private void CmbWifiMode_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || TxtSsid is null) return;
        RefreshSpecificPanel();
    }

    private void CmbKnownSsid_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || CmbKnownSsid?.SelectedItem is not string ssid) return;
        TxtSsid.Text = ssid;
    }

    private void CmbLogic_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // 列表视图不含本组逻辑控件；编辑视图只改表单状态，点「保存」时才写回草稿
    }

    /// <summary>全部设备友好标签（名称 [分组] · 类型），主界面一律显示友好名。</summary>
    private List<string> _deviceLabels = [];
    /// <summary>友好标签 → 真实 DeviceId（含 group: 分组项），用于表单回填与保存反查。</summary>
    private Dictionary<string, string> _deviceIdByLabel = new(StringComparer.OrdinalIgnoreCase);
    /// <summary>真实 DeviceId → 友好标签，用于把条件里的 Id 渲染成友好名。</summary>
    private Dictionary<string, string> _deviceLabelById = new(StringComparer.OrdinalIgnoreCase);

    /// <summary>把条件里的 DeviceId 转成输入框显示的友好名；未识别设备回退实际 Id。</summary>
    private string DeviceLabelFor(string deviceId)
    {
        if (string.IsNullOrWhiteSpace(deviceId)) return "";
        if (_deviceLabelById.TryGetValue(deviceId, out var label)) return label;
        return RuleDisplay.DeviceDisplayText(deviceId);
    }

    /// <summary>输入框悬停提示显示实际设备名（原始 DeviceId），与友好名主显互补；空输入回退操作说明。</summary>
    private void UpdateDeviceInputToolTip(string? deviceId)
    {
        if (CmbDevice is null) return;
        var raw = string.IsNullOrWhiteSpace(deviceId) ? null : deviceId!.Trim();
        var tip = raw ?? L10n.T("Tip.Editor.DeviceInput");
        ToolTipService.SetToolTip(CmbDevice, tip);
        Microsoft.UI.Xaml.Automation.AutomationProperties.SetHelpText(CmbDevice, tip);
    }

    /// <summary>悬停瞬间同步实际设备名，避免语言切换后的 ApplyToPage 覆盖掉动态 ToolTip。</summary>
    private void CmbDevice_PointerEntered(object sender, PointerRoutedEventArgs e)
    {
        UpdateDeviceInputToolTip(ParseDeviceInput(CmbDevice.Text));
    }

    /// <summary>仅当输入精确命中某个已知设备/分组时返回其真实 Id，用于实时刷新 ToolTip。</summary>
    private string? ResolveKnownDeviceId(string text)
    {
        var trimmed = text.Trim();
        if (trimmed.Length == 0) return null;
        if (_deviceIdByLabel.TryGetValue(trimmed, out var id)) return id;
        return _deviceLabels.Contains(trimmed, StringComparer.OrdinalIgnoreCase)
            ? ParseDeviceId(trimmed)
            : null;
    }

    /// <summary>按包含匹配过滤设备标签（名称/分组/类型/实际 Id 任意片段，大小写不敏感）。</summary>
    private List<string> FilterDeviceLabels(string query)
    {
        var q = query.Trim();
        if (q.Length == 0) return _deviceLabels;
        return _deviceLabels.Where(l =>
            l.Contains(q, StringComparison.OrdinalIgnoreCase) ||
            (_deviceIdByLabel.TryGetValue(l, out var id) &&
             id.Contains(q, StringComparison.OrdinalIgnoreCase))).ToList();
    }

    /// <summary>输入即刷新候选项：任意位置的包含匹配，不再限于开头。</summary>
    private void CmbDevice_TextChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args)
    {
        if (_syncing || args.Reason != AutoSuggestionBoxTextChangeReason.UserInput) return;
        sender.ItemsSource = FilterDeviceLabels(sender.Text);
        UpdateDeviceInputToolTip(ResolveKnownDeviceId(sender.Text));
        RefreshDevicePolicyPanel();
    }

    /// <summary>选中候选项：输入框保留友好标签，实际 DeviceId 放在 ToolTip 与映射表里。</summary>
    private void CmbDevice_SuggestionChosen(AutoSuggestBox sender, AutoSuggestBoxSuggestionChosenEventArgs args)
    {
        if (_syncing || args.SelectedItem is not string label) return;
        CmbDevice.Text = label;
        UpdateDeviceInputToolTip(ParseDeviceInput(label));
        RefreshDevicePolicyPanel();
    }

    // ---- 启动策略（条件编辑页：绑定在本条件上，随条件一起保存，不是设备全局属性） ----

    /// <summary>当前「设备标识」输入框解析出的策略目标：具体设备用设备 Id，分组条件用 "group:分组名"。未填返回空串。</summary>
    private string CurrentDeviceConditionTarget()
    {
        var id = ParseDeviceInput(CmbDevice?.Text ?? "");
        if (string.IsNullOrWhiteSpace(id)) return "";
        if (id.StartsWith("group:", StringComparison.Ordinal))
            return id.Length > 6 ? id : "";   // "group:" 后还得有组名
        return id;
    }

    /// <summary>输入框当前是否为设备组条件（group:分组名）。</summary>
    private static bool IsGroupConditionTarget(string target) =>
        target.StartsWith("group:", StringComparison.Ordinal);

    /// <summary>把启动策略下拉选到指定 Tag（0 补触发一次 / 1 仅快照 / 2 模拟刚插入 / 3 未设置）。</summary>
    private void SelectDeviceStartupPolicy(int policy)
    {
        if (CmbDeviceStartupPolicy is null) return;
        var tag = policy.ToString();
        for (int i = 0; i < CmbDeviceStartupPolicy.Items.Count; i++)
        {
            if (CmbDeviceStartupPolicy.Items[i] is ComboBoxItem item &&
                item.Tag?.ToString() == tag)
            {
                CmbDeviceStartupPolicy.SelectedIndex = i;
                return;
            }
        }
        CmbDeviceStartupPolicy.SelectedIndex = 0;   // 兜底：未设置
    }

    // 表单当前「绑定策略的目标」缓存：用于识别用户改了目标（换设备/改分组）时重置策略，
    // 避免把旧目标上选好的策略误带给新目标。
    private string _policyTargetForForm = "";

    /// <summary>
    /// 按当前目标（设备 / 设备组）刷新启动策略面板标题与可用态；
    /// 启动策略绑定在本条件上（不再查 device_meta），未填目标时禁用；新建条件默认未设置（3）。
    /// 目标变化时重置下拉（编辑原条件的原设备则回填该条件自己的策略）。
    /// </summary>
    private void RefreshDevicePolicyPanel()
    {
        if (CmbDeviceStartupPolicy is null) return;
        var target = CurrentDeviceConditionTarget();
        bool hasTarget = target.Length > 0;
        bool asExclusion = ChkAsExclusion?.IsChecked == true || _condEditInExclusion;
        // 排除条件不参与开机补触发判断，禁止用户选了策略却保存时被静默丢弃
        CmbDeviceStartupPolicy.IsEnabled = hasTarget && !asExclusion;
        TxtDevicePolicyLabel.Text = L10n.Translate(
            hasTarget && IsGroupConditionTarget(target)
            ? "该设备组已插入时的启动策略"
            : "该设备已插入时的启动策略")
;
        TxtDevicePolicyCaption.Text = L10n.Translate(
            asExclusion
            ? "排除条件仅用于命中时否决规则，不参与开机启动策略。"
            : "仅对本规则生效，随条件一起保存；同一设备在不同规则里可设不同策略。未设置时按「开机补触发一次」处理。")
;
        if (target != _policyTargetForForm)
        {
            _policyTargetForForm = target;
            // 编辑已有条件且目标未变：回填该条件节点自己的策略；否则新建/换目标默认未设置（3）
            int initial = target.Length > 0 &&
                          _condEditTarget is not null &&
                          string.Equals(_condEditTarget.DeviceId, target, StringComparison.Ordinal)
                ? _condEditTarget.StartupPolicy
                : 3;
            SelectDeviceStartupPolicy(initial);
        }
    }

    /// <summary>「添加为排除条件」切换时同步禁用启动策略下拉，避免选了却不被保存。</summary>
    private void ChkAsExclusion_Changed(object sender, RoutedEventArgs e)
    {
        if (!_syncing) RefreshDevicePolicyPanel();
    }

    /// <summary>当前策略下拉选中的整数值（缺省 3 未设置）。</summary>
    private int SelectedDeviceStartupPolicy()
    {
        if (CmbDeviceStartupPolicy?.SelectedItem is ComboBoxItem item &&
            int.TryParse(item.Tag?.ToString(), out var v) && v >= 0 && v <= 3)
            return v;
        return 3;
    }

    /// <summary>回车提交手输内容：支持未连接设备的原始 Id 与 group:名称（保存时统一解析）。</summary>
    private void CmbDevice_QuerySubmitted(AutoSuggestBox sender, AutoSuggestBoxQuerySubmittedEventArgs args)
    {
    }

    /// <summary>把输入框内容解析为设备 Id：命中友好标签走映射表，兼容旧括号标签与手输原始 Id。</summary>
    private string ParseDeviceInput(string text)
    {
        var trimmed = text.Trim();
        if (_deviceIdByLabel.TryGetValue(trimmed, out var known)) return known;
        return _deviceLabels.Contains(trimmed, StringComparer.OrdinalIgnoreCase)
            ? ParseDeviceId(trimmed)
            : trimmed;
    }

    private void CmbState_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // 编辑视图只改表单，点「保存」时统一构造条件节点
    }

    /// <summary>插入目标：选中组 → 其内部；选中叶子 → 其父组；无选中 → 根组。</summary>
    private ConditionGroup InsertTarget()
    {
        if (SelectedCondRow is { } row)
        {
            return row.IsGroup && row.Model is ConditionNode gn ? gn.Group : row.ParentGroup;
        }
        return RootGroup;
    }

    /// <summary>列表页「新建条件」：转入条件编辑视图，保存时才写入条件树或排除条件列表。</summary>
    private void BtnAddLeaf_Click(object sender, RoutedEventArgs e) =>
        EnterConditionEdit(ConditionEditKind.NewLeaf);

    /// <summary>列表页「新建条件组」：转入条件组编辑视图，只编辑本组逻辑。</summary>
    private void BtnAddGroup_Click(object sender, RoutedEventArgs e) =>
        EnterConditionEdit(ConditionEditKind.NewGroup);

    /// <summary>列表页「编辑所选」：按选中行类型转入条件/条件组/排除条件编辑视图。</summary>
    private void BtnEditCond_Click(object sender, RoutedEventArgs e)
    {
        // 「编辑所选」= 勾选的第一行（条件/排除条件）
        var row = SelectedRows("condition").FirstOrDefault() ?? SelectedRows("exclude").FirstOrDefault();
        if (row is null)
        {
            ShowError("请先勾选要编辑的条件或条件组（行首复选框）。");
            return;
        }
        if (row.Model is not ConditionNode n) return;
        EnterConditionEdit(n.IsGroup ? ConditionEditKind.EditGroup : ConditionEditKind.EditLeaf,
            n, inExclusion: row.Kind == "exclude", editGroup: row.ParentGroup);
    }

    /// <summary>行内「⋯ → 编辑」：按行类型转入对应的编辑视图。</summary>
    private void RowMenu_Edit_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            EditMenuRow(RowFromMenuSender(sender));
        }
        catch (Exception ex)
        {
            Diag.Log("RowMenu_Edit_Click 失败: " + ex);
            ShowError("进入编辑失败：" + ex.Message);
        }
    }

    private void EditMenuRow(EditorRow? row)
    {
        if (row is null) return;
        switch (row.Model)
        {
        case ConditionNode n when row.Kind == "exclude":
            EnterConditionEdit(ConditionEditKind.EditLeaf, n, inExclusion: true);
            break;
        case ConditionNode n:
            EnterConditionEdit(n.IsGroup ? ConditionEditKind.EditGroup : ConditionEditKind.EditLeaf,
                n, editGroup: row.ParentGroup);
            break;
        case ApplicationConfig app:
        {
            int idx = _draft.Applications.IndexOf(app);
            if (idx < 0) return;
            _selectedApp = app;
            _appListIndex = idx;
            // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把停止策略整块错误隐藏）
            _appFormChainItem = null;
            _appFormToStopChain = false;
            FillAppForm(_selectedApp);
            EnterView(AppFormShell, AppFormShell, ViewMode.AppEdit);
            TxtAppName.Focus(FocusState.Programmatic);
            break;
        }
        case ServiceActionConfig svc:
        {
            int idx = _draft.Services.IndexOf(svc);
            if (idx < 0) return;
            _selectedSvc = svc;
            _svcListIndex = idx;
            // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把「设备拔出时」整列错误隐藏）
            _svcFormChainItem = null;
            _svcFormToStopChain = false;
            FillSvcForm(_selectedSvc);
            EnterView(SvcFormShell, SvcFormShell, ViewMode.SvcEdit);
            EnsureServiceCatalogAsync();
            TxtSvcName.Focus(FocusState.Programmatic);
            break;
        }
        case ActionStep step:
            EnterActionEdit(step);
            break;
        case ChainItem it:
            // v1.8.2：链行（链列表「⋯ 更多 → 编辑」）按类型打开对应编辑表单
            OpenChainItemForEdit(it);
            break;
        }
    }

    /// <summary>
    /// 进入条件编辑视图：按新建/编辑、组/叶子准备表单，此阶段不改动草稿。
    /// insertInto 用于「组行 → 在组内新建条件」直接指定目标组，无需先勾选行。
    /// </summary>
    private void EnterConditionEdit(ConditionEditKind kind, ConditionNode? target = null,
                                    bool inExclusion = false, ConditionGroup? insertInto = null,
                                    ConditionGroup? editGroup = null)
    {
        _condEditKind = kind;
        _condEditTarget = target;
        _condEditInExclusion = inExclusion;
        // 编辑页隐藏条件列表，插入目标组必须在进入编辑视图前算好
        var insertGroup = insertInto ?? InsertTarget();
        bool groupMode = kind is ConditionEditKind.NewGroup or ConditionEditKind.EditGroup;
        _condEditGroup = kind switch
        {
            ConditionEditKind.EditGroup => target!.Group,
            ConditionEditKind.NewGroup => insertGroup,   // 新组的父容器（下拉代表新组自己的逻辑）
            // 行菜单编辑时显式传该行所属组，避免「勾选了 A 组、却点 B 行编辑」时写回错组
            ConditionEditKind.EditLeaf when !inExclusion && target is not null => editGroup ?? SelectedCondRow?.ParentGroup ?? insertGroup,
            _ => insertGroup,
        };

        // 启动策略随条件保存：进入编辑页时清空目标缓存，由 RefreshDevicePolicyPanel 回填
        _policyTargetForForm = "";
        CondFormErrorBox.Visibility = Visibility.Collapsed;
        TxtCondFormError.Text = "";

        TxtCondFormTitle.Text = L10n.Translate(
            kind switch
        {
            ConditionEditKind.NewGroup => "新建条件组",
            ConditionEditKind.EditGroup => "编辑条件组",
            ConditionEditKind.EditLeaf => "编辑条件",
            _ => "新建条件",
        })
;
        TxtCondFormHint.Text = L10n.Translate(
            groupMode
            ? "选择本组逻辑后点右上角保存"
            : "填写匹配方式与设备状态后点右上角保存")
;
        CondLeafFormCard.Visibility = groupMode ? Visibility.Collapsed : Visibility.Visible;
        UpdateCondAdvancedVisibility(groupMode, false);
        _syncing = true;
        // 条件组模式不保留上一次条件的「添加为排除条件」勾选态
        ChkAsExclusion.IsChecked = false;
        ChkAsExclusion.IsEnabled = !inExclusion;
        _syncing = false;

        // 下拉语义统一为「正在编辑的这个组的逻辑」：
        // 新建组 = 新组自己的默认逻辑（此前错误显示父组逻辑却写进新组）；
        // 编辑组 = 该组逻辑；编辑叶子 = 只读展示所在组逻辑，避免误以为改下拉会影响条件。
        CmbLogic.IsEnabled = groupMode;
        CmbLogic.Header = L10n.Translate(groupMode ? "本组逻辑" : "所在组逻辑");
        TxtCondGroupTitle.Text = L10n.Translate(groupMode ? "本组逻辑" : "本条件将加入的组");
        TxtCondGroupHint.Text = L10n.Translate(
            kind switch
        {
            ConditionEditKind.NewGroup => "新组保存后为空组（永不成立），请再往组内添加设备条件；取反 = 至少一个子条件不满足",
            ConditionEditKind.EditGroup => "决定组内子条件的组合方式；取反 = 至少一个子条件不满足（建议只放一个子条件）",
            _ => "此处只读展示所在组逻辑；若要修改，返回列表后点该组行「⋯ → 编辑条件组」",
        })
;

        _syncing = true;
        CmbLogic.SelectedItem = EnumText.Logic(kind switch
        {
            ConditionEditKind.NewGroup => LogicOp.And,
            ConditionEditKind.EditGroup => target!.Group.Logic,
            _ => _condEditGroup.Logic,
        });
        if (groupMode)
        {
            _syncing = false;
        }
        else if (target is not null)
        {
            _syncing = false;
            FillConditionFormFields(target);
        }
        else
        {
            CmbMatchKind.SelectedIndex = 0;
            PanelDeviceId.Visibility = Visibility.Visible;
            PanelAttr.Visibility = Visibility.Collapsed;
            PanelSource.Visibility = Visibility.Collapsed;
            TxtStateLabel.Visibility = Visibility.Visible;
            CmbState.Visibility = Visibility.Visible;
            UpdateCondAdvancedVisibility(false, false, false);
            CmbState.ItemsSource = EnumText.ConditionValues.Select(EnumText.Condition).ToList();
            CmbState.SelectedItem = EnumText.Condition(ConditionState.Connected);
            // 事件源表单重置默认值
            CmbSourceType.SelectedIndex = 0;
            TxtSourceProcess.Text = "";
            CmbSourceProcessMode.SelectedIndex = 0;
            CmbSourceProcessEvent.SelectedIndex = 0;
            TxtSourceWindowTitle.Text = "";
            CmbSourceWindowTitleMode.SelectedIndex = 0;
            TxtSourceWindowClass.Text = "";
            CmbSourceWindowClassMode.SelectedIndex = 0;
            TxtSourceTime.Text = "08:00";
            ChkDayMon.IsChecked = true; ChkDayTue.IsChecked = true; ChkDayWed.IsChecked = true;
            ChkDayThu.IsChecked = true; ChkDayFri.IsChecked = true; ChkDaySat.IsChecked = true;
            ChkDaySun.IsChecked = true;
            // 电源/会话/服务事件源表单默认值
            CmbSourcePowerCond.SelectedIndex = 0;
            TxtSourceBatteryPercent.Text = "20";
            CmbSourceSessionCond.SelectedIndex = 0;
            TxtSourceServiceName.Text = "";
            CmbSourceServiceCond.SelectedIndex = 0;
            RefreshSourcePanels();
            CmbDevice.ItemsSource = _deviceLabels;
            CmbDevice.Text = "";
            UpdateDeviceInputToolTip(null);
            CmbCategory.SelectedIndex = 0;
            CmbSubType.SelectedIndex = 0;
            TxtNamePattern.Text = "";
            CmbNameMode.SelectedIndex = 0;
            CmbPropertyKey.SelectedIndex = 0;
            CmbPropertyValue.Text = "";
            CmbPropertyMode.SelectedIndex = 0;
            TxtAttrHint.Text = HintFor(DeviceCategory.Unknown);
            CmbSpecificKind.SelectedIndex = 0;
            CmbLinkState.SelectedIndex = 0;
            CmbWifiMode.SelectedIndex = 0;
            CmbSsidMode.SelectedIndex = 0;
            TxtSsid.Text = "";
            CmbKnownSsid.Text = "";
            CmbCountOp.SelectedIndex = 1;
            TxtCountValue.Text = "1";
            ChkAsExclusion.IsChecked = false;
            _syncing = false;
            RefreshSpecificPanel();
        }
        // 表单字段已就位后再刷新启动策略下拉（编辑已有条件时回填该条件节点自己的策略）
        if (!groupMode) RefreshDevicePolicyPanel();
        EnterView(CondListView, CondEditView, ViewMode.ConditionEdit);
    }

    /// <summary>把条件编辑页表单写回草稿；校验失败返回 false 并留在编辑页。</summary>
    private bool TryCommitConditionEdit(out string error)
    {
        error = "";
        var logic = EnumText.ParseLogic(CmbLogic.SelectedItem?.ToString() ?? "And");
        switch (_condEditKind)
        {
        case ConditionEditKind.NewGroup:
        {
            var node = new ConditionNode { IsGroup = true, Group = new ConditionGroup { Logic = logic } };
            RecordUndoPoint();
            _condEditGroup!.Children.Add(node);
            LoadConditionRows();
            // 新建条件组后自动勾选该组：紧接着点「新建条件」就会落进组内，
            // 不必猜「先勾选哪一行才能把设备放进条件组」。
            var newRow = AllRows("condition").FirstOrDefault(r => ReferenceEquals(r.Model, node));
            if (newRow is not null)
            {
                newRow.IsSelected = true;
                UpdateSelectionBars();
                RefreshInsertTarget();
            }
            break;
        }
        case ConditionEditKind.EditGroup:
        {
            RecordUndoPoint();
            _condEditTarget!.Group.Logic = logic;
            LoadConditionRows();
            break;
        }
        case ConditionEditKind.NewLeaf:
        case ConditionEditKind.EditLeaf:
        {
            var node = CmbMatchKind.SelectedIndex == 2 ? BuildSourceLeaf()
                : CmbMatchKind.SelectedIndex == 1 ? BuildAttrLeaf()
                : BuildDeviceLeaf();
            if (node is null)
            {
                error = _condLastError;
                return false;
            }
            // 启动策略绑定在本条件节点上，随规则条件一起保存（不是设备全局属性，也不写 device_meta）。
            // 排除条件不参与开机补触发判断，故不携带策略（保持 Inherit）。
            if (node.DeviceId.Length > 0 && !(_condEditKind == ConditionEditKind.NewLeaf && ChkAsExclusion.IsChecked == true)
                && !_condEditInExclusion)
            {
                node.StartupPolicy = SelectedDeviceStartupPolicy();
            }
            RecordUndoPoint();
            if (_condEditKind == ConditionEditKind.NewLeaf && ChkAsExclusion.IsChecked == true)
            {
                // 排除条件独立成列（Exclude 组默认 OR：任一命中即否决），不进入主条件树
                _draft.Exclusions.Children.Add(node);
                LoadExclusions();
            }
            else if (_condEditInExclusion)
            {
                int idx = _draft.Exclusions.Children.IndexOf(_condEditTarget!);
                if (idx >= 0) _draft.Exclusions.Children[idx] = node;
                LoadExclusions();
            }
            else if (_condEditKind == ConditionEditKind.EditLeaf)
            {
                var list = _condEditGroup!.Children;
                int idx = list.IndexOf(_condEditTarget!);
                if (idx >= 0) list[idx] = node;
                LoadConditionRows();
            }
            else
            {
                _condEditGroup!.Children.Add(node);
                LoadConditionRows();
            }
            break;
        }
        default:
            return true;
        }
        ExitEditView();
        ShowToast(_condEditKind is ConditionEditKind.NewGroup or ConditionEditKind.EditGroup
            ? "已保存条件组。" : "已保存条件。", ToastKind.Success);
        return true;
    }

    private void BtnCondSave_Click(object sender, RoutedEventArgs e)
    {
        if (!TryCommitConditionEdit(out var err)) ShowError(err);
    }

    private void BtnCondCancel_Click(object sender, RoutedEventArgs e)
    {
        ExitEditView();
        ShowToast("已取消编辑。", ToastKind.Info);
    }

    /// <summary>构造属性匹配叶子（分类 + 名称/属性模式）；校验失败返回 null 并显示错误。</summary>
    private ConditionNode? BuildAttrLeaf()
    {
        var node = new ConditionNode
        {
            Category = SelectedCategory(),
            Type = SelectedSubType(),
            Name = new MatchPattern(
                EnumText.ParseMatchMode(CmbNameMode.SelectedItem?.ToString() ?? ""),
                TxtNamePattern.Text.Trim()),
            State = EnumText.ParseCondition(CmbState.SelectedItem?.ToString() ?? ""),
        };
        if (SelectedPropertyKey() is { Length: > 0 } key)
        {
            node.PropertyKey = key;
            node.Property = new MatchPattern(
                EnumText.ParseMatchMode(CmbPropertyMode.SelectedItem?.ToString() ?? ""),
                CmbPropertyValue.Text.Trim());
        }
        // 设备类型专有设置：按下拉读取并校验参数
        node.Specific = (SpecificCondition)Math.Clamp(CmbSpecificKind.SelectedIndex, 0, 3);
        if (node.Specific == SpecificCondition.NetworkLink)
        {
            node.LinkConnected = CmbLinkState.SelectedIndex == 0 ? 1 : 0;
        }
        else if (node.Specific == SpecificCondition.WifiSsid)
        {
            node.WifiMode = (WifiSsidCondition)Math.Clamp(CmbWifiMode.SelectedIndex, 0, 3);
            node.Ssid = new MatchPattern(
                CmbSsidMode.SelectedIndex switch
                {
                    0 => MatchMode.Exact, 1 => MatchMode.Contains,
                    2 => MatchMode.NotContains, 3 => MatchMode.Wildcard, 4 => MatchMode.Regex, _ => MatchMode.Exact,
                },
                TxtSsid.Text.Trim());
        }
        else if (node.Specific == SpecificCondition.DeviceCount)
        {
            node.CountOp = (CountCompare)Math.Clamp(CmbCountOp.SelectedIndex, 0, 4);
            if (!int.TryParse(TxtCountValue.Text.Trim(), out var threshold) || threshold < 0 || threshold > 64)
            {
                ShowError("接入数量阈值请输入 0~64 的整数。");
                return null;
            }
            node.CountValue = threshold;
        }
        // 「任意分类 + 无名称 + 无属性 + 无专有设置」= 匹配所有设备，语义无意义，拒绝
        if (node.Category == DeviceCategory.Unknown && node.Type == DeviceType.Unknown
            && node.Name.IsEmpty && node.Property.IsEmpty && node.Specific == SpecificCondition.None)
        {
            ShowError("请选择分类、专有设置，或填写名称/属性匹配内容，再保存条件。");
            return null;
        }
        // 正则即时预检，非法表达式在添加时就拦截（保存时还有一道总校验）
        foreach (var (label, p) in new[] { ("名称", node.Name), ("属性", node.Property), ("SSID", node.Ssid) })
        {
            if (p is { Mode: MatchMode.Regex, IsEmpty: false } && !RegexValid(p.Pattern))
            {
                ShowError($"{label}正则表达式无效：{p.Pattern}");
                return null;
            }
        }
        return node;
    }

    /// <summary>构造事件源叶子（进程 / 前台窗口 / 定时）：逐字段校验，失败返回 null 并显示错误。</summary>
    private ConditionNode? BuildSourceLeaf()
    {
        var node = new ConditionNode();
        int kind = Math.Clamp(CmbSourceType.SelectedIndex, 0, 5);
        if (kind == 0)
        {
            var pattern = TxtSourceProcess.Text.Trim();
            if (pattern.Length == 0)
            {
                ShowError("请填写进程名或路径（如 chrome.exe），再保存条件。");
                TxtSourceProcess.Focus(FocusState.Programmatic);
                return null;
            }
            node.Source.Type = EventSourceType.Process;
            node.Source.Process = new MatchPattern(
                ParseMatchModeByIndex(CmbSourceProcessMode.SelectedIndex), pattern);
            node.Source.ProcessEvent = CmbSourceProcessEvent.SelectedIndex == 1
                ? ProcessEventKind.NotRunning : ProcessEventKind.Running;
            // 正则即时预检
            if (node.Source.Process is { Mode: MatchMode.Regex, IsEmpty: false }
                && !RegexValid(node.Source.Process.Pattern))
            {
                ShowError($"进程正则表达式无效：{node.Source.Process.Pattern}");
                return null;
            }
        }
        else if (kind == 1)
        {
            var title = TxtSourceWindowTitle.Text.Trim();
            var cls = TxtSourceWindowClass.Text.Trim();
            if (title.Length == 0 && cls.Length == 0)
            {
                ShowError("前台窗口条件请至少填写「窗口标题」或「窗口类名」之一。");
                return null;
            }
            node.Source.Type = EventSourceType.Window;
            node.Source.WindowEvent = WindowEventKind.Foreground;
            if (title.Length > 0)
                node.Source.WindowTitle = new MatchPattern(
                    ParseMatchModeByIndex(CmbSourceWindowTitleMode.SelectedIndex), title);
            if (cls.Length > 0)
                node.Source.WindowClass = new MatchPattern(
                    ParseMatchModeByIndex(CmbSourceWindowClassMode.SelectedIndex), cls);
            foreach (var (label, p) in new[]
            {
                ("窗口标题", node.Source.WindowTitle), ("窗口类名", node.Source.WindowClass),
            })
            {
                if (p is { Mode: MatchMode.Regex, IsEmpty: false } && !RegexValid(p.Pattern))
                {
                    ShowError($"{label}正则表达式无效：{p.Pattern}");
                    return null;
                }
            }
        }
        else if (kind == 2)
        {
            var text = TxtSourceTime.Text.Trim();
            if (!TryParseHm(text, out var minute))
            {
                ShowError("定时条件的时间格式应为 HH:MM（如 08:00），请重新填写。");
                TxtSourceTime.Focus(FocusState.Programmatic);
                return null;
            }
            int mask = 0;
            var checks = new[] { ChkDayMon, ChkDayTue, ChkDayWed, ChkDayThu, ChkDayFri, ChkDaySat, ChkDaySun };
            for (int i = 0; i < 7; i++)
                if (checks[i].IsChecked == true) mask |= 1 << i;
            if (mask == 0)
            {
                ShowError("定时条件至少选择一天。");
                return null;
            }
            node.Source.Type = EventSourceType.Schedule;
            node.Source.ScheduleMinute = minute;
            node.Source.ScheduleDaysMask = mask;
        }
        else if (kind == 3)
        {
            node.Source.Type = EventSourceType.Power;
            node.Source.PowerCond = CmbSourcePowerCond.SelectedIndex switch
            {
                1 => PowerConditionType.OnBattery,
                2 => PowerConditionType.BatteryBelow,
                3 => PowerConditionType.Charging,
                _ => PowerConditionType.OnAcPower,
            };
            var pctText = TxtSourceBatteryPercent.Text.Trim();
            if (pctText.Length > 0 && (!int.TryParse(pctText, out var pct) || pct < 0 || pct > 100))
            {
                ShowError("电量阈值应为 0-100 的百分比。");
                TxtSourceBatteryPercent.Focus(FocusState.Programmatic);
                return null;
            }
            node.Source.BatteryPercent = pctText.Length > 0 ? int.Parse(pctText) : 20;
        }
        else if (kind == 4)
        {
            node.Source.Type = EventSourceType.Session;
            node.Source.SessionCond = CmbSourceSessionCond.SelectedIndex switch
            {
                1 => SessionConditionType.Unlocked,
                2 => SessionConditionType.LoggedOn,
                3 => SessionConditionType.LoggedOff,
                _ => SessionConditionType.Locked,
            };
        }
        else
        {
            // 服务状态（第 5 轮续，审计 1.6）：按 Windows 服务名称判断运行/停止
            var svcName = TxtSourceServiceName.Text.Trim();
            if (svcName.Length == 0)
            {
                ShowError("请填写服务名称（如 w32time），再保存条件。");
                TxtSourceServiceName.Focus(FocusState.Programmatic);
                return null;
            }
            node.Source.Type = EventSourceType.Service;
            node.Source.ServiceName = svcName;
            node.Source.ServiceCond = CmbSourceServiceCond.SelectedIndex == 1
                ? ServiceConditionType.Stopped : ServiceConditionType.Running;
        }
        return node;
    }

    /// <summary>按匹配模式下拉索引取值（0=包含 1=精确 2=通配 3=正则 4=不包含）。</summary>
    private static MatchMode ParseMatchModeByIndex(int idx) => idx switch
    {
        1 => MatchMode.Exact,
        2 => MatchMode.Wildcard,
        3 => MatchMode.Regex,
        4 => MatchMode.NotContains,
        _ => MatchMode.Contains,
    };

    /// <summary>解析 HH:MM 为一天内分钟数（0..1439）；格式非法返回 false。</summary>
    private static bool TryParseHm(string text, out int minute)
    {
        minute = 0;
        var parts = (text ?? "").Trim().Split(':');
        if (parts.Length != 2) return false;
        if (!int.TryParse(parts[0], out var h) || !int.TryParse(parts[1], out var m)) return false;
        if (h < 0 || h > 23 || m < 0 || m > 59) return false;
        minute = h * 60 + m;
        return true;
    }

    /// <summary>构造设备 Id 形态叶子（兼容旧规则）；未选择设备时返回 null 并显示错误。</summary>
    private ConditionNode? BuildDeviceLeaf()
    {
        var deviceId = ParseDeviceInput(CmbDevice.Text);
        if (string.IsNullOrWhiteSpace(deviceId))
        {
            ShowError("请先选择或输入设备，再保存条件。");
            CmbDevice.Focus(FocusState.Programmatic);
            return null;
        }
        return new ConditionNode
        {
            DeviceId = deviceId,
            State = EnumText.ParseCondition(CmbState.SelectedItem?.ToString() ?? ""),
            StartupPolicy = SelectedDeviceStartupPolicy(),
        };
    }

    private string _condLastError = "";

    private void ShowError(string msg)
    {
        _condLastError = msg;
        // 条件表单打开时同时给出内联校验提示，避免只靠底部短暂 Toast
        if (CondEditView is not null && CondEditView.Visibility == Visibility.Visible &&
            CondFormErrorBox is not null)
        {
            TxtCondFormError.Text = msg;
            CondFormErrorBox.Visibility = Visibility.Visible;
        }
        ShowToast(msg, ToastKind.Error);
    }

    private static string ParseDeviceId(string label)
    {
        // 形如 "Name (vid:pid)" → 提取括号内 Id；纯 Id 直接返回
        int open = label.LastIndexOf('(');
        int close = label.LastIndexOf(')');
        return open >= 0 && close > open ? label[(open + 1)..close] : label.Trim();
    }

    // ================================================================ 三类列表共用交互
    // 拖动把手重排 + 多选复选框 + 每行「更多」（删除/禁用/启用）

    private List<EditorRow>? _dragRows;       // 本次拖动携带的行
    private List<EditorRow>? _preDragOrder;   // 拖动前顺序，用于非法落点回滚

    private void DragHandle_PointerPressed(object sender, PointerRoutedEventArgs e)
    {
        _dragHandleArmed = true;
    }

    private void DragHandle_PointerReleased(object sender, PointerRoutedEventArgs e) => _dragHandleArmed = false;

    /// <summary>只允许从行尾把手发起拖动；从其它区域按下时取消重排，避免误拖。</summary>
    private void List_DragItemsStarting(object sender, DragItemsStartingEventArgs e)
    {
        if (!_dragHandleArmed) { e.Cancel = true; return; }
        _dragHandleArmed = false;
        if (sender is ListView list && list.ItemsSource is IEnumerable<EditorRow> src)
        {
            _preDragOrder = src.ToList();
            _dragRows = e.Items.OfType<EditorRow>().ToList();
        }
        else { _preDragOrder = null; _dragRows = null; }
    }

    /// <summary>拖动结束后按当前显示顺序回写草稿，并重绘列表。</summary>
    private void List_DragItemsCompleted(ListViewBase sender, DragItemsCompletedEventArgs e)
    {
        if (sender is not ListView list || list.ItemsSource is not IEnumerable<EditorRow> src) return;
        string kind = ListKind(list);
        if (kind.Length == 0) return;
        var ordered = src.ToList();
        // 顺序确有变化才记撤销点，避免无意义的“拖了又放回原位”产生一次撤销
        if (_preDragOrder is not null && !ordered.SequenceEqual(_preDragOrder)) RecordUndoPoint();
        switch (kind)
        {
        case "condition":
            if (!ApplyDragDepth(ordered, out var adjusted)) adjusted = _preDragOrder ?? ordered;
            RebuildConditionGroups(adjusted);
            break;
        case "exclude":
            _draft.Exclusions.Children = ordered.Select(r => (ConditionNode)r.Model).ToList();
            break;
        case "chain":
            // v1.8.2：启动链列表拖动重排——按列表里 ChainItem 的新顺序重写 StartChain.Items
            ReorderChainItems(_draft.StartChain, ordered);
            RefreshChainViews();
            break;
        case "stop":
            // v1.8.2：拔出链列表（附加项目）拖动重排
            ReorderChainItems(_draft.StopChain, ordered);
            RefreshChainViews();
            break;
        case "app":
            ReplaceChainKind(_draft.StartChain, ChainItemKind.Application, ordered.Select(r => (ApplicationConfig)r.Model));
            break;
        case "svc":
            ReplaceChainKind(_draft.StartChain, ChainItemKind.Service, ordered.Select(r => (ServiceActionConfig)r.Model));
            break;
        }
        _dragRows = null;
        _preDragOrder = null;
        RefreshKind(kind);
    }

    /// <summary>链列表拖动重排（v1.8.2）：按列表中 ChainItem 行的新顺序重排链内 Items。
    /// 列表可能含阶段标题行（Model 为 null），只按 ChainItem 行取顺序。</summary>
    private static void ReorderChainItems(ChainConfig chain, List<EditorRow> ordered)
    {
        var newOrder = ordered.Where(r => r.Model is ChainItem).Select(r => (ChainItem)r.Model).ToList();
        if (newOrder.Count != chain.Items.Count) return;   // 不一致则不重排，避免丢项
        chain.Items.Clear();
        chain.Items.AddRange(newOrder);
    }

    /// <summary>
    /// 拖动落点自动调整缩进层级：紧跟在条件组行下方 → 进入该组；紧跟在普通行下方 → 与其同级。
    /// 这样把条件拖到组行下方即可入组，拖到组外即移回根组，无需菜单操作。
    /// 若把条件组拖到自己的后代之后，返回 false 由调用方回滚，避免形成父子环。
    /// </summary>
    private bool ApplyDragDepth(List<EditorRow> ordered, out List<EditorRow> adjusted)
    {
        adjusted = ordered;
        var draggedModels = new HashSet<object>(
            (_dragRows ?? Enumerable.Empty<EditorRow>()).Select(r => r.Model));
        if (draggedModels.Count == 0) return true;

        var result = new List<EditorRow>(ordered.Count);
        for (int i = 0; i < ordered.Count; ++i)
        {
            var row = ordered[i];
            if (!draggedModels.Contains(row.Model))
            {
                result.Add(row);
                continue;
            }
            var prev = i > 0 ? ordered[i - 1] : null;
            int newDepth = prev is null ? 0 : prev.IsGroup ? prev.Depth + 1 : prev.Depth;
            // 禁止把条件组拖到自身后代行之后
            if (prev is not null && row.Model is ConditionNode groupNode && groupNode.IsGroup &&
                prev.Model is ConditionNode prevNode && ContainsNode(groupNode.Group, prevNode))
                return false;
            result.Add(new EditorRow
            {
                Kind = row.Kind,
                Model = row.Model,
                Text = row.Text,
                Enabled = row.Enabled,
                IsGroup = row.IsGroup,
                Depth = newDepth,
                ParentGroup = row.ParentGroup,
                IsSelected = row.IsSelected,
            });
        }
        adjusted = result;
        return true;
    }

    private string ListKind(ListView list) => list switch
    {
        _ when list == ConditionTree => "condition",
        _ when list == ExclusionList => "exclude",
        _ when list == StartChainList => "chain",
        _ when list == StopChainList => "stop",
        _ => "",
    };

    private ListView ListOf(string kind) => kind switch
    {
        "condition" => ConditionTree,
        "exclude" => ExclusionList,
        "chain" => StartChainList,
        "app" => StartChainList,
        "svc" => StartChainList,
        "action" => StartChainList,
        "stop" => StopChainList,
        _ => StartChainList,
    };

    private FrameworkElement BarOf(string kind) => kind switch
    {
        "condition" => CondSelectionBar,
        "exclude" => ExclSelectionBar,
        "chain" => ChainSelectionBar,
        "app" => ChainSelectionBar,
        "svc" => ChainSelectionBar,
        // v1.8.2.2：拔出链批量工具条（Tag=stop）
        "stop" => StopSelectionBar,
        "action" => ChainSelectionBar,
        _ => ChainSelectionBar,
    };

    private void RefreshKind(string kind)
    {
        switch (kind)
        {
        case "condition": LoadConditionRows(); break;
        case "exclude": LoadExclusions(); break;
        case "chain":
        case "app":
        case "svc":
        case "action":
            LoadAppList(selectFirst: false); break;
        // v1.8.2.2：拔出链批量操作后刷新链视图（行对象重建，保持勾选态清零）
        case "stop": RefreshChainViews(); break;
        }
    }

    /// <summary>批量操作的目标行：行内复选框勾选的行（SelectionMode=None，选择由复选框承载）。</summary>
    private List<EditorRow> SelectedRows(string kind) =>
        (ListOf(kind).ItemsSource as IEnumerable<EditorRow> ?? Enumerable.Empty<EditorRow>())
        .Where(r => r.IsSelected).ToList();

    /// <summary>行内复选框勾选变化：刷新批量工具条与「新条件将加入哪里」提示（_syncing 重建期间不触发）。</summary>
    private void RowSelect_Changed(object sender, RoutedEventArgs e)
    {
        if (_syncing) return;
        // x:Bind TwoWay 写回 EditorRow.IsSelected 与 Checked/Unchecked 事件的先后顺序
        // 不保证；当场统计可能读到旧值，导致多选工具条与「新条件将加入」偶发不更新。
        // 排到下一帧再读勾选态，确保读到的是绑定写回后的结果。
        DispatcherQueue.TryEnqueue(Microsoft.UI.Dispatching.DispatcherQueuePriority.Normal, () =>
        {
            UpdateSelectionBars();
            RefreshInsertTarget();
        });
    }

    /// <summary>
    /// 批量工具条显隐与固定状态 Toast 的「已选 N 项」计数。
    /// 计数已从四行选择工具条迁至底部固定 Toast：工具条只保留等高按钮，
    /// 不再有文本与按钮混排的对齐问题；固定 Toast 不自动消失、无选择时隐藏。
    /// </summary>
    private void UpdateSelectionBars()
    {
        // 四个唯一列表（chain/app/svc/action 共用 StartChainList，只计一次；
        // stop 为 v1.8.2.2 纳入的拔出链）
        int total = 0;
        foreach (var kind in new[] { "condition", "exclude", "chain", "stop" })
        {
            int n = SelectedRows(kind).Count;
            BarOf(kind).Visibility = n > 0 ? Visibility.Visible : Visibility.Collapsed;
            total += n;
        }
        StatusToastBorder.Visibility = total > 0 ? Visibility.Visible : Visibility.Collapsed;
        if (total > 0)
        {
            StatusToastText.Text = L10n.Translate($"已选 {total} 项");
            // 同步为 Automation Name：纯 TextBlock 只有具备 Name 才会进 UIA 树（读屏器/验收脚本都依赖）
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(StatusToastText, StatusToastText.Text);
        }
    }

    /// <summary>菜单打开时按当前启用状态决定「禁用」/「启用」哪一项可用。</summary>
    /// <summary>
    /// 行内「更多」按钮：点击时一次性构造完整菜单再 ShowAt。
    /// 不在 MenuFlyout.Opening 回调里改子菜单树（Visibility / Items.Clear + Add）：
    /// WinUI 在 Opening 期间仍在构造 popup，改动菜单树会触发重入，表现为点开菜单后
    /// 「编辑」无响应或整页卡死。每次点击都生成全新菜单，也没有跨行状态残留。
    /// </summary>
    private void RowMenuButton_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not EditorRow row) return;
        _menuRow = row;
        var flyout = new MenuFlyout
        {
            Placement = FlyoutPlacementMode.Bottom,
            XamlRoot = btn.XamlRoot,
        };
        _rowFlyout = flyout;

        // 「移入条件组」子菜单在这里（ShowAt 之前）填好，排除自身及后代防止成环
        if (row.Kind == "condition")
        {
            var sub = new MenuFlyoutSubItem { Text = "移入条件组", Tag = "movetogroup" };
            Localize.Apply(sub, "Tip.Editor.RowMoveToGroup",
                "把本条移动到指定的条件组，或移回根组；也可直接按住把手拖到组行下方");
            FillMoveTargetItems(sub.Items, new[] { row });
            flyout.Items.Add(sub);
        }
        if (row.IsGroup)
        {
            var addChild = new MenuFlyoutItem { Text = "在组内新建条件", Tag = "addchild" };
            Localize.Apply(addChild, "Tip.Editor.RowAddChild",
                "仅条件组可用：直接在本组内新增一条设备条件");
            addChild.Click += RowMenu_AddChild_Click;
            flyout.Items.Add(addChild);
        }
        flyout.Items.Add(MakeRowMenuItem("编辑", "edit", "Tip.Editor.RowEdit", "编辑这一条", RowMenu_Edit_Click));
        // v1.8.2：从启动项导入的程序项 → 「恢复自启动」并入行「更多」菜单（原工具栏按钮已移除）
        if (row.Model is ChainItem ci && ci.Kind == ChainItemKind.Application &&
            !string.IsNullOrEmpty(ci.App.SourceStartupName))
        {
            flyout.Items.Add(MakeRowMenuItem("恢复自启动", "restorestartup", "Tip.Editor.RestoreStartup",
                "把被本规则接管/禁用的自启动项恢复为系统默认", RowMenu_RestoreStartup_Click));
        }
        flyout.Items.Add(MakeRowMenuItem("删除", "delete", "Tip.Editor.RowDelete", "删除这一条", RowMenu_Delete_Click));
        if (row.Enabled)
            flyout.Items.Add(MakeRowMenuItem("禁用", "disable", "Tip.Editor.RowDisable",
                "禁用这一条（保留但不再生效）", RowMenu_Disable_Click));
        else
            flyout.Items.Add(MakeRowMenuItem("启用", "enable", "Tip.Editor.RowEnable",
                "重新启用这一条", RowMenu_Enable_Click));

        // 动态菜单（含子菜单）不在可视化树里，显示前按当前语言翻译一次
        L10n.ApplyTo(flyout);
        try
        {
            flyout.ShowAt(btn);
        }
        catch (Exception ex)
        {
            Diag.Log("RowMenuButton_Click 显示菜单失败: " + ex);
            ShowError("无法打开操作菜单：" + ex.Message);
        }
    }

    private static MenuFlyoutItem MakeRowMenuItem(string text, string tag, string tipKey,
                                                  string tipFallback, RoutedEventHandler click)
    {
        var item = new MenuFlyoutItem { Text = L10n.Translate(text), Tag = tag };
        Localize.Apply(item, tipKey, tipFallback);
        item.Click += click;
        return item;
    }

    // ================================================================ 条件转移（单条 / 批量 / 拖动）

    /// <summary>菜单项 Tag：目标组路径 + 本次要移动的行，单条与批量共用一套点击处理。</summary>
    private sealed record MoveTarget(string Path, ConditionGroup Group, List<EditorRow> Rows);

    /// <summary>把「根组 + 所有合法条件组」填入移动菜单；排除移动节点自身及其后代，避免嵌套成环。</summary>
    private void FillMoveTargetItems(IList<MenuFlyoutItemBase> items, IReadOnlyList<EditorRow> movingRows)
    {
        items.Clear();
        var moving = movingRows.Where(r => r.Kind == "condition" && r.Model is ConditionNode)
                               .Select(r => (ConditionNode)r.Model).ToList();
        if (moving.Count == 0) return;

        var targets = new List<(string Path, ConditionGroup Group, string Label)>
        {
            ("root", RootGroup, "根组（移出条件组）"),
        };
        CollectGroupTargets(RootGroup, "", 0, moving, targets);
        foreach (var (path, group, label) in targets)
        {
            var item = new MenuFlyoutItem
            {
                Text = L10n.Translate(label),
                Tag = new MoveTarget(path, group, movingRows.ToList()),
            };
            item.Click += RowMenu_MoveToGroup_Click;
            items.Add(item);
        }
    }

    private static void CollectGroupTargets(ConditionGroup g, string pathPrefix, int depth,
                                            IReadOnlyList<ConditionNode> moving,
                                            List<(string Path, ConditionGroup Group, string Label)> targets)
    {
        for (int i = 0; i < g.Children.Count; ++i)
        {
            var n = g.Children[i];
            if (!n.IsGroup) continue;
            string path = pathPrefix.Length == 0 ? i.ToString() : pathPrefix + "." + i;
            // 若候选组位于任一待移动组内部，把该组移进去会形成父子环
            if (!moving.Any(m => m.IsGroup && ContainsNode(n.Group, m)))
            {
                string indent = depth == 0 ? "" : new string(' ', depth * 2);
                targets.Add((path, n.Group,
                    $"{indent}条件组 {targets.Count}（{EnumText.Logic(n.Group.Logic)}，{n.Group.Children.Count} 项）"));
            }
            CollectGroupTargets(n.Group, path, depth + 1, moving, targets);
        }
    }

    private static bool ContainsNode(ConditionGroup g, ConditionNode target)
    {
        foreach (var n in g.Children)
        {
            if (ReferenceEquals(n, target)) return true;
            if (n.IsGroup && ContainsNode(n.Group, target)) return true;
        }
        return false;
    }

    /// <summary>按目标路径解析当前草稿中的条件组（"root" 表示根组）。</summary>
    private ConditionGroup? GroupByPath(string path)
    {
        if (path == "root") return RootGroup;
        ConditionGroup cur = RootGroup;
        foreach (var part in path.Split('.'))
        {
            if (!int.TryParse(part, out int idx) || idx < 0 || idx >= cur.Children.Count) return null;
            var n = cur.Children[idx];
            if (!n.IsGroup) return null;
            cur = n.Group;
        }
        return cur;
    }

    /// <summary>单条与批量共用的「移入条件组」点击处理。</summary>
    private void RowMenu_MoveToGroup_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as MenuFlyoutItem)?.Tag is not MoveTarget mt) return;
        MoveRowsIntoGroup(mt.Rows, GroupByPath(mt.Path), mt.Path);
    }

    /// <summary>多选工具条「移入条件组」：弹出目标组菜单，批量转移勾选条件。</summary>
    private void BtnBatchMoveToGroup_Click(object sender, RoutedEventArgs e)
    {
        var rows = SelectedRows("condition");
        if (rows.Count == 0) return;
        var flyout = new MenuFlyout { Placement = Microsoft.UI.Xaml.Controls.Primitives.FlyoutPlacementMode.Bottom };
        FillMoveTargetItems(flyout.Items, rows);
        L10n.ApplyTo(flyout);
        flyout.ShowAt(BtnBatchMoveToGroup);
    }

    /// <summary>
    /// 把已存在的条件节点移动到目标组：保留节点上的启动策略、禁用状态等全部字段；
    /// 自动跳过已选组的后代节点（避免父子一起移动造成重复），并禁止移入自身/后代。
    /// </summary>
    private void MoveRowsIntoGroup(IReadOnlyList<EditorRow> rows, ConditionGroup? target, string targetPath)
    {
        if (target is null) return;
        var selected = new HashSet<ConditionNode>(
            rows.Where(r => r.Kind == "condition").Select(r => r.Model).OfType<ConditionNode>());
        var moving = new List<ConditionNode>();
        CollectTopmostSelected(RootGroup, selected, false, moving);
        // 再次兜底：任何待移动组都不能移入自身或其后代
        moving.RemoveAll(n => n.IsGroup && ContainsNode(target, n));
        if (moving.Count == 0)
        {
            ShowToast("没有可移动的条件（可能已经在目标组中）。", ToastKind.Info);
            return;
        }

        // 记录原父组，先从原组摘除，再按原顺序追加到目标组末尾
        var origins = new List<(ConditionNode Node, ConditionGroup From)>();
        foreach (var n in moving)
        {
            var from = FindParentGroup(RootGroup, n);
            if (from is null) continue;
            origins.Add((n, from));
        }
        RecordUndoPoint();
        foreach (var (n, from) in origins) from.Children.Remove(n);
        foreach (var (n, _) in origins) target.Children.Add(n);

        ClearRowSelection("condition");
        LoadConditionRows();
        string dest = targetPath == "root" ? "根组" : $"条件组 {targetPath}";
        ShowToast($"已将 {origins.Count} 项移入{dest}。", ToastKind.Success);
    }

    /// <summary>深度优先收集被选中的节点；若其祖先也已选中，则只移动祖先，防止重复。</summary>
    private static void CollectTopmostSelected(ConditionGroup g, HashSet<ConditionNode> selected,
                                               bool ancestorSelected, List<ConditionNode> result)
    {
        foreach (var n in g.Children)
        {
            bool take = selected.Contains(n) && !ancestorSelected;
            if (take) result.Add(n);
            if (n.IsGroup) CollectTopmostSelected(n.Group, selected, ancestorSelected || take, result);
        }
    }

    private static ConditionGroup? FindParentGroup(ConditionGroup g, ConditionNode target)
    {
        foreach (var n in g.Children)
        {
            if (ReferenceEquals(n, target)) return g;
            if (n.IsGroup)
            {
                var found = FindParentGroup(n.Group, target);
                if (found is not null) return found;
            }
        }
        return null;
    }

    /// <summary>组行「⋯ → 在组内新建条件」：直接把设备条件加进这个组，无需先勾选。</summary>
    private void RowMenu_AddChild_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { IsGroup: true, Model: ConditionNode n }) return;
        EnterConditionEdit(ConditionEditKind.NewLeaf, insertInto: n.Group);
    }

    private EditorRow? RowFromMenuSender(object sender)
    {
        // WinUI 的 MenuFlyoutItem 在 DataTemplate 中无法可靠反查 Target，
        // 由 RowMenu_Opening 记录当前行对象（同一时刻只有一个菜单展开）。
        return _menuRow;
    }

    private async void RowMenu_Delete_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate("确认删除"),
            Content = L10n.Translate("确定删除该条目？此操作可通过「撤销」还原。"),
            PrimaryButtonText = L10n.Translate("删除"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await Helpers.DialogHost.ShowAsync(dialog) != ContentDialogResult.Primary) return;
            DeleteRows(row.Kind, new[] { row });
        ShowToast("已删除该条目。", ToastKind.Info);
    }

    private void RowMenu_Disable_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
            SetRowsEnabled(row.Kind, new[] { row }, false);
    }

    private void RowMenu_Enable_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
            SetRowsEnabled(row.Kind, new[] { row }, true);
    }

    /// <summary>任务书 Phase 3：列表行双击直接进入编辑（与「编辑所选」一致）。</summary>
    private void EditorRow_DoubleTapped(object sender, Microsoft.UI.Xaml.Input.DoubleTappedRoutedEventArgs e)
    {
        if (sender is not FrameworkElement fe || fe.Tag is not EditorRow row) return;
        e.Handled = true;
        switch (row.Kind)
        {
        case "chain":
            // 统一链行：按 ChainItem 类型展开对应编辑表单
            if (row.Model is ChainItem it) OpenChainItemForEdit(it);
            break;
        case "app": OpenAppForEdit(row.Model as ApplicationConfig); break;
        case "svc": OpenSvcForEdit(row.Model as ServiceActionConfig); break;
        case "action": OpenActionForEdit(row.Model as ActionStep); break;
        case "condition":
        case "exclude":
            if (row.Model is ConditionNode n) OpenConditionForEdit(row, n);
            break;
        }
    }

    /// <summary>统一链行双击/「编辑所选」入口：按类型打开程序 / 服务 / 动作表单。</summary>
    private void OpenChainItemForEdit(ChainItem it)
    {
        // v1.8.2：记录正在编辑的链项（程序表单的 AppOp 写回 / 停止链定位都用它）
        _appFormChainItem = it;
        switch (it.Kind)
        {
        case ChainItemKind.Application:
            _selectedApp = it.App;
            _appListIndex = -1;
            _appFormToStopChain = _draft.StopChain.Items.Contains(it);
            FillAppForm(it.App);
            EnterView(AppFormShell, AppFormShell, ViewMode.AppEdit);
            TxtAppName.Focus(FocusState.Programmatic);
            break;
        case ChainItemKind.Service:
            _selectedSvc = it.Service;
            _svcListIndex = -1;
            _svcFormChainItem = it;
            _svcFormToStopChain = _draft.StopChain.Items.Contains(it);
            FillSvcForm(it.Service);
            EnsureServiceCatalogAsync();
            EnterView(SvcFormShell, SvcFormShell, ViewMode.SvcEdit);
            TxtSvcName.Focus(FocusState.Programmatic);
            break;
        default:
            _selectedAction = it.Action;
            EnterActionEdit(it.Action);
            break;
        }
    }

    private void OpenAppForEdit(ApplicationConfig? app)
    {
        if (app is null) return;
        int idx = _draft.Applications.IndexOf(app);
        if (idx < 0) return;
        _selectedApp = app;
        _appListIndex = idx;
        // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把停止策略整块错误隐藏）
        _appFormChainItem = null;
        _appFormToStopChain = false;
        FillAppForm(app);
        EnterView(AppFormShell, AppFormShell, ViewMode.AppEdit);
        TxtAppName.Focus(FocusState.Programmatic);
    }

    private void OpenSvcForEdit(ServiceActionConfig? svc)
    {
        if (svc is null) return;
        int idx = _draft.Services.IndexOf(svc);
        if (idx < 0) return;
        _selectedSvc = svc;
        _svcListIndex = idx;
        // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把「设备拔出时」整列错误隐藏）
        _svcFormChainItem = null;
        _svcFormToStopChain = false;
        FillSvcForm(svc);
        EnterView(SvcFormShell, SvcFormShell, ViewMode.SvcEdit);
        TxtSvcName.Focus(FocusState.Programmatic);
    }

    private void OpenActionForEdit(ActionStep? step)
    {
        if (step is null) return;
        _selectedAction = step;
        EnterActionEdit(step);
    }

    private void OpenConditionForEdit(EditorRow row, ConditionNode node)
    {
        var kind = node.IsGroup ? ConditionEditKind.EditGroup : ConditionEditKind.EditLeaf;
        EnterConditionEdit(kind, target: node, inExclusion: row.Kind == "exclude",
                           editGroup: row.ParentGroup);
        EnterView(CondListView, CondEditView, ViewMode.ConditionEdit);
        TxtCondFormTitle.Focus(FocusState.Programmatic);
    }

    private static void SetEnabled(EditorRow row, bool enabled)
    {
        switch (row.Model)
        {
        case ConditionNode n: n.Enabled = enabled; break;
        case ApplicationConfig a: a.Enabled = enabled; break;
        case ServiceActionConfig s: s.Enabled = enabled; break;
        case ActionStep st: st.Enabled = enabled; break;
        // 统一链项：启停直接作用在链项本身（保留底层对象的 Enabled 供投影展示）
        case ChainItem it:
            it.Enabled = enabled;
            if (it.Kind == ChainItemKind.Application) it.App.Enabled = enabled;
            else if (it.Kind == ChainItemKind.Service) it.Service.Enabled = enabled;
            else it.Action.Enabled = enabled;
            break;
        }
    }

    private void SetRowsEnabled(string kind, IEnumerable<EditorRow> rows, bool enabled)
    {
        var list = rows.ToList();
        if (list.Count == 0) return;
        RecordUndoPoint();
        ClearRowSelection(kind);   // 刷新后行对象重建，先清勾选态
        foreach (var r in list) SetEnabled(r, enabled);
        if (kind == "app") RefreshDiscCustomApp();
        RefreshKind(kind);
        RefreshChainViews();
        // v1.8.2.2 修复：批量启停后勾选态已清空，必须刷新批量工具条可见性。
        // 此前只依赖 RefreshKind 内部分支调用（chain→LoadAppList 有、stop→RefreshChainViews 无），
        // 导致停止链批量操作后工具条残留显示（勾选数 0 却仍在）。
        UpdateSelectionBars();
        ShowToast($"已{(enabled ? "启用" : "禁用")} {list.Count} 项。", ToastKind.Info);
    }

    /// <summary>清空某类列表的复选框勾选（批量操作后行对象会重建）。</summary>
    private void ClearRowSelection(string kind)
    {
        _syncing = true;
        foreach (var r in AllRows(kind)) r.IsSelected = false;
        _syncing = false;
    }

    private void DeleteRows(string kind, IEnumerable<EditorRow> rows)
    {
        var list = rows.ToList();
        if (list.Count == 0) return;
        RecordUndoPoint();
        foreach (var r in list)
        {
            switch (kind, r.Model)
            {
            case ("condition", ConditionNode n):
                r.ParentGroup.Children.Remove(n);
                break;
            case ("exclude", ConditionNode n):
                _draft.Exclusions.Children.Remove(n);
                break;
            // 统一链（含历史 app/svc/action tag，均落在 StartChainList）：
            // 直接按 ChainItem 删除，不再区分类型。
            case ("chain", ChainItem it):
                _draft.StartChain.Items.Remove(it);
                break;
            case ("stop", ChainItem it):
                _draft.StopChain.Items.Remove(it);
                break;
            case ("app", ApplicationConfig a):
                RemoveChainItemOf(_draft.StartChain, ChainItemKind.Application, a);
                break;
            case ("svc", ServiceActionConfig s):
                RemoveChainItemOf(_draft.StartChain, ChainItemKind.Service, s);
                break;
            case ("action", ActionStep st):
                RemoveChainItemOf(_draft.StartChain, ChainItemKind.Action, st);
                break;
            }
        }
        // 只在删掉的是「当前正在编辑的条目」或表单本来就是空的时候清空表单；
        // 否则删除另一条不应抹掉用户正在填写的新程序/服务草稿。
        if (kind is "app" or "chain")
        {
            if (_selectedApp is null || list.Any(r => ReferenceEquals(r.Model, _selectedApp))
                || list.Any(r => r.Model is ChainItem ci && ci.Kind == ChainItemKind.Application && ReferenceEquals(ci.App, _selectedApp))
                || IsAppFormEmpty())
                ClearAppForm();
            RefreshDiscCustomApp();
        }
        if (kind is "svc" or "chain" &&
            (_selectedSvc is null || list.Any(r => ReferenceEquals(r.Model, _selectedSvc))
                || list.Any(r => r.Model is ChainItem ci && ci.Kind == ChainItemKind.Service && ReferenceEquals(ci.Service, _selectedSvc))
                || IsSvcFormEmpty()))
            ClearSvcForm();
        RefreshKind(kind);
        RefreshChainViews();
        // v1.8.2.2 修复：与 SetRowsEnabled 同理——批量删除后勾选态已清，
        // stop 等不经过 LoadAppList 的 kind 需显式刷新批量工具条可见性。
        UpdateSelectionBars();
    }

    /// <summary>按底层对象从链中移除对应 ChainItem（历史 app/svc/action kind 的删除路径）。</summary>
    private static void RemoveChainItemOf<T>(ChainConfig chain, ChainItemKind kind, T obj)
    {
        var toRemove = chain.Items.FirstOrDefault(i => i.Kind == kind &&
            (kind == ChainItemKind.Application && ReferenceEquals(i.App, obj)
             || kind == ChainItemKind.Service && ReferenceEquals(i.Service, obj)
             || kind == ChainItemKind.Action && ReferenceEquals(i.Action, obj)));
        if (toRemove is not null) chain.Items.Remove(toRemove);
    }

    /// <summary>工具条 Tag 历史上有 "cond" 与 "condition" 两种写法，统一归一化，
    /// 避免批量操作打到错误的列表（此前 "cond" 落到了 ListOf 的默认分支 AppList）。</summary>
    private static string NormalizeKind(string kind) => kind == "cond" ? "condition" : kind;

    /// <summary>全选/取消全选：直接改行内复选框绑定值（TwoWay 会同步 UI）。</summary>
    private void BtnSelectAll_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        if (kind.Length == 0) return;
        _syncing = true;
        foreach (var r in AllRows(kind)) r.IsSelected = true;
        _syncing = false;
        UpdateSelectionBars();
        if (kind == "condition") RefreshInsertTarget();   // 全选会改变「新条件将加入」的落点提示
    }

    private void BtnSelectNone_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        if (kind.Length == 0) return;
        _syncing = true;
        foreach (var r in AllRows(kind)) r.IsSelected = false;
        _syncing = false;
        UpdateSelectionBars();
        if (kind == "condition") RefreshInsertTarget();
    }

    /// <summary>某类列表当前展示的全部行对象。</summary>
    private List<EditorRow> AllRows(string kind) =>
        (ListOf(kind).ItemsSource as IEnumerable<EditorRow> ?? Enumerable.Empty<EditorRow>()).ToList();

    private async void BtnBatchDelete_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        var rows = SelectedRows(kind);
        if (rows.Count == 0) return;
        // 任务书 Phase 3/5：删除前确认
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate("确认删除"),
            Content = L10n.Translate($"确定删除选中的 {rows.Count} 项？此操作可通过「撤销」还原。"),
            PrimaryButtonText = L10n.Translate("删除"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await Helpers.DialogHost.ShowAsync(dialog) != ContentDialogResult.Primary) return;
        DeleteRows(kind, rows);
        ShowToast($"已删除 {rows.Count} 项。", ToastKind.Info);
    }

    private void BtnBatchDisable_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        SetRowsEnabled(kind, SelectedRows(kind), false);
    }

    private void BtnBatchEnable_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        SetRowsEnabled(kind, SelectedRows(kind), true);
    }

    private void ExclusionList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    // ================================================================ 排除条件（Exclude 组）

    /// <summary>刷新排除条件列表与空态提示（Exclude 组默认 OR：任一命中即否决）。</summary>
    private void LoadExclusions()
    {
        _syncing = true;
        ExclusionList.ItemsSource = _draft.Exclusions.Children
            .Select(n => new EditorRow
            {
                Kind = "exclude",
                Model = n,
                Text = L10n.Translate(RuleDisplay.ConditionText(n)),
                ToolTip = RuleDisplay.ConditionToolTip(n),
                Enabled = n.Enabled,
                ParentGroup = _draft.Exclusions,
            }).ToList();
        _syncing = false;
        TxtNoExclusion.Visibility = _draft.Exclusions.Children.Count == 0
            ? Visibility.Visible : Visibility.Collapsed;
        BtnClearExclusions.IsEnabled = _draft.Exclusions.Children.Count > 0;
        UpdateSelectionBars();
    }

    private void BtnClearExclusions_Click(object sender, RoutedEventArgs e)
    {
        RecordUndoPoint();
        _draft.Exclusions.Children.Clear();
        LoadExclusions();
    }

    // ================================================================ 启动程序

    private void FillAppPanel()
    {
        _syncing = true;
        CmbAppPolicy.ItemsSource = EnumText.InstanceValues.Select(EnumText.Instance).ToList();
        // 停止策略（v4 起归属到每个程序，属于程序表单的一部分）
        CmbDiscAction.ItemsSource = EnumText.DisconnectValues.Select(EnumText.Disconnect).ToList();
        // 「拔出时启动的程序」下拉按 Id 绑定（按名称匹配会撞重名程序）
        CmbDiscCustomApp.DisplayMemberPath = "Name";
        CmbDiscCustomApp.SelectedValuePath = "Id";
        RefreshDiscCustomApp();
        _syncing = false;

        TxtAppName.TextChanged += AppForm_Changed;
        TxtAppPath.TextChanged += AppForm_Changed;
        TxtAppWorkDir.TextChanged += AppForm_Changed;
        TxtAppArgs.TextChanged += AppForm_Changed;
        TxtAppDelay.TextChanged += AppForm_Changed;
        CmbAppPolicy.SelectionChanged += AppForm_Changed;
        ChkAppMin.Checked += AppForm_Changed;
        ChkAppMin.Unchecked += AppForm_Changed;
        ChkAppHidden.Checked += AppForm_Changed;
        ChkAppHidden.Unchecked += AppForm_Changed;
        ChkAppWait.Checked += AppForm_Changed;
        ChkAppWait.Unchecked += AppForm_Changed;
        ChkAppAdmin.Checked += AppForm_Changed;
        ChkAppAdmin.Unchecked += AppForm_Changed;
        // 停止策略字段：变化只标脏，随程序表单一起由右上角按钮落库
        CmbDiscAction.SelectionChanged += AppDisc_Changed;
        CmbDiscCustomApp.SelectionChanged += AppDisc_Changed;
        TxtDiscGrace.TextChanged += AppDisc_Changed;
        TxtDiscCustomDelay.TextChanged += AppDisc_Changed;
        ChkDiscForce.Checked += AppDisc_Changed;
        ChkDiscForce.Unchecked += AppDisc_Changed;
    }

    /// <summary>程序在列表中的显示文本（空白程序显式标注）。</summary>
    private static string AppLabel(ApplicationConfig a) =>
        string.IsNullOrWhiteSpace(a.Path) && string.IsNullOrWhiteSpace(a.Name)
            ? "（未设置路径）"
            : string.IsNullOrWhiteSpace(a.Name) ? a.Path : a.Name;

    // ================================================================ 统一执行链（v1.6.0）
    // 启动执行链只有一条链列表：程序 / 服务 / 动作 / 流程控制全部作为 ChainItem 出现在
    // StartChainList 中。三个编辑表单（App/Svc/ActionEditView）仅作为编辑容器按类型展开。

    /// <summary>链项显示文本：程序=名称/路径，服务=显示名（服务名），动作/流程=类型+摘要。</summary>
    private string ChainItemText(ChainItem it) => it.Kind switch
    {
        ChainItemKind.Application => AppLabel(it.App),
        ChainItemKind.Service => SvcLabel(it.Service),
        _ => ActionLabel(it.Action),
    };

    /// <summary>链项描述：按类型给出二级说明（路径 / 动作摘要 / 服务动作）。</summary>
    private string ChainItemDesc(ChainItem it) => it.Kind switch
    {
        ChainItemKind.Application => it.App.Path,
        ChainItemKind.Service => L10n.Translate(ServiceKindLabel(
            it.Service.DisconnectAction != ServiceActionKind.None
                ? it.Service.DisconnectAction : it.Service.ConnectAction)),
        _ => RuleDisplay.ActionStepText(it.Action, _draft),
    };

    /// <summary>把启动链重建为可交互的统一链列表。</summary>
    private void LoadAppList(bool selectFirst)
    {
        // 统一链：列表即 StartChainList（程序/服务/动作/流程同列），分类列表已合并
        // v1.8.2：UI 不再显示阶段头行（无阶段编辑入口，所有项同在 Stage 0）；链项行统一带拖动把手
        var rows = ChainOverviewRows(_draft.StartChain, "chain", showStageHeaders: false, draggable: true)
            .Where(r => r.Model is ChainItem).ToList();
        _syncing = true;
        StartChainList.ItemsSource = rows;
        _syncing = false;
        TxtNoStartChain.Visibility = _draft.StartChain.Items.Count == 0
            ? Visibility.Visible : Visibility.Collapsed;
        if (_draft.StartChain.Items.Count == 0)
        {
            ClearAppForm();
        }
        UpdateSelectionBars();
    }

    /// <summary>程序列表选中变化：仅保留批量工具条刷新（SelectionMode=None 下基本不触发）。</summary>
    private void AppList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    /// <summary>按「新建 / 编辑」与「有无未保存更改」刷新编辑页标题与提示。</summary>
    private void UpdateAppFormHeader()
    {
        bool creating = _selectedApp is null;
        AppFormShell.FormTitle = L10n.Translate(creating ? "新建程序" : "编辑程序");
        // P0-3：提示文案与警示色统一走 Shell（与 UpdateSvcFormHeader 同一模式）。
        AppFormShell.FormHint = L10n.Translate(
            _appFormDirty
            ? "有未保存的更改，点右上角保存"
            : creating ? "填写名称与程序路径后点右上角保存"
            : "修改后点右上角保存，或点「取消编辑」放弃本次改动")
;
        AppFormShell.FormDirty = _appFormDirty;
    }

    private void FillAppForm(ApplicationConfig a)
    {
        _syncing = true;
        TxtAppName.Text = a.Name;
        TxtAppPath.Text = a.Path;
        TxtAppWorkDir.Text = a.WorkingDirectory;
        TxtAppArgs.Text = a.Arguments;
        TxtAppDelay.Text = a.StartupDelayMs.ToString();
        CmbAppPolicy.SelectedItem = EnumText.Instance(a.InstancePolicy);
        ChkAppMin.IsChecked = a.Minimize;
        ChkAppHidden.IsChecked = a.Hidden;
        ChkAppWait.IsChecked = a.WaitForProcess;
        ChkAppAdmin.IsChecked = a.RunAsAdmin;
        ChkAppAskUser.IsChecked = a.AskUser;
        CmbDiscAction.SelectedItem = EnumText.Disconnect(a.Disconnect.Action);
        TxtDiscGrace.Text = a.Disconnect.GracePeriodMs.ToString();
        ChkDiscForce.IsChecked = a.Disconnect.ForceTerminate;
        CmbDiscCustomApp.SelectedValue = string.IsNullOrEmpty(a.Disconnect.CustomApplicationId)
            ? null : a.Disconnect.CustomApplicationId;
        TxtDiscCustomDelay.Text = a.Disconnect.CustomDelayMs.ToString();
        // v1.8.2：回填链项操作（启动/终止）
        CmbAppOp.SelectedIndex = _appFormChainItem?.AppOp == AppOperation.Terminate ? 1 : 0;
        UpdateAppDiscEnabled();
        _lastAutoName = "";
        _appFormDirty = false;
        _syncing = false;
        UpdateAppFormHeader();
    }

    private void ClearAppForm()
    {
        _syncing = true;
        TxtAppName.Text = TxtAppPath.Text = TxtAppWorkDir.Text = TxtAppArgs.Text = "";
        TxtAppDelay.Text = "2000";
        CmbAppPolicy.SelectedIndex = 0;
        ChkAppMin.IsChecked = ChkAppHidden.IsChecked = ChkAppWait.IsChecked = ChkAppAdmin.IsChecked = false;
        ChkAppAskUser.IsChecked = false;
        CmbDiscAction.SelectedItem = EnumText.Disconnect(DisconnectAction.KeepRunning);
        TxtDiscGrace.Text = "5000";
        ChkDiscForce.IsChecked = false;
        CmbDiscCustomApp.SelectedValue = null;
        TxtDiscCustomDelay.Text = "0";
        // v1.8.2：新建程序默认操作按入口链决定（停止链新建默认「终止程序」）
        CmbAppOp.SelectedIndex = _appFormToStopChain ? 1 : 0;
        UpdateAppDiscEnabled();
        _selectedApp = null;
        _appFormChainItem = null;
        _lastAutoName = "";
        _appFormDirty = false;
        _appListIndex = -1;
        _syncing = false;
        UpdateAppFormHeader();
    }

    /// <summary>表单变更只标记待保存，不直接改写列表；由右上角按钮或自动提交统一落库。</summary>
    private void AppForm_Changed(object sender, object e)
    {
        if (_syncing) return;
        // 选择 exe 后名称为空时自动用文件名命名（用户手动输入名称则不覆盖）
        if (ReferenceEquals(sender, TxtAppPath))
            AutoNameFromPath();
        // v1.8.2：切换「启动程序 / 终止程序」时立即刷新停止策略整块的显隐
        if (ReferenceEquals(sender, CmbAppOp))
            UpdateAppDiscEnabled();
        _appFormDirty = true;
        UpdateAppFormHeader();
    }

    /// <summary>
    /// 路径变化时自动命名：名称输入框为空（或仍是上一次自动填的文件名）时，
    /// 用 exe 文件名（不含扩展名）填充。用户手动输入过的名称不会被覆盖。
    /// </summary>
    private void AutoNameFromPath()
    {
        var path = TxtAppPath.Text.Trim();
        if (path.Length == 0) return;
        var fileName = System.IO.Path.GetFileNameWithoutExtension(path);
        if (fileName.Length == 0) return;
        // 空白，或仍是此前自动生成的名称（换选 exe 时跟随更新）才自动填
        if (string.IsNullOrWhiteSpace(TxtAppName.Text) ||
            TxtAppName.Text == _lastAutoName)
        {
            TxtAppName.Text = fileName;
            _lastAutoName = fileName;
            _appFormDirty = true;
        }
    }

    /// <summary>最近一次自动填充的程序名（用于「换选 exe 跟随更新，手输名不被覆盖」的判定）。</summary>
    private string _lastAutoName = "";

    /// <summary>程序表单四个主要输入是否全空（无新建/编辑草稿）。</summary>
    private bool IsAppFormEmpty() =>
        string.IsNullOrWhiteSpace(TxtAppName.Text) &&
        string.IsNullOrWhiteSpace(TxtAppPath.Text) &&
        string.IsNullOrWhiteSpace(TxtAppWorkDir.Text) &&
        string.IsNullOrWhiteSpace(TxtAppArgs.Text);

    /// <summary>服务表单是否处于无草稿状态。</summary>
    private bool IsSvcFormEmpty() =>
        string.IsNullOrWhiteSpace(TxtSvcName.Text) &&
        CmbSvcConnect.SelectedIndex <= 0 && CmbSvcDisconnect.SelectedIndex <= 0;

    /// <summary>从表单收集程序配置；名称与路径均不得为空。</summary>
    private bool TryCollectAppForm(out ApplicationConfig app, out string error)
    {
        var name = TxtAppName.Text.Trim();
        var path = TxtAppPath.Text.Trim();
        if (string.IsNullOrWhiteSpace(name))
        {
            error = "请填写程序名称（选择 exe 后会自动填充）。";
            app = null!;
            return false;
        }
        if (string.IsNullOrWhiteSpace(path))
        {
            error = "请填写程序路径。";
            app = null!;
            return false;
        }
        app = new ApplicationConfig
        {
            // 编辑已有程序时保持 Id、启用状态与导入来源信息不变
            Id = _selectedApp?.Id ?? "app_" + Guid.NewGuid().ToString("N")[..8],
            Enabled = _selectedApp?.Enabled ?? true,
            Name = name,
            Path = path,
            WorkingDirectory = TxtAppWorkDir.Text.Trim(),
            Arguments = TxtAppArgs.Text.Trim(),
            InstancePolicy = EnumText.ParseInstance(CmbAppPolicy.SelectedItem?.ToString() ?? ""),
            StartupDelayMs = int.TryParse(TxtAppDelay.Text, out int ms) ? ms : 2000,
            Minimize = ChkAppMin.IsChecked == true,
            Hidden = ChkAppHidden.IsChecked == true,
            WaitForProcess = ChkAppWait.IsChecked == true,
            RunAsAdmin = ChkAppAdmin.IsChecked == true,
            AskUser = ChkAppAskUser.IsChecked == true,
            SourceStartupName = _selectedApp?.SourceStartupName ?? "",
            SourceStartupLocation = _selectedApp?.SourceStartupLocation ?? "",
            SourceStartupCategoryInt = _selectedApp?.SourceStartupCategoryInt ?? -1,
            SourceStartupIsHklm = _selectedApp?.SourceStartupIsHklm ?? false,
            Disconnect = CollectDiscForm(),
        };
        error = "";
        return true;
    }

    /// <summary>
    /// 把程序详情表单提交到草稿：编辑模式原位更新当前程序，新建模式追加一条。
    /// 这是写入程序列表的唯一入口；silent=true 用于切页/保存规则/试运行时的自动提交。
    /// </summary>
    private bool TryCommitAppForm(bool silent, out string error)
    {
        if (!_appFormDirty && _selectedApp is not null)
        {
            error = "";
            return true;
        }
        // 空表单说明当前没有待提交的程序编辑，直接放行。
        // 不能只凭 _appFormDirty 判定：删除列表行会重建表单与「拔出时启动的程序」下拉，
        // WinUI 的延迟 TextChanged/SelectionChanged 可能把已清空的空表单重新标脏，
        // 导致保存规则时误报「请填写程序名称（选择 exe 后会自动填充）」。
        if (_selectedApp is null && IsAppFormEmpty())
        {
            _appFormDirty = false;
            error = "";
            return true;
        }
        if (!TryCollectAppForm(out var app, out error))
            return false;

        bool creating = _selectedApp is null;
        int idx = creating || _selectedApp is null ? -1 : _draft.Applications.IndexOf(_selectedApp);
        RecordUndoPoint();
        if (idx >= 0)
        {
            _draft.Applications[idx] = app;
        }
        else if (_appFormChainItem is not null)
        {
            // v1.8.2.1：编辑停止链已有链项 → 原位更新该链项。Applications 只投影启动链，
            // IndexOf 必为 -1，走追加分支会把同一条目重复加进 StopChain。
            _appFormChainItem.App = app;
            _appFormChainItem.Enabled = app.Enabled;
            _appFormChainItem.AskUser = app.AskUser;
        }
        else if (_appFormToStopChain)
        {
            // v1.8.2：从停止链新建的程序项 → 写入 StopChain（不进 StartChain 投影）
            _draft.StopChain.Items.Add(new ChainItem
            {
                Kind = ChainItemKind.Application,
                Enabled = app.Enabled,
                AskUser = app.AskUser,
                App = app,
            });
        }
        else
        {
            _draft.Applications.Add(app);
        }
        // v1.8.2：写回链项操作（启动/终止）
        AppOperation op = CmbAppOp.SelectedIndex == 1 ? AppOperation.Terminate : AppOperation.Launch;
        var editedItem = _appFormChainItem
            ?? _draft.StartChain.Items.FirstOrDefault(i => i.Kind == ChainItemKind.Application && ReferenceEquals(i.App, app))
            ?? _draft.StopChain.Items.FirstOrDefault(i => i.Kind == ChainItemKind.Application && ReferenceEquals(i.App, app));
        if (editedItem is not null) editedItem.AppOp = op;
        _selectedApp = app;
        _appFormDirty = false;
        _appListIndex = idx >= 0 ? idx : _draft.Applications.Count - 1;
        LoadAppList(selectFirst: false);
        UpdateSelectionBars();
        UpdateAppFormHeader();
        RefreshDiscCustomApp();
        RefreshChainViews();
        if (!silent) ShowAppResult($"已{(creating ? "创建" : "保存更改")}：{app.Name}", isError: false);
        return true;
    }

    private void ShowAppResult(string msg, bool isError) =>
        ShowToast(msg, isError ? ToastKind.Error : ToastKind.Info);

    /// <summary>列表页「新建程序」：清空表单并转入程序编辑视图，绝不自动往列表添加空白行。</summary>
    private void BtnAppAdd_Click(object sender, RoutedEventArgs e) => EnterAppEditNew(stopChain: _currentTab == "stop");

    /// <summary>
    /// v1.8.2：进入「新建程序」编辑页。stopChain=true 时保存后写入 StopChain（从停止执行链新建）。
    /// 下拉菜单新建（启动链/停止链）与旧入口共用此路径。
    /// </summary>
    private void EnterAppEditNew(bool stopChain)
    {
        ClearRowSelection("app");
        UpdateSelectionBars();
        _appFormToStopChain = stopChain;
        ClearAppForm();
        EnterView(AppFormShell, AppFormShell, ViewMode.AppEdit);
        TxtAppName.Focus(FocusState.Programmatic);
    }

    /// <summary>列表页「编辑所选」：载入第一个选中程序并转入程序编辑视图。</summary>
    private void BtnAppEdit_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedRows("app").FirstOrDefault()?.Model is not ApplicationConfig app)
        {
            ShowAppResult("请先选中要编辑的程序。", isError: true);
            return;
        }
        int idx = _draft.Applications.IndexOf(app);
        if (idx < 0)
        {
            ShowAppResult("请先选中要编辑的程序。", isError: true);
            return;
        }
        _selectedApp = app;
        _appListIndex = idx;
        // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把停止策略整块错误隐藏）
        _appFormChainItem = null;
        _appFormToStopChain = false;
        FillAppForm(_selectedApp);
        EnterView(AppFormShell, AppFormShell, ViewMode.AppEdit);
        TxtAppName.Focus(FocusState.Programmatic);
    }

    /// <summary>编辑页右上角「保存」：校验通过后写入草稿并返回列表视图。</summary>
    private void BtnAppSave_Click(object sender, RoutedEventArgs e)
    {
        if (!TryCommitAppForm(silent: false, out var err))
        {
            ShowAppResult(err, isError: true);
            return;
        }
        ExitEditView();
    }

    /// <summary>编辑页右上角「取消编辑」：丢弃表单输入并返回列表视图。</summary>
    private void BtnAppCancel_Click(object sender, RoutedEventArgs e)
    {
        ClearAppForm();
        // v1.8.2.1：与服务表单同理，取消后丢弃链上下文（残留标记影响后续显隐/落链判断）
        _appFormToStopChain = false;
        ExitEditView();
        ShowAppResult("已取消编辑。", isError: false);
    }

    private async void BtnAppBrowse_Click(object sender, RoutedEventArgs e)
    {
        var picker = new FileOpenPicker();
        Initialize(picker);
        picker.FileTypeFilter.Add(".exe");
        picker.SuggestedStartLocation = PickerLocationId.ComputerFolder;
        var file = await picker.PickSingleFileAsync();
        if (file is not null)
        {
            TxtAppPath.Text = file.Path;
            // 选择 exe 即自动命名（名称为空时）；AppForm_Changed 亦会兜底，这里显式触发保证体验
            AutoNameFromPath();
        }
    }

    private async void BtnWdBrowse_Click(object sender, RoutedEventArgs e)
    {
        var picker = new FolderPicker();
        Initialize(picker);
        picker.FileTypeFilter.Add("*");
        var folder = await picker.PickSingleFolderAsync();
        if (folder is not null) TxtAppWorkDir.Text = folder.Path;
    }

    /// <summary>未打包应用使用文件选择器必须绑定窗口句柄（取主窗口的句柄）。</summary>
    private void Initialize(object picker)
    {
        if (MainWindow.Instance is not null)
        {
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance));
        }
    }

    // ---- 启动项导入 / 恢复

    private async void BtnAppImport_Click(object sender, RoutedEventArgs e)
    {
        if (_appFormDirty && !TryCommitAppForm(silent: true, out var formErr))
        {
            ShowAppResult("请先完善程序表单再导入：" + formErr, isError: true);
            return;
        }
        // 扫描启动项要读注册表与多个目录（.lnk 解析走 COM）：放后台线程避免卡住 UI。
        var items = await Task.Run(() => _service.ScanStartupItems());
        if (items.Count == 0)
        {
            ShowToast("未扫描到 Windows 启动项。");
            return;
        }

        // 行内真实 CheckBox（与主界面列表行样式一致：MinWidth/MinHeight/Padding 全 0），
        // 不用 ListView 自带的多选复选框，避免样式与选择状态不一致。
        // 默认一个都不选，由用户自行勾选。
        var list = new ListView { SelectionMode = ListViewSelectionMode.None, Height = 360 };
        list.ItemContainerStyle = new Style(typeof(ListViewItem))
        {
            Setters =
            {
                new Setter(ListViewItem.PaddingProperty, new Thickness(12, 4, 12, 4)),
                new Setter(ListViewItem.MinHeightProperty, 52.0),
            }
        };
        var rows = new List<(CheckBox Box, StartupItemInfo Item)>();
        var secondaryBrush = Helpers.HlBrush.Get("HlSecondaryTextBrush", this);
        foreach (var item in items)
        {
            var check = new CheckBox
            {
                MinWidth = 0, MinHeight = 0, Padding = new Thickness(0),
                VerticalAlignment = VerticalAlignment.Center,
            };
            var badge = new TextBlock
            {
                Text = L10n.Translate("已禁用"), FontSize = 11, VerticalAlignment = VerticalAlignment.Center,
                Foreground = secondaryBrush,
                Visibility = item.Enabled ? Visibility.Collapsed : Visibility.Visible,
            };
            var info = new StackPanel { Spacing = 2, VerticalAlignment = VerticalAlignment.Center };
            info.Children.Add(new TextBlock
            {
                Text = item.Name, Style = (Style)Application.Current.Resources["HlBody"], FontSize = 13,
            });
            info.Children.Add(new TextBlock
            {
                Text = item.Command, FontSize = 11, Foreground = secondaryBrush,
                TextWrapping = Microsoft.UI.Xaml.TextWrapping.Wrap,
            });
            info.Children.Add(new TextBlock
            {
                Text = item.Location, FontSize = 11, Foreground = secondaryBrush, Opacity = 0.75,
            });
            var row = new Grid { ColumnSpacing = 8 };
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
            row.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
            Grid.SetColumn(check, 0);
            Grid.SetColumn(badge, 1);
            Grid.SetColumn(info, 2);
            row.Children.Add(check);
            row.Children.Add(badge);
            row.Children.Add(info);
            list.Items.Add(row);
            rows.Add((check, item));
        }

        var disableCheck = new CheckBox
        {
            Content = L10n.Translate("同时禁用所选 Windows 启动项（保留原名称，之后可点「恢复自启动」还原）"),
            IsChecked = true,
            Margin = new Thickness(0, 12, 0, 0),
        };
        var dialog = new ContentDialog
        {
            Title = L10n.Translate("从 Windows 启动项导入"),
            Content = new StackPanel
            {
                Spacing = 4,
                Children = { new ScrollViewer { Content = list }, disableCheck },
            },
            PrimaryButtonText = L10n.Translate("导入所选"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Primary,
            XamlRoot = Content.XamlRoot,
        };
        var result = await dialog.ShowDialogAsync();
        if (result != ContentDialogResult.Primary) return;

        // 关键：WinUI 元素只能在 UI 线程访问。必须在 Task.Run 之前把纯数据对象提取出来，
        // 否则后台读 CheckBox/StackPanel 的 Tag 会抛 RPC_E_WRONG_THREAD (0x8001010E)，
        // 导致导入静默失败、程序列表为空。
        var selectedItems = rows.Where(r => r.Box.IsChecked == true).Select(r => r.Item).ToList();
        if (selectedItems.Count == 0)
        {
            ShowAppResult("未选择任何启动项。", isError: false);
            return;
        }

        bool disableOriginal = disableCheck.IsChecked == true;
        // 选中项解析（.lnk 走 COM）与禁用原启动项（写 StartupApproved 二进制标记）都放后台线程，
        // 全量结果算好再回 UI 应用，避免导入多个启动项时逐项卡住界面。
        var importResult = await Task.Run(() =>
        {
            int ok = 0, skipped = 0, manual = 0;
            var fails = new List<string>();
            var apps = new List<ApplicationConfig>();
            foreach (var item in selectedItems)
            {
                // 解析真实目标与参数：.lnk 走 COM 解析，注册表命令行做引号感知拆分（对齐老 UI）
                var (exe, args) = StartupItemResolver.Resolve(item);
                if (string.IsNullOrWhiteSpace(exe)) continue;
                apps.Add(new ApplicationConfig
                {
                    Id = "app_" + Guid.NewGuid().ToString("N")[..8],
                    Name = item.Name,
                    Path = exe,
                    Arguments = args,
                    InstancePolicy = InstancePolicy.Skip,
                    StartupDelayMs = 1500,
                    SourceStartupName = item.Name,
                    SourceStartupLocation = item.Location,
                    SourceStartupCategoryInt = item.Category,
                    SourceStartupIsHklm = item.IsHklm,
                });
                if (disableOriginal)
                {
                    if (!item.Enabled) { skipped++; continue; }
                    // MSIX StartupTask 由 Windows「设置 → 应用 → 启动」代管，
                    // Win32 程序不能写 StartupApproved，单独计数并给出明确指引，不伪装成禁用失败。
                    if (item.RequiresManualDisable) { manual++; continue; }
                    var err = _service.DisableStartupItem(item);
                    if (err == "") ok++;
                    else fails.Add($"{item.Name}：{err}");
                }
            }
            return (apps, ok, skipped, manual, fails);
        });
        int imported = importResult.apps.Count;
        // v1.8.3 修复：导入成功但未压撤销栈 → _undoStack 空 → SetDirty(false) →
        // 保存按钮禁用，必须再随便编辑一次才能保存。与「新建程序」等路径对齐：
        // 修改草稿前 RecordUndoPoint()（内部联动脏标记与撤销按钮）。
        if (imported > 0) RecordUndoPoint();
        foreach (var app in importResult.apps) _draft.Applications.Add(app);
        int disabled = importResult.ok;
        var disableErrors = importResult.fails;
        LoadAppList(selectFirst: false);
        RefreshDiscCustomApp();
        if (imported == 0)
        {
            ShowAppResult("导入失败：所选启动项均无法解析出目标程序。", isError: true);
            return;
        }
        var summary = disableOriginal
            ? $"已导入 {imported} 个启动项，并禁用 {disabled} 个原 Windows 启动项（原名称不变，可由「恢复自启动」还原）。"
            : $"已导入 {imported} 个启动项，原 Windows 启动项保持不变。";
        if (importResult.skipped > 0) summary += $" 另有 {importResult.skipped} 个原本已禁用。";
        if (importResult.manual > 0)
            summary += $" 其中 {importResult.manual} 项 MSIX 应用自启动需在「设置 → 应用 → 启动」中手动关闭。";
        if (disableErrors.Count > 0) summary += " 禁用失败：" + string.Join("；", disableErrors);
        ShowAppResult(summary, isError: disableErrors.Count > 0);
    }

    private async void RowMenu_RestoreStartup_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender)?.Model is not ChainItem ci || ci.Kind != ChainItemKind.Application)
            return;
        await RestoreStartupItemAsync(ci.App);
    }

    private async void BtnAppRestore_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedRows("app").FirstOrDefault()?.Model is not ApplicationConfig app)
        {
            ShowAppResult("请先在列表选中一个程序。", isError: true);
            return;
        }
        await RestoreStartupItemAsync(app);
    }

    /// <summary>v1.8.2：恢复自启动的共用工（行「更多」菜单与旧按钮入口共用）。</summary>
    private async Task RestoreStartupItemAsync(ApplicationConfig app)
    {
        // 恢复启动项要重命名/写回注册表：放后台线程避免卡住 UI。
        var err = await Task.Run(() => _service.RestoreStartupItem(app));
        ShowAppResult(err == ""
            ? $"已恢复 Windows 启动项：{app.SourceStartupName}"
            : "恢复失败：" + err, isError: err != "");
    }

    // ================================================================ 服务控制（Windows 服务动作）

    /// <summary>系统服务目录（AutoSuggestBox 数据源）；进入服务分页时后台加载，避免阻塞 UI 线程。</summary>
    private List<WinServiceInfo>? _winServices;
    private bool _svcCatalogLoading;

    /// <summary>服务动作在列表中的显示文本（显示名 (服务名) · 插入动作 · 拔出动作）。</summary>
    private static string SvcLabel(ServiceActionConfig s) =>
        (string.IsNullOrWhiteSpace(s.DisplayName) ? s.Name : $"{s.DisplayName} ({s.Name})")
        + $" · 插入:{SvcActionText(s.ConnectAction)} · 拔出:{SvcActionText(s.DisconnectAction)}";

    private static string SvcActionText(ServiceActionKind k) => k switch
    {
        ServiceActionKind.Start => "启动",
        ServiceActionKind.Stop => "停止",
        _ => "保持",
    };

    /// <summary>服务列表加载：统一链后服务与程序/动作同列，仅刷新 StartChainList。</summary>
    private void LoadSvcList(bool selectFirst)
    {
        LoadAppList(selectFirst: false);
    }

    /// <summary>首次进入服务分页时在后台线程拉取系统服务目录（IPC 枚举 + 每服务 QueryConfig）。</summary>
    private async void EnsureServiceCatalogAsync()
    {
        if (_winServices is not null || _svcCatalogLoading) return;
        _svcCatalogLoading = true;
        TxtSvcState.Text = L10n.Translate("正在加载系统服务列表…");
        try
        {
            var svc = _service;
            var list = await Task.Run(() => svc.GetServices());
            _winServices = list.ToList();
            TxtSvcState.Text = L10n.Translate($"系统内共有 {_winServices.Count} 个 Win32 服务，输入即可按包含过滤。");
        }
        catch (Exception ex)
        {
            _winServices = new List<WinServiceInfo>();
            TxtSvcState.Text = L10n.Translate("服务列表加载失败：" + ex.Message + "（仍可手输服务名）");
        }
        finally
        {
            _svcCatalogLoading = false;
        }
    }

    private void TxtSvcName_TextChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args)
    {
        // 输入即按包含过滤服务键名与显示名（大小写不敏感）；目录未就绪时先触发加载
        if (args.Reason == AutoSuggestionBoxTextChangeReason.UserInput) EnsureServiceCatalogAsync();
        MarkSvcDirty();
        if (sender == TxtSvcName)
        {
            var keyword = sender.Text.Trim();
            sender.ItemsSource = string.IsNullOrEmpty(keyword) || _winServices is null
                ? null
                : _winServices
                    .Where(s => s.Name.Contains(keyword, StringComparison.OrdinalIgnoreCase)
                             || s.DisplayName.Contains(keyword, StringComparison.OrdinalIgnoreCase))
                    .Take(12).ToList();
        }
    }

    private void TxtSvcName_SuggestionChosen(AutoSuggestBox sender, AutoSuggestBoxSuggestionChosenEventArgs args)
    {
        if (args.SelectedItem is WinServiceInfo s) sender.Text = s.Name;
    }

    private void TxtSvcName_QuerySubmitted(AutoSuggestBox sender, AutoSuggestBoxQuerySubmittedEventArgs args)
    {
        // 选中建议项或手输服务名均生效（未列举到的服务仍允许，触发时按名称尝试）
        var match = args.ChosenSuggestion as WinServiceInfo ?? FindService(sender.Text.Trim());
        if (match is not null && args.ChosenSuggestion is null) sender.Text = match.Name;
        UpdateSvcState(match);
        MarkSvcDirty();
    }

    private WinServiceInfo? FindService(string name) =>
        string.IsNullOrWhiteSpace(name) ? null : (_winServices ?? new List<WinServiceInfo>())
            .FirstOrDefault(x => x.Name.Equals(name.Trim(), StringComparison.OrdinalIgnoreCase));

    private void UpdateSvcState(WinServiceInfo? s)
    {
        if (s is null)
        {
            TxtSvcState.Text = L10n.Translate(
                TxtSvcName.Text.Trim().Length == 0
                ? "" : "服务目录中未找到该服务（可仍保存，规则触发时按名称尝试控制）。")
;
            return;
        }
        string state = s.State switch
        {
            1 => "已停止", 2 => "启动中", 3 => "停止中", 4 => "运行中",
            5 => "恢复中", 6 => "暂停中", 7 => "已暂停", _ => "状态未知",
        };
        string startType = s.StartType switch { 2 => "自动", 3 => "手动", 4 => "已禁用", _ => "未知" };
        TxtSvcState.Text = L10n.Translate(
            $"{s.DisplayName} · {state} · 启动类型：{startType}"
            + (s.StartType == 4 ? "（已禁用的服务无法启动）" : ""))
;
    }

    /// <summary>
    /// 列表页选中服务只定位「编辑所选 / 删除 / 上移 / 下移」的目标行，
    /// 不内联载入表单；表单载入发生在点「编辑所选」进入编辑视图时。
    /// </summary>
    private void SvcList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // 统一链后服务不再有独立列表；选择由 StartChainList 承载，此处理器保留兼容旧 XAML 引用
        if (!_syncing) UpdateSelectionBars();
    }

    /// <summary>按「新建 / 编辑」与「有无未保存更改」刷新编辑页标题与提示。</summary>
    private void UpdateSvcFormHeader()
    {
        bool creating = _selectedSvc is null;
        SvcFormShell.FormTitle = L10n.Translate(creating ? "新建服务动作" : "编辑服务动作");
        // P0-3：提示文案与警示色统一走 Shell（FormHint 仍走 L10n.Translate，脏标记变色由
        // FormHintColor 承担——Shell 内部按钮/文字不再被页面代码直接触碰）。
        SvcFormShell.FormHint = L10n.Translate(
            _svcFormDirty
            ? "有未保存的更改，点右上角保存"
            : creating ? "选择服务与动作后点右上角保存"
            : "修改后点右上角保存，或点「取消编辑」放弃本次改动")
;
        SvcFormShell.FormDirty = _svcFormDirty;
    }

    private void FillSvcForm(ServiceActionConfig s)
    {
        _syncing = true;
        TxtSvcName.Text = s.Name;
        CmbSvcConnect.SelectedIndex = (int)s.ConnectAction;
        CmbSvcDisconnect.SelectedIndex = (int)s.DisconnectAction;
        UpdateSvcActionVisibility();
        ChkSvcAskUser.IsChecked = s.AskUser;
        _svcFormDirty = false;
        _syncing = false;
        UpdateSvcState(FindService(s.Name));
        UpdateSvcFormHeader();
    }

    private void ClearSvcForm()
    {
        _selectedSvc = null;
        _svcFormChainItem = null;
        _syncing = true;
        TxtSvcName.Text = "";
        CmbSvcConnect.SelectedIndex = 0;
        // v1.8.2：从停止链新建服务时默认「设备拔出时: 停止服务」（停止服务是停止链的默认语义）
        CmbSvcDisconnect.SelectedIndex = _svcFormToStopChain ? 1 : 0;
        UpdateSvcActionVisibility();
        ChkSvcAskUser.IsChecked = false;
        _svcFormDirty = false;
        _svcListIndex = -1;
        _syncing = false;
        TxtSvcState.Text = "";
        UpdateSvcFormHeader();
    }

    private void MarkSvcDirty()
    {
        if (_syncing) return;
        _svcFormDirty = true;
        UpdateSvcFormHeader();
    }

    /// <summary>下拉动作变化（XAML 绑定 SelectionChanged）。</summary>
    private void SvcForm_Changed(object sender, SelectionChangedEventArgs e)
    {
        // 插入时动作决定「设备拔出时」整列的显隐（拔出链 / 插入时=停止服务 → 整列隐藏）
        if (ReferenceEquals(sender, CmbSvcConnect)) UpdateSvcActionVisibility();
        MarkSvcDirty();
    }

    /// <summary>「执行前向用户询问」复选框：与 ComboBox 的 SelectionChanged 委托签名不同，走此转发。</summary>
    private void SvcForm_ChangedRouted(object sender, RoutedEventArgs e) => MarkSvcDirty();

    /// <summary>从表单收集服务动作；服务名必填、同一服务不得重复、两个时机不得均为不动作。</summary>
    private bool TryCollectSvcForm(out ServiceActionConfig svc, out string error)
    {
        var name = TxtSvcName.Text.Trim();
        if (name.Length == 0)
        {
            error = "请选择或输入服务名。";
            svc = null!;
            return false;
        }
        if (_draft.Services.Any(x => !ReferenceEquals(x, _selectedSvc) &&
            x.Name.Equals(name, StringComparison.OrdinalIgnoreCase)))
        {
            error = $"服务 {name} 已在列表中，请选中它编辑已有条目。";
            svc = null!;
            return false;
        }
        var connect = (ServiceActionKind)Math.Max(0, CmbSvcConnect.SelectedIndex);
        var disconnect = (ServiceActionKind)Math.Max(0, CmbSvcDisconnect.SelectedIndex);
        if (connect == ServiceActionKind.None && disconnect == ServiceActionKind.None)
        {
            error = "插入与拔出动作均为「不动作」，该条目没有意义；请至少设置一个时机。";
            svc = null!;
            return false;
        }
        var match = FindService(name);
        svc = new ServiceActionConfig
        {
            Name = match?.Name ?? name,
            Enabled = _selectedSvc?.Enabled ?? true,   // 编辑已有服务时保留条目级启用状态
            AskUser = ChkSvcAskUser.IsChecked == true,
            DisplayName = match?.DisplayName ?? _selectedSvc?.DisplayName ?? "",
            ConnectAction = connect,
            DisconnectAction = disconnect,
        };
        error = "";
        return true;
    }

    /// <summary>
    /// 把服务表单提交到草稿：编辑模式原位更新，新建模式追加一条。
    /// 这是写入服务列表的唯一入口；silent=true 用于切页/保存规则/试运行时的自动提交。
    /// </summary>
    private bool TryCommitSvcForm(bool silent, out string error)
    {
        if (!_svcFormDirty && _selectedSvc is not null)
        {
            error = "";
            return true;
        }
        // 与程序表单同理：空表单不参与必填校验，避免删除行后延迟事件误报「请选择或输入服务名」。
        if (_selectedSvc is null && IsSvcFormEmpty())
        {
            _svcFormDirty = false;
            error = "";
            return true;
        }
        if (!TryCollectSvcForm(out var svc, out error))
            return false;

        bool creating = _selectedSvc is null;
        int idx = creating || _selectedSvc is null ? -1 : _draft.Services.IndexOf(_selectedSvc);
        RecordUndoPoint();
        if (idx >= 0)
        {
            _draft.Services[idx] = svc;
        }
        else if (_svcFormChainItem is not null)
        {
            // v1.8.2.1：编辑停止链已有链项 → 原位更新该链项（Services 只投影启动链，
            // IndexOf 必为 -1，走追加分支会把同一条目重复加进 StopChain）。
            _svcFormChainItem.Service = svc;
            _svcFormChainItem.Enabled = svc.Enabled;
            _svcFormChainItem.AskUser = svc.AskUser;
        }
        else if (_svcFormToStopChain)
        {
            // v1.8.2：从停止链新建的服务项 → 写入 StopChain
            _draft.StopChain.Items.Add(new ChainItem
            {
                Kind = ChainItemKind.Service,
                Enabled = svc.Enabled,
                AskUser = svc.AskUser,
                Service = svc,
            });
        }
        else
        {
            _draft.Services.Add(svc);
        }
        _selectedSvc = svc;
        _svcFormDirty = false;
        _svcListIndex = idx >= 0 ? idx : _draft.Services.Count - 1;
        LoadSvcList(selectFirst: false);
        UpdateSelectionBars();
        UpdateSvcFormHeader();
        RefreshChainViews();
        if (!silent) ShowToast($"已{(creating ? "创建" : "保存更改")}服务动作：{svc.Name}", ToastKind.Success);
        return true;
    }

    /// <summary>列表页「新建服务」：清空表单并转入服务编辑视图，绝不自动添加空白条目。</summary>
    private void BtnSvcAdd_Click(object sender, RoutedEventArgs e) => EnterSvcEditNew(stopChain: _currentTab == "stop");

    /// <summary>v1.8.2：进入「新建服务」编辑页。stopChain=true 时保存后写入 StopChain。</summary>
    private void EnterSvcEditNew(bool stopChain)
    {
        ClearRowSelection("svc");
        UpdateSelectionBars();
        _svcFormToStopChain = stopChain;
        ClearSvcForm();
        EnterView(SvcFormShell, SvcFormShell, ViewMode.SvcEdit);
        EnsureServiceCatalogAsync();
        TxtSvcName.Focus(FocusState.Programmatic);
    }

    /// <summary>列表页「编辑所选」：载入第一个选中服务动作并转入服务编辑视图。</summary>
    private void BtnSvcEdit_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedRows("svc").FirstOrDefault()?.Model is not ServiceActionConfig svc)
        {
            ShowToast("请先选中要编辑的服务动作。", ToastKind.Error);
            return;
        }
        int idx = _draft.Services.IndexOf(svc);
        if (idx < 0)
        {
            ShowToast("请先选中要编辑的服务动作。", ToastKind.Error);
            return;
        }
        _selectedSvc = svc;
        _svcListIndex = idx;
        // 普通列表条目不属于任何链项：清掉链上下文（残留的停止链标记会把「设备拔出时」整列错误隐藏）
        _svcFormChainItem = null;
        _svcFormToStopChain = false;
        FillSvcForm(_selectedSvc);
        EnterView(SvcFormShell, SvcFormShell, ViewMode.SvcEdit);
        EnsureServiceCatalogAsync();
        TxtSvcName.Focus(FocusState.Programmatic);
    }

    /// <summary>编辑页右上角「保存」：校验通过后写入草稿并返回列表视图。</summary>
    private void BtnSvcSave_Click(object sender, RoutedEventArgs e)
    {
        if (!TryCommitSvcForm(silent: false, out var err))
        {
            ShowToast(err, ToastKind.Error);
            return;
        }
        ExitEditView();
    }

    /// <summary>编辑页右上角「取消编辑」：丢弃表单输入并返回列表视图。</summary>
    private void BtnSvcCancel_Click(object sender, RoutedEventArgs e)
    {
        ClearSvcForm();
        // v1.8.2.1：取消新建后同时丢弃链上下文与停止链默认动作——否则 CmbSvcDisconnect
        // 残留「停止服务」会让 IsSvcFormEmpty 判非空，之后点「保存规则」被
        // 「请选择或输入服务名」误拦（整条规则保存失败）。
        _svcFormToStopChain = false;
        _syncing = true;
        CmbSvcDisconnect.SelectedIndex = 0;
        _syncing = false;
        ExitEditView();
        ShowToast("已取消编辑。", ToastKind.Info);
    }

    private void BtnSvcRefresh_Click(object sender, RoutedEventArgs e)
    {
        _winServices = null;
        _service.InvalidateServiceList();
        EnsureServiceCatalogAsync();
    }

    // ================================================================ 停止策略（程序级，v4 起归属到每个程序）

    /// <summary>程序表单内的停止策略变化：只标脏，随表单一起由右上角按钮落库。</summary>
    private void AppDisc_Changed(object sender, object e)
    {
        if (_syncing) return;
        UpdateAppDiscEnabled();
        AppForm_Changed(sender, e);
    }

    /// <summary>停止策略字段随当前选中的断开动作启用/禁用（表单即时反馈）。</summary>
    private void UpdateAppDiscEnabled()
    {
        // v1.8.2 UI 逻辑：停止策略整块仅「插入执行链 + 执行动作=启动程序」时显示。
        // 拔出执行链（链项本身就是拔出动作）或执行动作=终止程序时整块隐藏——
        // 终止项断开时本来就会结束进程，拔出链的启动项引擎直接忽略，再配「断开时怎么处理」没有意义。
        bool showPolicy = !_appFormToStopChain && CmbAppOp.SelectedIndex == 0;
        PanelAppDiscPolicy.Visibility = showPolicy ? Visibility.Visible : Visibility.Collapsed;
        if (!showPolicy) return;   // 整块隐藏时内部字段不再参与启停状态（重新显示时下一次调用会刷新）

        var action = EnumText.ParseDisconnect(CmbDiscAction.SelectedItem?.ToString() ?? "");
        bool isClose = action == DisconnectAction.CloseApplication;
        TxtDiscGrace.IsEnabled = isClose;
        ChkDiscForce.IsEnabled = isClose;
        bool isCustom = action == DisconnectAction.CustomAction;
        CmbDiscCustomApp.IsEnabled = isCustom;
        TxtDiscCustomDelay.IsEnabled = isCustom;
    }

    /// <summary>
    /// v1.8.2 UI 逻辑：服务两个时机列的显隐。引擎按所在链取动作——启动链项取 connectAction、
    /// 停止链项取 disconnectAction，因此：
    /// · 拔出执行链（新建/编辑停止链服务项）：只显示「设备拔出时」（被引擎执行的那个），隐藏「设备插入时」；
    /// · 插入链：显示「设备插入时」；「设备拔出时」（拔出时处理，即停止策略的类比）仅当插入时动作
    ///   不是「停止服务」时显示——服务已停止则拔出无需再配；「不动作」仍显示（拔出时专用动作的合法组合）。
    /// </summary>
    private void UpdateSvcActionVisibility()
    {
        if (_svcFormToStopChain)
        {
            ColSvcConnect.Visibility = Visibility.Collapsed;
            ColSvcDisconnect.Visibility = Visibility.Visible;
            return;
        }
        ColSvcConnect.Visibility = Visibility.Visible;
        bool showDisc = CmbSvcConnect.SelectedIndex != 2;   // 2 = 停止服务
        ColSvcDisconnect.Visibility = showDisc ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>程序列表变化后同步「拔出时启动的程序」下拉的数据源，并尽量保持当前选中。</summary>
    private void RefreshDiscCustomApp()
    {
        // 重建 ItemsSource 可能触发 SelectionChanged，屏蔽期间的事件以免把空表单标脏
        _syncing = true;
        CmbDiscCustomApp.ItemsSource = _draft.Applications.ToList();
        _syncing = false;
    }

    /// <summary>从表单收集当前程序的停止策略。</summary>
    private DisconnectPolicy CollectDiscForm() => new()
    {
        Action = EnumText.ParseDisconnect(CmbDiscAction.SelectedItem?.ToString() ?? ""),
        GracePeriodMs = int.TryParse(TxtDiscGrace.Text, out int g) ? g : 5000,
        ForceTerminate = ChkDiscForce.IsChecked == true,
        CustomApplicationId = CmbDiscCustomApp.SelectedValue as string ?? "",
        CustomDelayMs = int.TryParse(TxtDiscCustomDelay.Text, out int d) ? d : 0,
    };

    // ================================================================ 保存 / 取消

    /// <summary>把头部表单写回草稿；保存与试运行共用，避免两处口径漂移。</summary>
    private void SyncHeader()
    {
        _draft.Name = TxtName.Text.Trim();
        _draft.Description = TxtDescription.Text.Trim();
        _draft.Enabled = ChkEnabled.IsChecked == true;
        _draft.NotifyOnExecution = ChkNotify.IsChecked == true;
        _draft.Priority = int.TryParse(TxtPriority.Text, out int p) ? p : 0;

        static int Nonneg(string? s, int def) =>
            int.TryParse(s?.Trim(), out int n) && n >= 0 ? n : def;
        static string HHMM(string? s, string def)
        {
            var t = s?.Trim() ?? "";
            if (t.Length != 5 || t[2] != ':' ||
                !int.TryParse(t[..2], out int h) || !int.TryParse(t[3..], out int m) ||
                h < 0 || h > 23 || m < 0 || m > 59) return def;
            return t;
        }

        var ex = _draft.Execution ??= new ExecutionPolicy();
        ex.TriggerDelayMs = Nonneg(TxtExecTriggerDelay.Text, 0);
        ex.CooldownMs = Nonneg(TxtExecCooldown.Text, 0);
        ex.ReconnectGraceMs = Nonneg(TxtExecReconnectGrace.Text, 0);
        ex.MaxTriggers = Nonneg(TxtExecMaxTriggers.Text, 0);
        ex.RearmIntervalMs = Nonneg(TxtExecRearm.Text, 0);
        ex.TimeWindowEnabled = ChkExecTimeWindow.IsChecked == true;
        ex.TimeWindowStart = HHMM(TxtExecTimeStart.Text, "09:00");
        ex.TimeWindowEnd = HHMM(TxtExecTimeEnd.Text, "18:00");
        // 统一星期选择控件（任务书 Phase 5）：按复选框组收集 DaysMask
        var execDays = new[] { ChkExecDayMon, ChkExecDayTue, ChkExecDayWed, ChkExecDayThu, ChkExecDayFri, ChkExecDaySat, ChkExecDaySun };
        int mask = 0;
        for (int i = 0; i < 7; i++) if (execDays[i].IsChecked == true) mask |= 1 << i;
        ex.DaysMask = mask != 0 ? mask : 0x7F;   // 无勾选时回退「每天」
    }

    /// <summary>试运行未保存的草稿：条件与程序/服务表单已是实时写回，这里只补头部字段。</summary>
    private async void BtnDryRunDraft_Click(object sender, RoutedEventArgs e)
    {
        if (!CommitActiveEdit(out var editErr))
        {
            ShowToast(editErr, ToastKind.Error);
            return;
        }
        if (!TryCommitAppForm(silent: true, out var appErr))
        {
            ShowToast(appErr, ToastKind.Error);
            return;
        }
        if (!TryCommitSvcForm(silent: true, out var svcErr))
        {
            ShowToast(svcErr, ToastKind.Error);
            return;
        }
        SyncHeader();
        EditorToolbar.DryRunButton.IsEnabled = false;
        try
        {
            // rule.dry_run 是同步 IPC：放后台线程，避免 daemon 忙时卡住 UI。
            var plans = await Task.Run(() => _service.GetDryRun(_draft));
            await DryRunView.ShowAsync(XamlRoot, plans, $"试运行草稿：{_draft.Name}");
        }
        catch (Exception ex)
        {
            var dialog = new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("试运行失败"),
                Content = ex.Message,
                CloseButtonText = L10n.Translate("关闭"),
            };
            await dialog.ShowDialogAsync();
        }
        finally
        {
            EditorToolbar.DryRunButton.IsEnabled = true;
        }
    }

    private async void BtnSave_Click(object sender, RoutedEventArgs e)
    {
        if (!CommitActiveEdit(out var editErr))
        {
            ShowToast(editErr, ToastKind.Error);
            return;
        }
        string msg = "";
        string appErr = "", svcErr = "";
        bool appOk = TryCommitAppForm(silent: true, out appErr);
        bool svcOk = appOk && TryCommitSvcForm(silent: true, out svcErr);
        bool valid = appOk && svcOk && Validate(out msg);
        if (!valid)
        {
            ShowToast(appErr.Length > 0 ? appErr : svcErr.Length > 0 ? svcErr : msg, ToastKind.Error);
            return;
        }
        SyncHeader();
        // rule.create/update 是同步 IPC：放后台线程执行，成功后才返回上一页；
        // 失败时留在编辑页并提示，避免用户以为已保存而丢失草稿。
        EditorToolbar?.SetSaving(true);
        try
        {
            await Task.Run(() => _service.SaveRule(_draft));
            Frame.GoBack();
        }
        catch (Exception ex)
        {
            ShowToast("保存规则失败：" + ex.Message, ToastKind.Error);
        }
        finally
        {
            EditorToolbar?.SetSaving(false);
        }
    }

    /// <summary>保存前校验（对齐老 UI validate()：名称 / 条件叶子设备 / 至少一程序 / EXE 路径）。</summary>
    private bool Validate(out string msg)
    {
        if (string.IsNullOrWhiteSpace(TxtName.Text)) { msg = "请输入规则名称。"; return false; }
        // 排除条件只能否决，不能单独构成触发条件：后端对空主条件组恒判 false，
        // 若允许只保存排除条件，用户会以为规则生效而它永远不触发。
        if (!WalkNodes(_draft.Conditions).Any())
        {
            msg = "请至少添加一个触发条件；仅有排除条件不会触发规则。";
            return false;
        }
        if (HasEmptyDeviceLeaf(_draft.Conditions))
        {
            msg = "存在未指定设备的条件，请补全或删除。";
            return false;
        }
        // 空条件组在求值时永不成立（ConditionEval 直接判 false），保存前明确拦截，
        // 避免用户建了组却忘了往里放设备而规则莫名不触发。
        if (FindEmptyConditionGroup(_draft.Conditions, out var emptyGroup) && emptyGroup is not null)
        {
            msg = $"条件组「{RuleDisplay.ConditionText(emptyGroup)}」内还没有条件，请往组内添加设备条件或删除该组。";
            return false;
        }
        // 正则合法性总校验（主条件 + 排除条件；含事件源的进程/窗口匹配；daemon 端加载时还有一道兜底迁移）
        foreach (var n in WalkNodes(_draft.Conditions).Concat(WalkNodes(_draft.Exclusions)))
        {
            var patterns = new List<(string label, MatchPattern p)>
            {
                ("名称", n.Name), ("属性", n.Property), ("SSID", n.Ssid),
            };
            if (n.IsSource && n.Source is not null)
            {
                patterns.Add(("进程", n.Source.Process));
                patterns.Add(("窗口标题", n.Source.WindowTitle));
                patterns.Add(("窗口类名", n.Source.WindowClass));
            }
            foreach (var (label, p) in patterns)
            {
                if (p is { Mode: MatchMode.Regex, IsEmpty: false } && !RegexValid(p.Pattern))
                {
                    msg = $"条件「{RuleDisplay.ConditionText(n)}」的{label}正则表达式无效：{p.Pattern}";
                    return false;
                }
            }
        }
        // 动作链步骤校验：启用步骤必须是完整可执行的（避免保存后 daemon 记错误而无从修改）
        foreach (var step in _draft.ActionSteps)
        {
            if (!step.Enabled) continue;
            switch (step.Kind)
            {
                case ActionStepKind.Wait:
                    if (step.DelayMs < 0 || step.DelayMs > 600000)
                    {
                        msg = $"动作链：等待步骤的延迟必须在 0~600000 毫秒之间（当前 {step.DelayMs}）。";
                        return false;
                    }
                    break;
                case ActionStepKind.RunApplication:
                    if (string.IsNullOrEmpty(step.TargetApplicationId) ||
                        _draft.Applications.All(a => a.Id != step.TargetApplicationId))
                    {
                        msg = "动作链：存在未选择程序的「启动程序」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.RunService:
                    if (string.IsNullOrWhiteSpace(step.TargetServiceName))
                    {
                        msg = "动作链：存在未选择服务的「服务控制」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.TriggerRule:
                    if (string.IsNullOrWhiteSpace(step.TargetRuleId))
                    {
                        msg = "动作链：存在未选择目标规则的「触发规则」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.RunCommand:
                    if (string.IsNullOrWhiteSpace(step.CommandLine))
                    {
                        msg = "动作链：存在命令为空的「执行命令」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.SetServiceStartType:
                    if (string.IsNullOrWhiteSpace(step.TargetServiceName))
                    {
                        msg = "动作链：存在未选择服务的「修改服务启动类型」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.FileOperation:
                    if (step.FileOp != 3 &&
                        (string.IsNullOrWhiteSpace(step.FileSource) || string.IsNullOrWhiteSpace(step.FileDestination)))
                    {
                        msg = "动作链：存在源或目标为空的「文件操作」步骤，请补全或删除。";
                        return false;
                    }
                    if (step.FileOp == 3 && string.IsNullOrWhiteSpace(step.FileDestination))
                    {
                        msg = "动作链：存在目标为空的「创建目录」步骤，请补全或删除。";
                        return false;
                    }
                    break;
                case ActionStepKind.KillApplication:
                    // 终止程序（v1.8.1）：目标必须是本规则已绑定的程序（引擎按 Id 反查路径）
                    if (string.IsNullOrEmpty(step.TargetApplicationId) ||
                        _draft.Applications.All(a => a.Id != step.TargetApplicationId))
                    {
                        msg = "动作链：存在未选择程序的「终止程序」步骤，请补全或删除。";
                        return false;
                    }
                    if (step.KillGraceMs < 0 || step.KillGraceMs > 600000)
                    {
                        msg = $"动作链：终止程序步骤的宽限期必须在 0~600000 毫秒之间（当前 {step.KillGraceMs}）。";
                        return false;
                    }
                    break;
            }
        }
        // 规则可以只控制服务/动作链而不启动程序：程序、服务动作、启用动作步骤至少有一个有效条目即可。
        // v1.8.2：停止执行链的独立项（程序/服务/动作/流程）也算有效内容——只配置「条件失效时终止程序」也是合法规则。
        var activeApps = _draft.Applications.Where(a => a.Enabled).ToList();
        var activeSvcs = _draft.Services.Where(s => s.Enabled &&
            (s.ConnectAction != ServiceActionKind.None || s.DisconnectAction != ServiceActionKind.None)).ToList();
        var activeSteps = _draft.ActionSteps.Where(s => s.Enabled).ToList();
        var activeStopItems = _draft.StopChain.Items.Where(i => i.Enabled).ToList();
        if (activeApps.Count == 0 && activeSvcs.Count == 0 && activeSteps.Count == 0 && activeStopItems.Count == 0)
        {
            msg = "请至少关联一个启用的程序、有效的服务动作或动作链步骤。";
            return false;
        }
        // 停止链里的程序项同样要求路径/名称完整
        var stopAppNoPath = activeStopItems.Where(i => i.Kind == ChainItemKind.Application)
            .Select(i => i.App).FirstOrDefault(a => string.IsNullOrWhiteSpace(a.Path));
        if (stopAppNoPath is not null)
        {
            msg = $"停止链程序「{(string.IsNullOrWhiteSpace(stopAppNoPath.Name) ? "未命名" : stopAppNoPath.Name)}」未设置程序路径。";
            return false;
        }
        var stopAppNoName = activeStopItems.Where(i => i.Kind == ChainItemKind.Application)
            .Select(i => i.App).FirstOrDefault(a => string.IsNullOrWhiteSpace(a.Name));
        if (stopAppNoName is not null)
        {
            msg = "停止链程序未填写名称。";
            return false;
        }
        var noPath = activeApps.FirstOrDefault(a => string.IsNullOrWhiteSpace(a.Path));
        if (noPath is not null)
        {
            msg = $"程序「{(string.IsNullOrWhiteSpace(noPath.Name) ? "未命名" : noPath.Name)}」未设置程序路径。";
            return false;
        }
        var noName = activeApps.FirstOrDefault(a => string.IsNullOrWhiteSpace(a.Name));
        if (noName is not null)
        {
            msg = $"程序「{noName.Path}」未设置名称。";
            return false;
        }
        var noSvcName = activeSvcs.FirstOrDefault(s => string.IsNullOrWhiteSpace(s.Name));
        if (noSvcName is not null)
        {
            msg = "存在未选择服务名的服务动作，请补全或删除。";
            return false;
        }
        msg = "";
        return true;
    }

    /// <summary>设备 Id 形态的叶子必须有设备；属性匹配叶（IsAttribute）与事件源叶（IsSource）
    /// 天然没有 DeviceId，豁免。条目级禁用的条件不参与校验，避免禁用项阻塞保存。</summary>
    private static bool HasEmptyDeviceLeaf(ConditionGroup g) => g.Children.Any(n =>
        !n.Enabled ? false :
        !n.IsGroup && !n.IsAttribute && !n.IsSource && string.IsNullOrWhiteSpace(n.DeviceId) ||
        n.IsGroup && HasEmptyDeviceLeaf(n.Group));

    /// <summary>查找启用的空条件组（组内没有任何启用的子条件；禁用的组不参与求值，豁免）。</summary>
    private static bool FindEmptyConditionGroup(ConditionGroup g, out ConditionNode? empty)
    {
        foreach (var n in g.Children)
        {
            if (!n.Enabled) continue;
            if (!n.IsGroup) continue;
            if (!n.Group.Children.Any(c => c.Enabled)) { empty = n; return true; }
            if (FindEmptyConditionGroup(n.Group, out empty)) return true;
        }
        empty = null;
        return false;
    }

    /// <summary>深度遍历条件组内全部启用节点（含嵌套组；禁用组整体跳过）。</summary>
    private static IEnumerable<ConditionNode> WalkNodes(ConditionGroup g)
    {
        foreach (var n in g.Children)
        {
            if (!n.Enabled) continue;
            yield return n;
            if (n.IsGroup)
            {
                foreach (var c in WalkNodes(n.Group)) yield return c;
            }
        }
    }

    /// <summary>正则合法性预检（ECMAScript + 忽略大小写，与 C++ 端 std::wregex 口径一致）。</summary>
    private static bool RegexValid(string pattern)
    {
        try
        {
            _ = new System.Text.RegularExpressions.Regex(
                pattern, System.Text.RegularExpressions.RegexOptions.IgnoreCase);
            return true;
        }
        catch (ArgumentException)
        {
            return false;
        }
    }

    private void BtnCancel_Click(object sender, RoutedEventArgs e) => Frame.GoBack();

    // ================================================================ 动作链（v3）

    /// <summary>动作链步骤在列表中的显示文本。</summary>
    private string ActionLabel(ActionStep s) => L10n.Translate(RuleDisplay.ActionStepText(s, _draft));

    private void FillActionPanel()
    {
        _syncing = true;
        CmbActionKind.SelectedIndex = 0;
        ChkActionEnabled.IsChecked = true;
        CmbActionSvcOp.SelectedIndex = 0;
        CmbActionSvc.ItemsSource = null;
        CmbActionRule.ItemsSource = _allRulesForChain;
        RefreshActionPanels();
        _syncing = false;
    }

    /// <summary>动作链列表加载（列表页/刷新）。</summary>
    /// <summary>动作链列表加载：统一链后动作与程序/服务同列，仅刷新 StartChainList（保留 stop 相位时的停止链刷新）。</summary>
    private void LoadActionList()
    {
        LoadAppList(selectFirst: false);
        if (_actionPhase == ChainPhase.Stop) RefreshChainViews();
        else RefreshChainViews();
    }

    private void ActionList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    private void CmbActionKind_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || PanelActionWait is null) return;
        RefreshActionPanels();
        var k = SelectedActionKind();
        if (k == ActionStepKind.TriggerRule) EnsureRuleListForChainAsync();
        if (k == ActionStepKind.RunService || k == ActionStepKind.SetServiceStartType) EnsureServiceCatalogAsync();
    }

    /// <summary>
    /// v1.8.2：从 CmbActionKind.SelectedItem.Tag 解析当前动作类型。
    /// 不再用 SelectedIndex == (int)ActionStepKind（下拉项已按「流程/动作」拆分并动态重建）。
    /// </summary>
    private ActionStepKind SelectedActionKind()
    {
        if (CmbActionKind.SelectedItem is ComboBoxItem item && item.Tag is string tag)
        {
            return tag switch
            {
                "wait" => ActionStepKind.Wait,
                "run_app" => ActionStepKind.RunApplication,
                "run_service" => ActionStepKind.RunService,
                "trigger_rule" => ActionStepKind.TriggerRule,
                "run_command" => ActionStepKind.RunCommand,
                "set_default_audio" => ActionStepKind.SetDefaultAudio,
                "set_audio_volume" => ActionStepKind.SetAudioVolume,
                "set_service_start_type" => ActionStepKind.SetServiceStartType,
                "file_operation" => ActionStepKind.FileOperation,
                "kill_application" => ActionStepKind.KillApplication,
                _ => ActionStepKind.Wait,
            };
        }
        return ActionStepKind.Wait;
    }

    /// <summary>v1.8.2：按入口重建 CmbActionKind 下拉项——「流程」只有等待；「动作」不含 启动程序/终止程序/服务控制。</summary>
    private void RebuildActionKindItems(bool flowOnly)
    {
        var wasSyncing = _syncing;
        _syncing = true;
        CmbActionKind.Items.Clear();
        if (flowOnly)
        {
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("等待（延时）"), Tag = "wait" });
        }
        else
        {
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("触发规则"), Tag = "trigger_rule" });
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("执行命令"), Tag = "run_command" });
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("切换默认音频设备"), Tag = "set_default_audio" });
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("设置音量/静音"), Tag = "set_audio_volume" });
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("修改服务启动类型"), Tag = "set_service_start_type" });
            CmbActionKind.Items.Add(new ComboBoxItem { Content = L10n.Translate("文件操作"), Tag = "file_operation" });
        }
        CmbActionKind.SelectedIndex = 0;
        _syncing = wasSyncing;
    }

    private static string ActionKindTag(ActionStepKind k) => k switch
    {
        ActionStepKind.Wait => "wait",
        ActionStepKind.RunApplication => "run_app",
        ActionStepKind.RunService => "run_service",
        ActionStepKind.TriggerRule => "trigger_rule",
        ActionStepKind.RunCommand => "run_command",
        ActionStepKind.SetDefaultAudio => "set_default_audio",
        ActionStepKind.SetAudioVolume => "set_audio_volume",
        ActionStepKind.SetServiceStartType => "set_service_start_type",
        ActionStepKind.FileOperation => "file_operation",
        ActionStepKind.KillApplication => "kill_application",
        _ => "wait",
    };

    /// <summary>在 CmbActionKind 中选中指定动作类型（必要时补一个旧版条目，兼容历史规则）。</summary>
    private void SelectActionKind(ActionStepKind k)
    {
        var tag = ActionKindTag(k);
        for (int i = 0; i < CmbActionKind.Items.Count; ++i)
        {
            if (CmbActionKind.Items[i] is ComboBoxItem ci && ci.Tag as string == tag)
            {
                CmbActionKind.SelectedIndex = i;
                return;
            }
        }
        // 旧版步骤类型（启动程序/终止程序/服务控制）已不在新下拉选项中：补一个「（旧版）」项供编辑与兼容
        var legacy = new ComboBoxItem { Content = L10n.Translate("（旧版）") + L10n.Translate(ActionKindLabel(k)), Tag = tag };
        CmbActionKind.Items.Add(legacy);
        CmbActionKind.SelectedIndex = CmbActionKind.Items.Count - 1;
    }

    private void RefreshActionPanels()
    {
        if (PanelActionWait is null) return;
        var k = SelectedActionKind();
        PanelActionWait.Visibility = k == ActionStepKind.Wait ? Visibility.Visible : Visibility.Collapsed;
        PanelActionApp.Visibility = k == ActionStepKind.RunApplication ? Visibility.Visible : Visibility.Collapsed;
        PanelActionSvc.Visibility = k == ActionStepKind.RunService ? Visibility.Visible : Visibility.Collapsed;
        PanelActionRule.Visibility = k == ActionStepKind.TriggerRule ? Visibility.Visible : Visibility.Collapsed;
        PanelActionCmd.Visibility = k == ActionStepKind.RunCommand ? Visibility.Visible : Visibility.Collapsed;
        PanelActionAudio.Visibility = (k == ActionStepKind.SetDefaultAudio || k == ActionStepKind.SetAudioVolume)
            ? Visibility.Visible : Visibility.Collapsed;
        PanelActionSvcStartType.Visibility = k == ActionStepKind.SetServiceStartType ? Visibility.Visible : Visibility.Collapsed;
        PanelActionFile.Visibility = k == ActionStepKind.FileOperation ? Visibility.Visible : Visibility.Collapsed;
        PanelActionKill.Visibility = k == ActionStepKind.KillApplication ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>后台加载规则列表供「触发规则」下拉选择（排除当前规则自身，避免自触发循环）。</summary>
    private async void EnsureRuleListForChainAsync()
    {
        if (_allRulesForChain is not null) { CmbActionRule.ItemsSource = _allRulesForChain; return; }
        try
        {
            var rules = await Task.Run(() => _service.GetRules().ToList());
            _allRulesForChain = rules.Where(r => r.Id != _draft.Id).ToList();
            if (!_syncing) CmbActionRule.ItemsSource = _allRulesForChain;
        }
        catch { CmbActionRule.ItemsSource = new List<RuleConfig>(); }
    }

    private void CmbActionSvc_TextChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args)
    {
        if (args.Reason != AutoSuggestionBoxTextChangeReason.UserInput) return;
        EnsureServiceCatalogAsync();
        var keyword = sender.Text.Trim();
        sender.ItemsSource = string.IsNullOrEmpty(keyword) || _winServices is null
            ? null
            : _winServices.Where(s => s.Name.Contains(keyword, StringComparison.OrdinalIgnoreCase)
                                   || s.DisplayName.Contains(keyword, StringComparison.OrdinalIgnoreCase))
                         .Take(12).ToList();
    }

    private void CmbActionSvc_SuggestionChosen(AutoSuggestBox sender, AutoSuggestBoxSuggestionChosenEventArgs args)
    {
        if (args.SelectedItem is WinServiceInfo s) sender.Text = s.Name;
    }

    private void CmbActionSvc_QuerySubmitted(AutoSuggestBox sender, AutoSuggestBoxQuerySubmittedEventArgs args)
    {
        if (args.ChosenSuggestion is WinServiceInfo s) sender.Text = s.Name;
    }

    private void EnterActionEdit(ActionStep? step, bool flowOnly = false)
    {
        _selectedAction = step;
        _actionListIndex = step is null ? -1 : _draft.ActionSteps.IndexOf(step);
        // v1.8.2：新建/编辑按「流程（仅延时）/ 动作」拆分 CmbActionKind 选项；
        // 编辑旧步骤（启动程序/终止程序/服务控制）时自动归入「动作」类以便兼容。
        bool useFlowOnly = step is null ? flowOnly : step.Kind == ActionStepKind.Wait;
        RebuildActionKindItems(useFlowOnly);
        _syncing = true;
        if (step is null)
        {
            ActionFormShell.FormTitle = L10n.Translate(useFlowOnly ? "新建流程步骤" : "新建动作步骤");
            CmbActionKind.SelectedIndex = 0;
            ChkActionEnabled.IsChecked = true;
            TxtActionDelayMs.Text = "1000";
            // CmbActionApp 的数据源与默认选中（第一项）统一在方法末尾由 RefreshActionAppCombo 处理
            CmbActionSvc.Text = "";
            CmbActionSvcOp.SelectedIndex = 0;
            ChkActionSvcWait.IsChecked = false;
            CmbActionSvcTargetState.SelectedIndex = 0;
            TxtActionSvcWaitTimeout.Text = "30000";
            ChkActionSvcAsk.IsChecked = false;
            CmbActionSvcStartType.Text = "";
            CmbActionSvcStartTypeValue.SelectedIndex = 1;
            ChkActionSvcStartTypeAsk.IsChecked = false;
            CmbActionFileOp.SelectedIndex = 0;
            TxtActionFileSource.Text = "";
            TxtActionFileDestination.Text = "";
            ChkActionFileOverwrite.IsChecked = false;
            ChkActionFileCreateDirs.IsChecked = true;
            ChkActionFileAsk.IsChecked = false;
            CmbActionRule.SelectedIndex = -1;
            ChkActionRuleAsk.IsChecked = false;
            TxtActionCommandLine.Text = "";
            TxtActionWorkDir.Text = "";
            ChkActionCmdWait.IsChecked = false;
            TxtActionCmdTimeout.Text = "30000";
            ChkActionCmdPowerShell.IsChecked = false;
            ChkActionCmdCapture.IsChecked = false;
            ChkActionCmdAsk.IsChecked = false;
            TxtActionAudioEndpoint.Text = "";
            ChkActionAudioRender.IsChecked = true;
            TxtActionAudioVolume.Text = "-1";
            ChkActionAudioMute.IsChecked = false;
            ChkActionAudioAsk.IsChecked = false;
            TxtActionKillGrace.Text = "2000";
            ChkActionKillForce.IsChecked = true;
            ChkActionKillAsk.IsChecked = false;
        }
        else
        {
            ActionFormShell.FormTitle = L10n.Translate("编辑步骤");
            SelectActionKind(step.Kind);   // v1.8.2：按 Tag 选中（兼容旧版步骤类型）
            // v1.8.2.2：启用状态改由列表管理（表单复选框已隐藏）——回填原值仅供
            // 隐藏复选框作为持久化往返的暂存位，用户在表单里看不到也改不了它。
            ChkActionEnabled.IsChecked = step.Enabled;
            TxtActionDelayMs.Text = step.DelayMs.ToString();
            // CmbActionApp 的数据源与默认选中（按 TargetApplicationId 回填）统一在方法末尾处理
            CmbActionSvc.Text = step.TargetServiceName;
            CmbActionSvcOp.SelectedIndex = step.ServiceStart ? 0 : 1;
            ChkActionSvcWait.IsChecked = step.ServiceWaitForState;
            CmbActionSvcTargetState.SelectedIndex = step.ServiceTargetState == 1 ? 1 : 0;
            TxtActionSvcWaitTimeout.Text = step.ServiceWaitTimeoutMs.ToString();
            ChkActionSvcAsk.IsChecked = step.AskUser;
            CmbActionSvcStartType.Text = step.TargetServiceName;
            CmbActionSvcStartTypeValue.SelectedIndex = step.ServiceStartType == 2 ? 0 : step.ServiceStartType == 4 ? 2 : 1;
            ChkActionSvcStartTypeAsk.IsChecked = step.AskUser;
            CmbActionFileOp.SelectedIndex = Math.Clamp(step.FileOp, 0, 3);
            TxtActionFileSource.Text = step.FileSource;
            TxtActionFileDestination.Text = step.FileDestination;
            ChkActionFileOverwrite.IsChecked = step.FileOverwrite;
            ChkActionFileCreateDirs.IsChecked = step.FileCreateDirs;
            ChkActionFileAsk.IsChecked = step.AskUser;
            CmbActionRule.SelectedIndex = -1;
            foreach (var r in _allRulesForChain ?? new())
                if (r.Id == step.TargetRuleId) { CmbActionRule.SelectedItem = r; break; }
            ChkActionRuleAsk.IsChecked = step.AskUser;
            TxtActionCommandLine.Text = step.CommandLine;
            TxtActionWorkDir.Text = step.WorkingDirectory;
            ChkActionCmdWait.IsChecked = step.WaitCompletion;
            TxtActionCmdTimeout.Text = step.TimeoutMs.ToString();
            ChkActionCmdPowerShell.IsChecked = step.UsePowerShell;
            ChkActionCmdCapture.IsChecked = step.CaptureOutput;
            ChkActionCmdAsk.IsChecked = step.AskUser;
            TxtActionAudioEndpoint.Text = step.AudioEndpointId;
            ChkActionAudioRender.IsChecked = step.AudioRender;
            TxtActionAudioVolume.Text = step.AudioVolumePercent.ToString();
            ChkActionAudioMute.IsChecked = step.AudioMute;
            ChkActionAudioAsk.IsChecked = step.AskUser;
            TxtActionKillGrace.Text = step.KillGraceMs.ToString();
            ChkActionKillForce.IsChecked = step.ForceKill;
            ChkActionKillAsk.IsChecked = step.AskUser;
        }
        RefreshActionPanels();
        // 程序下拉必须在所有字段就绪后统一刷新并回填选中项：
        // 设 ItemsSource 会把 SelectedIndex 清成 -1，所以 SelectedIndex 只能在 RefreshActionAppCombo 内、
        // 设完 ItemsSource 之后再设（否则新建步骤默认无选中，保存时报「请选择要启动的程序。」）。
        var appIdx = step is null
            ? 0
            : _draft.Applications.ToList().FindIndex(a => a.Id == step.TargetApplicationId);
        RefreshActionAppCombo(appIdx >= 0 ? appIdx : 0);
        // 终止程序下拉同源同规则：回填逻辑与启动程序一致
        RefreshActionKillAppCombo(appIdx >= 0 ? appIdx : 0);
        _syncing = false;
        ActionFormShell.FormHint = L10n.Translate(step is null ? "填写步骤参数后点右上角保存" : "修改后点右上角保存，或点「取消编辑」放弃本次改动");
        ActionFormShell.FormError = "";   // 进入编辑页清空上一次校验错误
        // P0-3：动作编辑页迁入 Shell 后无独立列表面板参数位；listView 形参在该分支不被使用
        // （HideListPanelFor(ActionEdit) 已显式收起 PanelStart/PanelStopChain）。
        EnterView(ActionFormShell, ActionFormShell, ViewMode.ActionEdit);
        var selKind = SelectedActionKind();
        if (selKind == ActionStepKind.TriggerRule) EnsureRuleListForChainAsync();
        if (selKind == ActionStepKind.RunService || selKind == ActionStepKind.SetServiceStartType) EnsureServiceCatalogAsync();
    }

    /// <summary>v1.8.2：「新建 ▾ → 动作 / 流程」进入新建编辑页（flowOnly=true 时仅延时）。</summary>
    private void EnterActionEditNewForKind(bool flowOnly, bool stopChain)
    {
        _actionPhase = stopChain ? ChainPhase.Stop : ChainPhase.Start;
        _pendingReturnTab = stopChain ? "stop" : null;
        _syncing = false;
        EnterActionEdit(null, flowOnly);
    }

    /// <summary>刷新「启动程序」步骤的程序下拉（数据源=本规则已绑定的程序），
    /// 并在设置完 ItemsSource 后补设选中项（preferredIndex，越界/无数据时为 -1）。
    /// 调用方若正处于批量同步（_syncing）中会原样保留该标志，不提前解除。</summary>
    private void RefreshActionAppCombo(int preferredIndex = 0)
    {
        var wasSyncing = _syncing;
        _syncing = true;
        CmbActionApp.DisplayMemberPath = "Name";
        CmbActionApp.SelectedValuePath = "Id";
        var apps = _draft.Applications.ToList();
        CmbActionApp.ItemsSource = apps;
        CmbActionApp.SelectedIndex = apps.Count == 0 ? -1 : Math.Clamp(preferredIndex, 0, apps.Count - 1);
        _syncing = wasSyncing;
    }

    /// <summary>刷新「终止程序」步骤的程序下拉（与启动程序下拉同源：本规则已绑定的程序）。</summary>
    private void RefreshActionKillAppCombo(int preferredIndex = 0)
    {
        var wasSyncing = _syncing;
        _syncing = true;
        CmbActionKillApp.DisplayMemberPath = "Name";
        CmbActionKillApp.SelectedValuePath = "Id";
        var apps = _draft.Applications.ToList();
        CmbActionKillApp.ItemsSource = apps;
        CmbActionKillApp.SelectedIndex = apps.Count == 0 ? -1 : Math.Clamp(preferredIndex, 0, apps.Count - 1);
        _syncing = wasSyncing;
    }

    private bool TryCommitActionForm(bool silent, out string error)
    {
        error = "";
        if (_selectedAction is null) { /* 新建 */ }
        var kind = SelectedActionKind();   // v1.8.2：按 Tag 解析（下拉项已按流程/动作拆分）
        // v1.8.2.2：启用状态改由列表管理（表单复选框已隐藏）。隐藏复选框在此作为
        // 原值暂存位：进入编辑时回填原 Enabled、用户不可触碰，保存时原样读回；
        // 新建步骤默认启用（EnterActionEdit/FillActionPanel 已设 IsChecked=true）。
        var step = new ActionStep
        {
            Kind = kind,
            Enabled = ChkActionEnabled.IsChecked == true,
        };
        switch (kind)
        {
            case ActionStepKind.Wait:
                if (!int.TryParse(TxtActionDelayMs.Text.Trim(), out var ms) || ms < 0 || ms > 600000)
                {
                    error = "等待时长请输入 0~600000 的整数毫秒。";
                    return false;
                }
                step.DelayMs = ms;
                break;
            case ActionStepKind.RunApplication:
                if (_draft.Applications.Count == 0)
                {
                    error = "本规则尚未绑定任何程序，请先在「程序控制」页添加程序。";
                    return false;
                }
                step.TargetApplicationId = (CmbActionApp.SelectedItem as ApplicationConfig)?.Id
                    ?? CmbActionApp.SelectedValue as string ?? "";
                if (string.IsNullOrEmpty(step.TargetApplicationId))
                {
                    error = "请选择要启动的程序。";
                    return false;
                }
                break;
            case ActionStepKind.RunService:
                step.TargetServiceName = CmbActionSvc.Text.Trim();
                if (step.TargetServiceName.Length == 0)
                {
                    error = "请填写或选择服务名。";
                    return false;
                }
                step.ServiceStart = CmbActionSvcOp.SelectedIndex != 1;
                step.ServiceWaitForState = ChkActionSvcWait.IsChecked == true;
                step.ServiceTargetState = CmbActionSvcTargetState.SelectedIndex == 1 ? 1 : 4;
                if (!int.TryParse(TxtActionSvcWaitTimeout.Text.Trim(), out var svcTimeoutMs)
                    || svcTimeoutMs < 0 || svcTimeoutMs > 600000)
                {
                    error = L10n.Translate("服务等待超时请输入 0~600000 的整数毫秒。");
                    return false;
                }
                step.ServiceWaitTimeoutMs = svcTimeoutMs;
                step.AskUser = ChkActionSvcAsk.IsChecked == true;
                break;
            case ActionStepKind.TriggerRule:
                step.TargetRuleId = (CmbActionRule.SelectedItem as RuleConfig)?.Id ?? "";
                if (step.TargetRuleId.Length == 0)
                {
                    error = "请选择要触发的目标规则。";
                    return false;
                }
                step.AskUser = ChkActionRuleAsk.IsChecked == true;
                break;
            case ActionStepKind.RunCommand:
                step.CommandLine = TxtActionCommandLine.Text.Trim();
                if (step.CommandLine.Length == 0)
                {
                    error = "请填写要执行的命令行。";
                    return false;
                }
                step.WorkingDirectory = TxtActionWorkDir.Text.Trim();
                if (!int.TryParse(TxtActionCmdTimeout.Text.Trim(), out var cmdTimeoutMs)
                    || cmdTimeoutMs < 0 || cmdTimeoutMs > 600000)
                {
                    error = "等待超时请输入 0~600000 的整数毫秒。";
                    return false;
                }
                step.WaitCompletion = ChkActionCmdWait.IsChecked == true;
                step.UsePowerShell = ChkActionCmdPowerShell.IsChecked == true;
                step.CaptureOutput = ChkActionCmdCapture.IsChecked == true;
                step.TimeoutMs = cmdTimeoutMs;
                step.AskUser = ChkActionCmdAsk.IsChecked == true;
                break;
            case ActionStepKind.SetDefaultAudio:
            case ActionStepKind.SetAudioVolume:
                step.AudioEndpointId = TxtActionAudioEndpoint.Text.Trim();
                step.AudioRender = ChkActionAudioRender.IsChecked == true;
                step.AudioMute = ChkActionAudioMute.IsChecked == true;
                step.AudioVolumePercent = int.TryParse(TxtActionAudioVolume.Text.Trim(), out var avp)
                    ? Math.Max(-1, Math.Min(100, avp)) : -1;
                step.AskUser = ChkActionAudioAsk.IsChecked == true;
                break;
            case ActionStepKind.SetServiceStartType:
                step.TargetServiceName = CmbActionSvcStartType.Text.Trim();
                if (step.TargetServiceName.Length == 0)
                {
                    error = "请填写或选择服务名。";
                    return false;
                }
                step.ServiceStartType = CmbActionSvcStartTypeValue.SelectedIndex == 0 ? 2
                                      : CmbActionSvcStartTypeValue.SelectedIndex == 2 ? 4 : 3;
                step.AskUser = ChkActionSvcStartTypeAsk.IsChecked == true;
                break;
            case ActionStepKind.FileOperation:
                step.FileOp = Math.Clamp(CmbActionFileOp.SelectedIndex, 0, 3);
                step.FileSource = TxtActionFileSource.Text.Trim();
                step.FileDestination = TxtActionFileDestination.Text.Trim();
                step.FileOverwrite = ChkActionFileOverwrite.IsChecked == true;
                step.FileCreateDirs = ChkActionFileCreateDirs.IsChecked == true;
                step.AskUser = ChkActionFileAsk.IsChecked == true;
                if (step.FileOp != 3 && (step.FileSource.Length == 0 || step.FileDestination.Length == 0))
                {
                    error = L10n.Translate("文件操作：请填写源路径和目标路径。");
                    return false;
                }
                if (step.FileOp == 3 && step.FileDestination.Length == 0)
                {
                    error = L10n.Translate("文件操作：请填写源路径和目标路径。");
                    return false;
                }
                break;
            case ActionStepKind.KillApplication:
                if (_draft.Applications.Count == 0)
                {
                    error = "本规则尚未绑定任何程序，请先在「程序控制」页添加程序。";
                    return false;
                }
                step.TargetApplicationId = (CmbActionKillApp.SelectedItem as ApplicationConfig)?.Id
                    ?? CmbActionKillApp.SelectedValue as string ?? "";
                if (string.IsNullOrEmpty(step.TargetApplicationId))
                {
                    error = "请选择要终止的程序。";
                    return false;
                }
                if (!int.TryParse(TxtActionKillGrace.Text.Trim(), out var killGraceMs)
                    || killGraceMs < 0 || killGraceMs > 600000)
                {
                    error = "优雅关闭宽限期请输入 0~600000 的整数毫秒。";
                    return false;
                }
                step.KillGraceMs = killGraceMs;
                step.ForceKill = ChkActionKillForce.IsChecked == true;
                step.AskUser = ChkActionKillAsk.IsChecked == true;
                break;
        }
        RecordUndoPoint();
        if (_actionPhase == ChainPhase.Stop)
        {
            var existing = _selectedAction is null ? null : _draft.StopChain.Items
                .FirstOrDefault(i => i.Kind == ChainItemKind.Action && ReferenceEquals(i.Action, _selectedAction));
            if (existing is not null)
            {
                existing.Action = step; existing.Enabled = step.Enabled; existing.AskUser = step.AskUser;
            }
            else _draft.StopChain.AddAction(step, 0);
        }
        else if (_selectedAction is not null && _draft.ActionSteps.Contains(_selectedAction))
        {
            var idx = _draft.ActionSteps.IndexOf(_selectedAction);
            _draft.ActionSteps[idx] = step;
        }
        else
        {
            _draft.ActionSteps.Add(step);
        }
        _selectedAction = null;
        _actionListIndex = -1;
        LoadActionList();
        RefreshChainViews();
        RefreshDiscCustomApp();
        if (!silent) ShowToast(L10n.Translate("已保存动作链步骤。"), ToastKind.Success);
        return true;
    }

    private void BtnActionAdd_Click(object sender, RoutedEventArgs e)
    {
        EnterActionEdit(null);
    }

    private void BtnActionEdit_Click(object sender, RoutedEventArgs e)
    {
        var row = SelectedRows("action").FirstOrDefault();
        if (row?.Model is not ActionStep step)
        {
            ShowToast(L10n.Translate("请先勾选要编辑的步骤。"), ToastKind.Error);
            return;
        }
        EnterActionEdit(step);
    }

    private void BtnActionSave_Click(object sender, RoutedEventArgs e)
    {
        if (!TryCommitActionForm(silent: false, out var err))
        {
            ShowToast(err, ToastKind.Error);
            return;
        }
        ExitEditView();
        if (_pendingReturnTab is not null)
        {
            // v1.8.0：停止链动作编辑保存后页签不变（仍是 stop），ExitEditView 已恢复列表面板；
            // 仅复位阶段标记。
            _pendingReturnTab = null;
            _actionPhase = ChainPhase.Start;
        }
    }

    private void BtnActionCancel_Click(object sender, RoutedEventArgs e)
    {
        _selectedAction = null;
        ExitEditView();
        if (_pendingReturnTab is not null)
        {
            // v1.8.0：停止链动作编辑取消后页签不变，ExitEditView 已恢复列表面板。
            _pendingReturnTab = null;
            _actionPhase = ChainPhase.Start;
        }
        ShowToast(L10n.Translate("已取消编辑。"), ToastKind.Info);
    }

    private void BtnActionMoveUp_Click(object sender, RoutedEventArgs e) => MoveActionRow(-1);

    private void BtnActionMoveDown_Click(object sender, RoutedEventArgs e) => MoveActionRow(+1);

    private void MoveActionRow(int delta)
    {
        var row = SelectedRows("action").FirstOrDefault();
        if (row?.Model is not ActionStep step)
        {
            ShowToast(L10n.Translate("请先勾选要移动的步骤。"), ToastKind.Error);
            return;
        }
        var idx = _draft.ActionSteps.IndexOf(step);
        var to = idx + delta;
        if (idx < 0 || to < 0 || to >= _draft.ActionSteps.Count) return;
        RecordUndoPoint();
        _draft.ActionSteps.RemoveAt(idx);
        _draft.ActionSteps.Insert(to, step);
        LoadActionList();
        // 保持选中便于连续移动
        if (StartChainList.ItemsSource is IEnumerable<EditorRow> rows)
        {
            var target = rows.FirstOrDefault(r => ReferenceEquals(r.Model, step));
            if (target is not null) StartChainList.SelectedItem = target;
        }
    }

    // 动作链行在「更多」菜单中的删除/启用/禁用由 DeleteRows/SetRowsEnabled 统一处理（kind = "action"）

    // ================================================================ 撤销 / 重做（草稿 JSON 快照栈）

    private readonly Stack<string> _undoStack = new();
    private readonly Stack<string> _redoStack = new();
    private string? _undoBaseline;
    private const int kMaxUndo = 30;

    private static readonly System.Text.Json.JsonSerializerOptions UndoJsonOptions = new()
    {
        WriteIndented = false,
        IncludeFields = false,
    };

    private string SnapshotDraft() => System.Text.Json.JsonSerializer.Serialize(_draft, UndoJsonOptions);

    /// <summary>在修改草稿前调用：把当前状态压入撤销栈并清空重做栈。</summary>
    private void RecordUndoPoint()
    {
        var snap = SnapshotDraft();
        // 与上一次记录的基线相同则避免重复入栈（例如重新提交无改动表单）
        if (_undoBaseline == snap) return;
        _undoStack.Push(snap);
        while (_undoStack.Count > kMaxUndo)
        {
            // Stack 无法从底部移除：转数组重建保留最新 kMaxUndo 条
            var keep = _undoStack.Take(kMaxUndo).Reverse().ToList();
            _undoStack.Clear();
            foreach (var s in keep) _undoStack.Push(s);
        }
        _redoStack.Clear();
        _undoBaseline = snap;
        UpdateUndoButtons();
    }

    private void UpdateUndoButtons()
    {
        // 控件在 HlEditorToolbar 内部（通过 EditorToolbar 代理访问）；仍在 XAML 树中，UIA 可查到
        if (EditorToolbar is not null)
        {
            EditorToolbar.UndoButton.IsEnabled = _undoStack.Count > 0;
            EditorToolbar.RedoButton.IsEnabled = _redoStack.Count > 0;
        }
        UpdateDirtyBadge();
    }

    private void Undo_Accel_Invoked(Microsoft.UI.Xaml.Input.KeyboardAccelerator sender,
                                    Microsoft.UI.Xaml.Input.KeyboardAcceleratorInvokedEventArgs args)
    {
        args.Handled = true;
        DoUndo();
    }

    private void Redo_Accel_Invoked(Microsoft.UI.Xaml.Input.KeyboardAccelerator sender,
                                    Microsoft.UI.Xaml.Input.KeyboardAcceleratorInvokedEventArgs args)
    {
        args.Handled = true;
        DoRedo();
    }



    private void DoUndo()
    {
        if (_undoStack.Count == 0) return;
        // 当前状态压入重做栈；还原前丢弃正在编辑的表单状态
        _redoStack.Push(SnapshotDraft());
        var prev = _undoStack.Pop();
        _undoBaseline = _undoStack.Count > 0 ? _undoStack.Peek() : null;
        RestoreDraft(prev);
        UpdateUndoButtons();
        ShowToast(L10n.Translate("已撤销上一步修改。"), ToastKind.Info);
    }

    private void DoRedo()
    {
        if (_redoStack.Count == 0) return;
        _undoStack.Push(SnapshotDraft());
        _undoBaseline = _undoStack.Peek();
        var next = _redoStack.Pop();
        RestoreDraft(next);
        UpdateUndoButtons();
        ShowToast(L10n.Translate("已重做修改。"), ToastKind.Info);
    }

    /// <summary>用快照 JSON 还原草稿并重新填充全部界面（控件与草稿重新对齐）。</summary>
    private void RestoreDraft(string json)
    {
        RuleConfig? restored = null;
        try { restored = System.Text.Json.JsonSerializer.Deserialize<RuleConfig>(json, UndoJsonOptions); }
        catch { return; }
        if (restored is null) return;
        _draft = restored;
        _draft.Execution ??= new ExecutionPolicy();
        _draft.Conditions ??= new ConditionGroup();
        _draft.Exclusions ??= new ConditionGroup();
        _draft.StartChain ??= new ChainConfig();
        _draft.StopChain ??= new ChainConfig();
        _selectedApp = null;
        _selectedSvc = null;
        _selectedAction = null;
        _appFormDirty = false;
        _svcFormDirty = false;
        _condEditTarget = null;
        _condEditGroup = null;
        ExitEditView();
        FillHeader();
        FillConditionPanel();
        FillAppPanel();
        FillActionPanel();
        LoadConditionRows();
        LoadExclusions();
        LoadAppList(selectFirst: false);
        LoadSvcList(selectFirst: false);
        LoadActionList();
    }

    /// <summary>拖拽重排后，按新顺序就地更新指定类型的链项，保持其它类型项的位置与 stage 不变。</summary>
    private static void ReplaceChainKind<T>(ChainConfig chain, ChainItemKind kind, IEnumerable<T> items)
    {
        var indices = chain.Items.Select((it, i) => (it, i))
            .Where(x => x.it.Kind == kind).Select(x => x.i).ToList();
        var list = items.ToList();
        for (int n = 0; n < Math.Min(indices.Count, list.Count); ++n)
        {
            var slot = chain.Items[indices[n]];
            if (kind == ChainItemKind.Application && list[n] is ApplicationConfig a)
            {
                slot.App = a; slot.Enabled = a.Enabled; slot.AskUser = a.AskUser;
            }
            else if (kind == ChainItemKind.Service && list[n] is ServiceActionConfig s)
            {
                slot.Service = s; slot.Enabled = s.Enabled; slot.AskUser = s.AskUser;
            }
            else if (kind == ChainItemKind.Action && list[n] is ActionStep st)
            {
                slot.Action = st; slot.Enabled = st.Enabled; slot.AskUser = st.AskUser;
            }
        }
    }

    // ================================================================ 层级总览与双执行链视图

    /// <summary>总览树折叠状态（node key 集合）。启动链折叠时隐藏其下子项，停止链同理。</summary>
    private readonly HashSet<string> _overviewCollapsed = new();

    /// <summary>按折叠状态过滤总览行：折叠「启动执行链」→ 隐藏其下 Depth≥2 项，直到下一个 Depth≤1 节点。</summary>
    private List<EditorRow> ApplyOverviewCollapse(List<EditorRow> rows)
    {
        if (_overviewCollapsed.Count == 0) return rows;
        var result = new List<EditorRow>();
        string? collapseSection = null;
        foreach (var r in rows)
        {
            // 遇新的 depth<=1 节点时结束上一个折叠区
            if (r.Depth <= 1)
            {
                collapseSection = null;
                if (r.IsExpandable && _overviewCollapsed.Contains(r.NodeKey)) collapseSection = r.NodeKey;
            }
            if (collapseSection is not null && r.Depth > 1) continue;
            result.Add(r);
        }
        return result;
    }

    /// <summary>树形总览展开/折叠按钮点击：切换节点折叠状态并刷新。</summary>
    private void OverviewExpand_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement fe || fe.Tag is not EditorRow row) return;
        if (!row.IsExpandable) return;
        if (!_overviewCollapsed.Remove(row.NodeKey)) _overviewCollapsed.Add(row.NodeKey);
        // v1.8.2.1：只重建总览树——RefreshChainViews 会连链列表/复选框一起重刷，
        // 点箭头时链数据根本没变，全量刷新导致整个列表闪烁（视觉上像全局刷新）。
        RefreshOverviewOnly();
    }

    private static string ActionKindLabel(ActionStepKind kind) => kind switch
    {
        ActionStepKind.Wait => "等待",
        ActionStepKind.RunApplication => "启动程序",
        ActionStepKind.RunService => "服务控制",
        ActionStepKind.TriggerRule => "触发规则",
        ActionStepKind.RunCommand => "执行命令",
        ActionStepKind.SetDefaultAudio => "切换默认音频设备",
        ActionStepKind.SetAudioVolume => "设置音量/静音",
        ActionStepKind.SetServiceStartType => "修改服务启动类型",
        ActionStepKind.FileOperation => "文件操作",
        _ => "动作",
    };

    private static string ServiceKindLabel(ServiceActionKind kind) => kind switch
    {
        ServiceActionKind.Start => "启动",
        ServiceActionKind.Stop => "停止",
        _ => "保持",
    };

    /// <summary>把一条链按 Stage 展开为层级行：阶段标题 + 各链项，供总览与链视图共用。</summary>
    private List<EditorRow> ChainOverviewRows(ChainConfig chain, string tag, bool showStageHeaders, bool draggable = false)
    {
        var rows = new List<EditorRow>();
        var stages = chain.Items.GroupBy(i => Math.Max(0, i.Stage)).OrderBy(g => g.Key);
        foreach (var group in stages)
        {
            if (showStageHeaders)
            {
                rows.Add(new EditorRow
                {
                    Category = L10n.Translate("阶段"),
                    Text = L10n.Translate($"阶段 {group.Key}"),
                    Description = L10n.Translate(chain.Parallel ? "同时执行" : "依次执行"),
                    Depth = 2, Enabled = true, NavigateTag = tag,
                });
            }
            foreach (var it in group)
            {
                string category, text, desc;
                if (it.Kind == ChainItemKind.Application)
                {
                    var a = it.App;
                    category = L10n.Translate("程序控制");
                    // v1.8.2：程序项操作（启动/终止）直接体现在行文案上
                    text = (it.AppOp == AppOperation.Terminate
                        ? L10n.Translate("终止程序 ")
                        : L10n.Translate("启动程序 ")) +
                        (string.IsNullOrEmpty(a.Name) ? a.Path : a.Name);
                    desc = string.IsNullOrEmpty(a.Path) ? "" : a.Path;
                }
                else if (it.Kind == ChainItemKind.Service)
                {
                    var svc = it.Service;
                    category = L10n.Translate("服务控制");
                    text = string.IsNullOrEmpty(svc.DisplayName) ? svc.Name : svc.DisplayName;
                    desc = L10n.Translate(tag == "stop" ? ServiceKindLabel(svc.DisconnectAction)
                                                        : ServiceKindLabel(svc.ConnectAction));
                }
                else
                {
                    var st = it.Action;
                    category = st.Kind == ActionStepKind.Wait ? L10n.Translate("流程控制") : L10n.Translate("动作控制");
                    text = L10n.Translate(ActionKindLabel(st.Kind));
                    desc = RuleDisplay.ActionStepText(st, _draft);
                }
                rows.Add(new EditorRow
                {
                    Category = category, Text = text, Description = desc,
                    Kind = tag == "stop" ? "stop" : "chain",
                    Depth = showStageHeaders ? 3 : 2,
                    Enabled = it.Enabled, NavigateTag = tag,
                    Model = it,
                    ShowDragHandle = draggable,
                    // v1.8.2.2：链管理列表行带多选复选框（批量启停/删除的载体）；
                    // 总览/投影行（draggable=false）不带。
                    ShowSelectCheckBox = draggable,
                });
            }
        }
        return rows;
    }

    /// <summary>刷新规则总览、启动链投影与停止链投影；任一分类增删改后调用即自动出现。</summary>
    private void RefreshChainViews()
    {
        if (_syncing) return;
        _syncing = true;
        try
        {
            RefreshOverviewOnly();
            // v1.8.2：链列表的 ItemsSource 必须与总览分开建（列表行带拖动把手，总览行不带）；
            // 否则切页签经 RefreshChainViews 覆盖后拖动把手/更多按钮就消失了。
            var startListRows = ChainOverviewRows(_draft.StartChain, "chain", showStageHeaders: false, draggable: true)
                .Where(r => r.Model is ChainItem).ToList();
            var customStopRows = ChainOverviewRows(_draft.StopChain, "stop", showStageHeaders: false, draggable: true);
            StartChainList.ItemsSource = startListRows;
            StopChainList.ItemsSource = customStopRows;
            TxtNoStartChain.Visibility = startListRows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            TxtNoStopChain.Visibility = customStopRows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            ChkStartParallel.IsChecked = _draft.StartChain.Parallel;
            ChkStopParallel.IsChecked = _draft.StopChain.Parallel;
        }
        finally { _syncing = false; }
    }

    /// <summary>v1.8.2.1：只重建总览树（OverviewList + 投影列表），不动链列表/复选框。
    /// 展开箭头点击走这里：链数据没变时全量刷新会让整个列表重新容器化而闪烁。</summary>
    private void RefreshOverviewOnly()
    {
        var overview = new List<EditorRow>
        {
            new() { Category = L10n.Translate("规则"), Text = _draft.Name,
                    Description = _draft.Enabled ? "" : L10n.Translate("已禁用"),
                    Depth = 0, Enabled = _draft.Enabled, NavigateTag = "overview",
                    IsExpandable = true, IsExpanded = !_overviewCollapsed.Contains("rule"), NodeKey = "rule" },
            new() { Category = L10n.Translate("触发条件"),
                    Text = L10n.Translate("根组") + " " + _draft.Conditions.Logic,
                    Description = RuleDisplay.ConditionSummary(_draft.Conditions),
                    ToolTip = RuleDisplay.ConditionGroupToolTip(_draft.Conditions),
                    Depth = 1, NavigateTag = "conditions" },
        };
        if (_draft.Exclusions.Children.Count > 0)
        {
            overview.Add(new EditorRow
            {
                Category = L10n.Translate("触发条件"),
                Text = L10n.Translate("排除条件"),
                Description = RuleDisplay.ConditionSummary(_draft.Exclusions),
                ToolTip = RuleDisplay.ConditionGroupToolTip(_draft.Exclusions),
                Depth = 1, NavigateTag = "conditions",
            });
        }
        overview.Add(new EditorRow
        {
            Category = L10n.Translate("插入执行链"),
            Text = L10n.Translate(_draft.StartChain.Parallel ? "同时执行" : "依次执行"),
            Description = $"{_draft.StartChain.Items.Count}{L10n.Translate(" 项")}",
            Depth = 1, NavigateTag = "start",
            IsExpandable = true, IsExpanded = !_overviewCollapsed.Contains("start"), NodeKey = "start",
        });
        var startRows = ChainOverviewRows(_draft.StartChain, "start", showStageHeaders: false);
        overview.AddRange(startRows.Select(r => new EditorRow
        {
            Category = r.Category, Text = r.Text, Description = r.Description,
            Depth = r.Depth + 1, Enabled = r.Enabled, NavigateTag = r.NavigateTag,
            Model = r.Model,
        }));
        overview.Add(new EditorRow
        {
            Category = L10n.Translate("拔出执行链"),
            Text = L10n.Translate(_draft.StopChain.Parallel ? "同时执行" : "依次执行"),
            Description = $"{_draft.StopChain.Items.Count}{L10n.Translate(" 项")}",
            Depth = 1, NavigateTag = "stop",
            IsExpandable = true, IsExpanded = !_overviewCollapsed.Contains("stop"), NodeKey = "stop",
        });
        var stopRows = StopInheritedRows();
        overview.AddRange(stopRows.Select(r => new EditorRow
        {
            Category = r.Category, Text = r.Text, Description = r.Description,
            Depth = r.Depth + 1, Enabled = r.Enabled, NavigateTag = "stop",
            Model = r.Model,
        }));
        var customStopRows = ChainOverviewRows(_draft.StopChain, "stop", showStageHeaders: false, draggable: true);
        overview.AddRange(customStopRows.Select(r => new EditorRow
        {
            Category = r.Category, Text = r.Text, Description = r.Description,
            Depth = r.Depth + 1, Enabled = r.Enabled, NavigateTag = "stop",
            Model = r.Model,
        }));
        overview.Add(new EditorRow
        {
            Category = L10n.Translate("执行策略"),
            Text = L10n.Translate("触发延迟") + $" {_draft.Execution.TriggerDelayMs} ms",
            Description = L10n.Translate("冷却") + $" {_draft.Execution.CooldownMs} ms",
            Depth = 1, NavigateTag = "execution",
        });
        // 树形折叠：若「启动执行链」节点折叠，隐藏其下 Depth>=2 的项；停止链同理。
        overview = ApplyOverviewCollapse(overview);
        OverviewList.ItemsSource = overview;
        // 投影列表与总览共用构建结果，随总览一起刷新（数据同源：启动链的停止策略投影）
        StopInheritedList.ItemsSource = stopRows;
        TxtNoStopInherited.Visibility = stopRows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    /// <summary>停止执行链的自动投影：启动链中程序各自的停止策略 + 服务断开动作。</summary>
    private List<EditorRow> StopInheritedRows()
    {
        var rows = new List<EditorRow>();
        foreach (var it in _draft.StartChain.Items)
        {
            if (!it.Enabled) continue;
            if (it.Kind == ChainItemKind.Application)
            {
                var a = it.App;
                rows.Add(new EditorRow
                {
                    // v1.8.2：停止链投影行是「拔出硬件时的停止策略」，分类列写「拔出硬件」而非「程序停止」
                    Category = L10n.Translate("拔出硬件"),
                    Text = string.IsNullOrEmpty(a.Name) ? a.Path : a.Name,
                    Description = RuleDisplay.DisconnectSummary(a.Disconnect),
                    Depth = 2, Enabled = true, NavigateTag = "start", Model = it,
                });
            }
            else if (it.Kind == ChainItemKind.Service && it.Service.DisconnectAction != ServiceActionKind.None)
            {
                var svc = it.Service;
                rows.Add(new EditorRow
                {
                    Category = L10n.Translate("拔出硬件"),
                    Text = string.IsNullOrEmpty(svc.DisplayName) ? svc.Name : svc.DisplayName,
                    Description = L10n.Translate(ServiceKindLabel(svc.DisconnectAction)),
                    Depth = 2, Enabled = true, NavigateTag = "start", Model = it,
                });
            }
        }
        return rows;
    }

    private void OverviewList_ItemClick(object sender, ItemClickEventArgs e)
    {
        if (e.ClickedItem is not EditorRow row) return;
        var cat = row.Category;
        if (cat == L10n.Translate("程序控制")) _startGroup = "apps";
        else if (cat == L10n.Translate("服务控制")) _startGroup = "services";
        else if (cat == L10n.Translate("流程控制") || cat == L10n.Translate("动作控制")) _startGroup = "actions";
        SelectTab(row.NavigateTag);
    }

    private void BtnStartGroup_Click(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string tag) _startGroup = tag;
        SelectTab("start");
    }

    private void ChkStartParallel_Changed(object sender, RoutedEventArgs e)
    {
        if (!_initialized || _syncing) return;
        _draft.StartChain.Parallel = ChkStartParallel.IsChecked == true;
        RefreshChainViews();
    }

    private void ChkStopParallel_Changed(object sender, RoutedEventArgs e)
    {
        if (!_initialized || _syncing) return;
        _draft.StopChain.Parallel = ChkStopParallel.IsChecked == true;
        RefreshChainViews();
    }

    private void BtnStopStepEdit_Click(object sender, RoutedEventArgs e)
    {
        if (StopChainList.SelectedItem is not EditorRow row || row.Model is not ChainItem it)
        {
            ShowToast(L10n.Translate("请先选中要编辑的拔出项。"), ToastKind.Error);
            return;
        }
        // v1.8.2：停止链项也可能是程序/服务/动作/流程——按类型打开对应编辑表单
        _chainMenuForStop = true;
        OpenChainItemForEdit(it);
    }

    private void BtnStopStepUp_Click(object sender, RoutedEventArgs e) => MoveStopChainRow(-1);
    private void BtnStopStepDown_Click(object sender, RoutedEventArgs e) => MoveStopChainRow(+1);

    private void MoveStopChainRow(int delta)
    {
        if (StopChainList.SelectedItem is not EditorRow row || row.Model is not ChainItem it)
        {
            ShowToast(L10n.Translate("请先在拔出链上选中要移动的项目。"), ToastKind.Error);
            return;
        }
        var idx = _draft.StopChain.Items.IndexOf(it);
        var to = idx + delta;
        if (idx < 0 || to < 0 || to >= _draft.StopChain.Items.Count) return;
        RecordUndoPoint();
        _draft.StopChain.Items.RemoveAt(idx);
        _draft.StopChain.Items.Insert(to, it);
        RefreshChainViews();
        if (StopChainList.ItemsSource is IEnumerable<EditorRow> rows)
        {
            var target = rows.FirstOrDefault(r => ReferenceEquals(r.Model, it));
            if (target is not null) StopChainList.SelectedItem = target;
        }
    }

    private void BtnStopStepDelete_Click(object sender, RoutedEventArgs e)
    {
        if (StopChainList.SelectedItem is not EditorRow row || row.Model is not ChainItem it)
        {
            ShowToast(L10n.Translate("请先选中要删除的拔出项。"), ToastKind.Error);
            return;
        }
        RecordUndoPoint();
        _draft.StopChain.Items.Remove(it);
        RefreshChainViews();
        ShowToast(L10n.Translate("已删除拔出项。"), ToastKind.Success);
    }

    private void StopChainList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    private void StopChainList_DoubleTapped(object sender, Microsoft.UI.Xaml.Input.DoubleTappedRoutedEventArgs e)
    {
        if (StopChainList.SelectedItem is EditorRow row && row.Model is ChainItem it)
        {
            e.Handled = true;
            _chainMenuForStop = true;
            OpenChainItemForEdit(it);
        }
    }

    // ================================================================ 统一执行链（新建下拉菜单 / 编辑 / 移动）

    /// <summary>v1.8.2：新建菜单的上下文——true = 从「停止执行链」的新建菜单打开。</summary>
    private bool _chainMenuForStop;

    /// <summary>启动链「新建 ▾」：记录上下文后弹出下拉菜单（菜单由 XAML Flyout 声明）。</summary>
    private void BtnChainAdd_Click(object sender, RoutedEventArgs e) => _chainMenuForStop = false;

    /// <summary>新建菜单项点击：程序 / 服务 / 动作 / 流程 / 从启动项导入（v1.8.2）。</summary>
    private void ChainAddMenu_Click(object sender, RoutedEventArgs e)
    {
        if (sender is not FrameworkElement fe || fe.Tag is not string kind) return;
        switch (kind)
        {
        case "app":
            EnterAppEditNew(stopChain: _chainMenuForStop);
            break;
        case "svc":
            EnterSvcEditNew(stopChain: _chainMenuForStop);
            break;
        case "action":
            EnterActionEditNewForKind(flowOnly: false, stopChain: _chainMenuForStop);
            break;
        case "flow":
            EnterActionEditNewForKind(flowOnly: true, stopChain: _chainMenuForStop);
            break;
        case "import":
            BtnAppImport_Click(sender, e);
            break;
        }
    }

    /// <summary>停止链「新建 ▾」：记录上下文（保存后落到 StopChain）。</summary>
    private void BtnStopStepAdd_Click(object sender, RoutedEventArgs e) => _chainMenuForStop = true;

    /// <summary>统一链「编辑所选」：按选中行类型打开对应表单。</summary>
    private void BtnChainEdit_Click(object sender, RoutedEventArgs e)
    {
        if (StartChainList.SelectedItem is not EditorRow row || row.Model is not ChainItem it)
        {
            ShowToast(L10n.Translate("请先在链上选中要编辑的项目。"), ToastKind.Error);
            return;
        }
        OpenChainItemForEdit(it);
    }

    /// <summary>统一链「上移/下移」：交换链项顺序（跨阶段边界同样允许，阶段号不变）。</summary>
    private void BtnChainMoveUp_Click(object sender, RoutedEventArgs e) => MoveChainRow(-1);

    private void BtnChainMoveDown_Click(object sender, RoutedEventArgs e) => MoveChainRow(+1);

    private void MoveChainRow(int delta)
    {
        if (StartChainList.SelectedItem is not EditorRow row || row.Model is not ChainItem it)
        {
            ShowToast(L10n.Translate("请先在链上选中要移动的项目。"), ToastKind.Error);
            return;
        }
        var idx = _draft.StartChain.Items.IndexOf(it);
        var to = idx + delta;
        if (idx < 0 || to < 0 || to >= _draft.StartChain.Items.Count) return;
        RecordUndoPoint();
        _draft.StartChain.Items.RemoveAt(idx);
        _draft.StartChain.Items.Insert(to, it);
        LoadAppList(selectFirst: false);
        RefreshChainViews();
        // 保持选中便于连续移动
        if (StartChainList.ItemsSource is IEnumerable<EditorRow> rows)
        {
            var target = rows.FirstOrDefault(r => ReferenceEquals(r.Model, it));
            if (target is not null) StartChainList.SelectedItem = target;
        }
    }

    /// <summary>统一链选中变化：刷新批量工具条（链行用复选框多选）。</summary>
    private void StartChainList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    /// <summary>统一链双击行：按类型打开对应编辑表单（与总览树一致）。</summary>
    private void StartChainList_DoubleTapped(object sender, Microsoft.UI.Xaml.Input.DoubleTappedRoutedEventArgs e)
    {
        if (StartChainList.SelectedItem is EditorRow row && row.Model is ChainItem it)
        {
            e.Handled = true;
            OpenChainItemForEdit(it);
        }
    }

    // ================================================================ 空态新建入口（任务书 Phase 5：空状态提供直接新建入口）
    // v1.8.0：链空态不再内置新建按钮，仅保留条件空态入口。

    private void EmptyNewCond_Click(object sender, RoutedEventArgs e) => BtnAddLeaf_Click(sender, e);
}
