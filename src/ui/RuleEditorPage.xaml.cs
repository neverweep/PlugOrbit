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
    private ApplicationConfig? _selectedApp;
    private bool _appFormDirty;     // 程序详情表单是否有未保存的输入
    private int _appListIndex = -1; // 当前表单对应的列表行（用于校验失败时回退选中）
    private ServiceActionConfig? _selectedSvc;
    private bool _svcFormDirty;     // 服务动作表单是否有未保存的输入
    private int _svcListIndex = -1;
    private ActionStep? _selectedAction;  // 动作链：当前编辑的步骤
    private int _actionListIndex = -1;
    private List<RuleConfig>? _allRulesForChain;  // 触发规则下拉：全部规则（后台加载）
    private string _currentTab = "conditions";
    private DispatcherTimer? _toastTimer;
    private Storyboard? _toastAnimation;

    // 三个分页统一采用「列表视图 / 编辑视图」双层结构：
    // 列表页选中只定位操作目标，点「新建」或「编辑所选」才转入编辑页；
    // 编辑页右上「保存 / 取消编辑」决定是否写回草稿，再返回列表页。
    private enum ViewMode { List, ConditionEdit, AppEdit, SvcEdit, ActionEdit }
    private enum ConditionEditKind { None, NewLeaf, NewGroup, EditLeaf, EditGroup }

    private ViewMode _viewMode = ViewMode.List;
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
            ExpCondAdvancedDevice.IsExpanded = true;
            ExpCondAdvancedAttr.IsExpanded = true;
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
        // 测试钩子：HL_UI_TOAST=文案 让截图验收可直接查看底部 Toast 外观（生产不设变量，行为不变）。
        var toast = Environment.GetEnvironmentVariable("HL_UI_TOAST");
        if (!string.IsNullOrWhiteSpace(toast))
        {
            ShowToast(toast, ToastKind.Error);
            if (_toastTimer is not null) _toastTimer.Interval = TimeSpan.FromSeconds(60);
        }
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

    /// <summary>在导航菜单中按 Tag 查找页签（保留递归，兼容后续分组扩展）。</summary>
    private NavigationViewItem? FindNavTag(string tag)
    {
        static NavigationViewItem? Walk(IEnumerable<object> items, string target)
        {
            foreach (var o in items)
            {
                if (o is not NavigationViewItem nvi) continue;
                if (nvi.Tag is string t && t == target) return nvi;
                var found = Walk(nvi.MenuItems, target);
                if (found is not null) return found;
            }
            return null;
        }
        return Walk(EditorNav.MenuItems, tag);
    }

    /// <summary>垂直选项卡切换：仅显示对应内容面板。</summary>
    private void EditorNav_SelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItem is NavigationViewItem item && item.Tag is string tag)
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
        _currentTab = tag;
        PanelConditions.Visibility = tag == "conditions" ? Visibility.Visible : Visibility.Collapsed;
        PanelApps.Visibility = tag == "apps" ? Visibility.Visible : Visibility.Collapsed;
        PanelServices.Visibility = tag == "services" ? Visibility.Visible : Visibility.Collapsed;
        PanelExecution.Visibility = tag == "execution" ? Visibility.Visible : Visibility.Collapsed;
        PanelActions.Visibility = tag == "actions" ? Visibility.Visible : Visibility.Collapsed;
        if (tag == "actions")
        {
            EnsureRuleListForChainAsync();
            EnsureServiceCatalogAsync();
        }
        // 停止策略已并入「程序控制」分页（PanelApps 内的卡片），不再有独立 disconnect 分页
        // 首次进入服务分页时加载系统服务目录（后台线程，不阻塞界面）
        if (tag == "services") EnsureServiceCatalogAsync();
        // 切换选项卡时回到内容顶部，避免沿用上一个选项卡的滚动偏移
        EditorScroll?.ChangeView(null, 0, null, disableAnimation: true);
    }

    // ================================================================ 列表视图 ↔ 编辑视图

    /// <summary>进入指定分页的编辑视图：隐藏列表视图，显示编辑视图并回到顶部。</summary>
    private void EnterView(Grid listView, Grid editView, ViewMode mode)
    {
        listView.Visibility = Visibility.Collapsed;
        editView.Visibility = Visibility.Visible;
        _viewMode = mode;
        EditorScroll?.ChangeView(null, 0, null, disableAnimation: true);
    }

    /// <summary>返回当前分页的列表视图，并复位编辑态。</summary>
    private void ExitEditView()
    {
        _condEditKind = ConditionEditKind.None;
        _condEditTarget = null;
        _condEditGroup = null;
        _condEditInExclusion = false;
        CondListView.Visibility = Visibility.Visible;
        CondEditView.Visibility = Visibility.Collapsed;
        AppListView.Visibility = Visibility.Visible;
        AppEditView.Visibility = Visibility.Collapsed;
        SvcListView.Visibility = Visibility.Visible;
        SvcEditView.Visibility = Visibility.Collapsed;
        ActionListView.Visibility = Visibility.Visible;
        ActionEditView.Visibility = Visibility.Collapsed;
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
        CmbExecDays.SelectedIndex = ex.DaysMask switch
        {
            0x1F => 1,   // 工作日
            0x60 => 2,   // 周末
            _ => 0,      // 每天
        };
        UpdateExecEnabled();
    }

    private void UpdateExecEnabled()
    {
        bool on = ChkExecTimeWindow.IsChecked == true;
        TxtExecTimeStart.IsEnabled = on;
        TxtExecTimeEnd.IsEnabled = on;
        CmbExecDays.IsEnabled = on;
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
        // 设备列表：类型 + 名称（别名优先）+ 分组标签 + Id；末尾追加分组项（group:名称），
        // 让一条条件即可引用整组设备。IsEditable 允许手输未连接设备的 Id。
        var metas = _deviceMetas;
        // DeviceId → 元数据字典：一次构建，避免每台设备都线性扫一遍 metas
        var metaById = new Dictionary<string, DeviceMeta>();
        foreach (var m in metas) metaById[m.DeviceId] = m;
        var deviceLabels = _devices.Select(d =>
        {
            metaById.TryGetValue(d.Identity.Id, out var meta);
            // 名称回退链：别名 > FriendlyName > Description > 类型文案
            var name = meta is { Alias.Length: > 0 } m ? m.Alias
                : d.Identity.FriendlyName is { Length: > 0 } fn ? fn
                : d.Identity.Description is { Length: > 0 } desc ? desc
                : DeviceDisplay.TypeText(d.Identity.Type);
            var type = DeviceDisplay.TypeText(d.Identity.Type);
            var group = string.IsNullOrWhiteSpace(meta?.Group) ? "" : $" [{meta!.Group}]";
            return $"{name}{group} · {type} ({d.Identity.Id})";
        });
        var groupLabels = metas.Select(m => m.Group)
            .Where(g => !string.IsNullOrWhiteSpace(g))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .OrderBy(g => g, StringComparer.OrdinalIgnoreCase)
            .Select(g => $"分组：{g} (group:{g})");
        _deviceLabels = deviceLabels.Concat(groupLabels).ToList();
        CmbDevice.ItemsSource = _deviceLabels;

        // 属性匹配形态的下拉：一级/二级分类、名称/属性模式、属性键
        CmbCategory.ItemsSource = EnumText.CategoryValues.Select(EnumText.Category)
            .Prepend("任意分类").ToList();
        FillSubTypes(DeviceCategory.Unknown);
        CmbNameMode.ItemsSource = new[] { MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex }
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
            CmbDevice.Text = n.DeviceId;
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
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex,
        }, s.Process.Mode);
        if (CmbSourceProcessMode.SelectedIndex < 0) CmbSourceProcessMode.SelectedIndex = 0;
        CmbSourceProcessEvent.SelectedIndex = s.ProcessEvent == ProcessEventKind.NotRunning ? 1 : 0;
        TxtSourceWindowTitle.Text = s.WindowTitle.Pattern;
        CmbSourceWindowTitleMode.SelectedIndex = IndexOf(new[]
        {
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex,
        }, s.WindowTitle.Mode);
        if (CmbSourceWindowTitleMode.SelectedIndex < 0) CmbSourceWindowTitleMode.SelectedIndex = 0;
        TxtSourceWindowClass.Text = s.WindowClass.Pattern;
        CmbSourceWindowClassMode.SelectedIndex = IndexOf(new[]
        {
            MatchMode.Contains, MatchMode.Exact, MatchMode.Wildcard, MatchMode.Regex,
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
        TxtPropertyPattern.Text = n.Property.Pattern;
        TxtPropertyPattern.IsEnabled = n.PropertyKey.Length > 0;
        CmbPropertyMode.IsEnabled = n.PropertyKey.Length > 0;
        CmbPropertyMode.SelectedItem = EnumText.MatchModeText(n.Property.Mode);

        // 设备类型专有设置回填（索引与 SpecificCondition 一致）
        CmbSpecificKind.SelectedIndex = (int)n.Specific;
        CmbLinkState.SelectedIndex = n.LinkConnected != 0 ? 0 : 1;
        CmbWifiMode.SelectedIndex = (int)n.WifiMode;
        CmbSsidMode.SelectedIndex = n.Ssid.Mode switch
        {
            MatchMode.Exact => 0, MatchMode.Contains => 1,
            MatchMode.Wildcard => 2, MatchMode.Regex => 3, _ => 0,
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
    /// 高级设置与「基础设置」平级、位于独立分区；仅叶子条件可见，且按匹配方式互斥显示内容。
    /// 事件源形态两种高级设置都不显示（它没有设备启动策略/分类属性）。
    /// </summary>
    private void UpdateCondAdvancedVisibility(bool groupMode, bool attr, bool src = false)
    {
        if (ExpCondAdvancedDevice is null || ExpCondAdvancedAttr is null) return;
        ExpCondAdvancedDevice.Visibility = groupMode || attr || src ? Visibility.Collapsed : Visibility.Visible;
        ExpCondAdvancedAttr.Visibility = groupMode || !attr || src ? Visibility.Collapsed : Visibility.Visible;
    }

    /// <summary>一级分类变化：二级分类、属性键下拉、提示文案全部联动重建。</summary>
    private void CmbCategory_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 在解析期间触发，此时联动控件尚未创建
        if (_syncing || CmbSubType is null || CmbPropertyKey is null) return;
        var category = SelectedCategory();
        FillSubTypes(category);
        CmbPropertyKey.ItemsSource = PropertyKeyOptions(category).Select(k => k.Label).ToList();
        TxtPropertyPattern.IsEnabled = CmbPropertyMode.IsEnabled = false;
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

    /// <summary>属性键变化：选中「（不限属性）」时禁用属性值/模式输入。</summary>
    private void CmbPropertyKey_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        // XAML 里 SelectedIndex="0" 在解析期间触发，TxtPropertyPattern 尚未创建
        if (_syncing || TxtPropertyPattern is null || CmbPropertyMode is null) return;
        bool hasKey = SelectedPropertyKey().Length > 0;
        TxtPropertyPattern.IsEnabled = hasKey;
        CmbPropertyMode.IsEnabled = hasKey;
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
        DeviceCategory.Network => "提示：有线网卡可选「已连接/未连接」链路条件；无线网卡可选「连接到/断开指定或任意 SSID」。所有网络类型也支持「同类设备接入数量」。名称/SSID 支持包含、精确、通配符、正则四种模式。",
        DeviceCategory.Display => "提示：显示器以型号或设备 ID 匹配；下方「同类设备接入数量」可设置如「大于 1」（外接屏接入，按物理设备去重）。",
        DeviceCategory.Peripheral => "提示：鼠标/键盘/摄像头/麦克风以设备名或设备 ID 匹配；下方「接入数量」可限定同类外设接入台数（按物理设备去重）。",
        _ => "提示：选择一级分类后可选属性与专有设置随之变化；所有分类都支持「同类设备接入数量」（按物理设备去重），卷标/SSID 支持包含、精确、通配符、正则四种模式（默认不区分大小写）。",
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

    /// <summary>全部设备标签（名称 + 分组 + 类型 + Id），用于「包含」过滤。</summary>
    private List<string> _deviceLabels = [];

    /// <summary>按包含匹配过滤设备标签（大小写不敏感，命中名称/分组/类型/Id 任意片段）。</summary>
    private List<string> FilterDeviceLabels(string query)
    {
        var q = query.Trim();
        return q.Length == 0
            ? _deviceLabels
            : _deviceLabels.Where(l => l.Contains(q, StringComparison.OrdinalIgnoreCase)).ToList();
    }

    /// <summary>输入即刷新候选项：任意位置的包含匹配，不再限于开头。</summary>
    private void CmbDevice_TextChanged(AutoSuggestBox sender, AutoSuggestBoxTextChangedEventArgs args)
    {
        if (_syncing || args.Reason != AutoSuggestionBoxTextChangeReason.UserInput) return;
        sender.ItemsSource = FilterDeviceLabels(sender.Text);
        RefreshDevicePolicyPanel();
    }

    /// <summary>选中候选项：从「名称 [分组] · 类型 (Id)」中提取设备 Id 回填输入框。</summary>
    private void CmbDevice_SuggestionChosen(AutoSuggestBox sender, AutoSuggestBoxSuggestionChosenEventArgs args)
    {
        if (_syncing || args.SelectedItem is not string label) return;
        CmbDevice.Text = ParseDeviceId(label);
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

    /// <summary>把输入框内容解析为设备 Id：命中候选标签则取括号内 Id，否则按手输原始 Id。</summary>
    private string ParseDeviceInput(string text)
    {
        var trimmed = text.Trim();
        return _deviceLabels.Contains(trimmed, StringComparer.Ordinal)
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
            FillAppForm(_selectedApp);
            EnterView(AppListView, AppEditView, ViewMode.AppEdit);
            TxtAppName.Focus(FocusState.Programmatic);
            break;
        }
        case ServiceActionConfig svc:
        {
            int idx = _draft.Services.IndexOf(svc);
            if (idx < 0) return;
            _selectedSvc = svc;
            _svcListIndex = idx;
            FillSvcForm(_selectedSvc);
            EnterView(SvcListView, SvcEditView, ViewMode.SvcEdit);
            EnsureServiceCatalogAsync();
            TxtSvcName.Focus(FocusState.Programmatic);
            break;
        }
        case ActionStep step:
            EnterActionEdit(step);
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
            CmbCategory.SelectedIndex = 0;
            CmbSubType.SelectedIndex = 0;
            TxtNamePattern.Text = "";
            CmbNameMode.SelectedIndex = 0;
            CmbPropertyKey.SelectedIndex = 0;
            TxtPropertyPattern.Text = "";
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
                TxtPropertyPattern.Text.Trim());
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
                    2 => MatchMode.Wildcard, 3 => MatchMode.Regex, _ => MatchMode.Exact,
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

    /// <summary>按匹配模式下拉索引取值（0=包含 1=精确 2=通配 3=正则）。</summary>
    private static MatchMode ParseMatchModeByIndex(int idx) => idx switch
    {
        1 => MatchMode.Exact,
        2 => MatchMode.Wildcard,
        3 => MatchMode.Regex,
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
        case "app":
            _draft.Applications = ordered.Select(r => (ApplicationConfig)r.Model).ToList();
            break;
        case "svc":
            _draft.Services = ordered.Select(r => (ServiceActionConfig)r.Model).ToList();
            break;
        }
        _dragRows = null;
        _preDragOrder = null;
        RefreshKind(kind);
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
        _ when list == AppList => "app",
        _ when list == SvcList => "svc",
        _ when list == ActionList => "action",
        _ => "",
    };

    private ListView ListOf(string kind) => kind switch
    {
        "condition" => ConditionTree,
        "exclude" => ExclusionList,
        "app" => AppList,
        "svc" => SvcList,
        "action" => ActionList,
        _ => AppList,
    };

    private (Grid Bar, TextBlock Count) BarOf(string kind) => kind switch
    {
        "condition" => (CondSelectionBar, TxtCondSelCount),
        "exclude" => (ExclSelectionBar, TxtExclSelCount),
        "app" => (AppSelectionBar, TxtAppSelCount),
        "svc" => (SvcSelectionBar, TxtSvcSelCount),
        "action" => (ActionSelectionBar, TxtActionSelCount),
        _ => (AppSelectionBar, TxtAppSelCount),
    };

    private void RefreshKind(string kind)
    {
        switch (kind)
        {
        case "condition": LoadConditionRows(); break;
        case "exclude": LoadExclusions(); break;
        case "app": LoadAppList(selectFirst: false); break;
        case "svc": LoadSvcList(selectFirst: false); break;
        case "action": LoadActionList(); break;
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

    private void UpdateSelectionBars()
    {
        foreach (var kind in new[] { "condition", "exclude", "app", "svc", "action" })
        {
            var (bar, count) = BarOf(kind);
            if (bar is null || count is null) continue;
            int n = SelectedRows(kind).Count;
            bar.Visibility = n > 0 ? Visibility.Visible : Visibility.Collapsed;
            count.Text = L10n.Translate($"已选 {n} 项");
            // 同步为 Automation Name：纯 TextBlock 只有具备 Name 才会进 UIA 树（读屏器/验收脚本都依赖）
            Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(count, count.Text);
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
            FillMoveTargetItems(sub.Items, [row]);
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

    private void RowMenu_Delete_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
        DeleteRows(row.Kind, [row]);
        ShowToast("已删除该条目。", ToastKind.Info);
    }

    private void RowMenu_Disable_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
        SetRowsEnabled(row.Kind, [row], false);
    }

    private void RowMenu_Enable_Click(object sender, RoutedEventArgs e)
    {
        if (RowFromMenuSender(sender) is not { } row) return;
        SetRowsEnabled(row.Kind, [row], true);
    }

    private static void SetEnabled(EditorRow row, bool enabled)
    {
        switch (row.Model)
        {
        case ConditionNode n: n.Enabled = enabled; break;
        case ApplicationConfig a: a.Enabled = enabled; break;
        case ServiceActionConfig s: s.Enabled = enabled; break;
        case ActionStep st: st.Enabled = enabled; break;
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
            case ("app", ApplicationConfig a):
                _draft.Applications.Remove(a);
                break;
            case ("svc", ServiceActionConfig s):
                _draft.Services.Remove(s);
                break;
            case ("action", ActionStep st):
                _draft.ActionSteps.Remove(st);
                break;
            }
        }
        // 只在删掉的是「当前正在编辑的条目」或表单本来就是空的时候清空表单；
        // 否则删除另一条不应抹掉用户正在填写的新程序/服务草稿。
        if (kind == "app")
        {
            if (_selectedApp is null || list.Any(r => ReferenceEquals(r.Model, _selectedApp)) || IsAppFormEmpty())
                ClearAppForm();
            RefreshDiscCustomApp();
        }
        if (kind == "svc" &&
            (_selectedSvc is null || list.Any(r => ReferenceEquals(r.Model, _selectedSvc)) || IsSvcFormEmpty()))
            ClearSvcForm();
        RefreshKind(kind);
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

    private void BtnBatchDelete_Click(object sender, RoutedEventArgs e)
    {
        string kind = NormalizeKind((sender as FrameworkElement)?.Tag?.ToString() ?? "");
        var rows = SelectedRows(kind);
        if (rows.Count == 0) return;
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
        // 「断开时启动的程序」下拉按 Id 绑定（按名称匹配会撞重名程序）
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

    private void LoadAppList(bool selectFirst)
    {
        _syncing = true;
        AppList.ItemsSource = _draft.Applications.Select(a => new EditorRow
        {
            Kind = "app",
            Model = a,
            Text = AppLabel(a),
            Enabled = a.Enabled,
        }).ToList();
        _syncing = false;
        // 空态引导：无程序时显示提示，与触发条件页一致；选择由行内复选框承载，
        // SelectionMode=None 下 SelectedIndex 恒为 -1，不再做首行回填
        TxtNoApp.Visibility = _draft.Applications.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_draft.Applications.Count == 0)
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
        TxtAppFormTitle.Text = L10n.Translate(creating ? "新建程序" : "编辑程序");
        BtnAppSave.Content = L10n.Translate("保存");
        TxtAppFormHint.Text = L10n.Translate(
            _appFormDirty
            ? "有未保存的更改，点右上角保存"
            : creating ? "填写名称与程序路径后点右上角保存"
            : "修改后点右上角保存，或点「取消编辑」放弃本次改动")
;
        TxtAppFormHint.Foreground = Helpers.HlBrush.Get(
            _appFormDirty ? "HlWarningBrush" : "HlSecondaryTextBrush", this);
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
        UpdateAppDiscEnabled();
        _selectedApp = null;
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
        // 不能只凭 _appFormDirty 判定：删除列表行会重建表单与「断开时启动的程序」下拉，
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
        if (idx >= 0) _draft.Applications[idx] = app;
        else _draft.Applications.Add(app);
        _selectedApp = app;
        _appFormDirty = false;
        _appListIndex = idx >= 0 ? idx : _draft.Applications.Count - 1;
        LoadAppList(selectFirst: false);
        UpdateSelectionBars();
        UpdateAppFormHeader();
        RefreshDiscCustomApp();
        if (!silent) ShowAppResult($"已{(creating ? "创建" : "保存更改")}：{app.Name}", isError: false);
        return true;
    }

    private void ShowAppResult(string msg, bool isError) =>
        ShowToast(msg, isError ? ToastKind.Error : ToastKind.Info);

    /// <summary>列表页「新建程序」：清空表单并转入程序编辑视图，绝不自动往列表添加空白行。</summary>
    private void BtnAppAdd_Click(object sender, RoutedEventArgs e)
    {
        ClearRowSelection("app");
        UpdateSelectionBars();
        ClearAppForm();
        EnterView(AppListView, AppEditView, ViewMode.AppEdit);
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
        FillAppForm(_selectedApp);
        EnterView(AppListView, AppEditView, ViewMode.AppEdit);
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
        foreach (var app in importResult.apps) _draft.Applications.Add(app);
        int imported = importResult.apps.Count;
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

    private async void BtnAppRestore_Click(object sender, RoutedEventArgs e)
    {
        if (SelectedRows("app").FirstOrDefault()?.Model is not ApplicationConfig app)
        {
            ShowAppResult("请先在列表选中一个程序。", isError: true);
            return;
        }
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

    private void LoadSvcList(bool selectFirst)
    {
        _syncing = true;
        SvcList.ItemsSource = _draft.Services.Select(s => new EditorRow
        {
            Kind = "svc",
            Model = s,
            Text = SvcLabel(s),
            Enabled = s.Enabled,
        }).ToList();
        _syncing = false;
        TxtNoSvc.Visibility = _draft.Services.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        if (_draft.Services.Count == 0)
        {
            ClearSvcForm();
        }
        UpdateSelectionBars();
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
        _svcListIndex = SvcList.SelectedIndex;
        if (!_syncing) UpdateSelectionBars();
    }

    /// <summary>按「新建 / 编辑」与「有无未保存更改」刷新编辑页标题与提示。</summary>
    private void UpdateSvcFormHeader()
    {
        bool creating = _selectedSvc is null;
        TxtSvcFormTitle.Text = L10n.Translate(creating ? "新建服务动作" : "编辑服务动作");
        BtnSvcSave.Content = L10n.Translate("保存");
        TxtSvcFormHint.Text = L10n.Translate(
            _svcFormDirty
            ? "有未保存的更改，点右上角保存"
            : creating ? "选择服务与动作后点右上角保存"
            : "修改后点右上角保存，或点「取消编辑」放弃本次改动")
;
        TxtSvcFormHint.Foreground = Helpers.HlBrush.Get(
            _svcFormDirty ? "HlWarningBrush" : "HlSecondaryTextBrush", this);
    }

    private void FillSvcForm(ServiceActionConfig s)
    {
        _syncing = true;
        TxtSvcName.Text = s.Name;
        CmbSvcConnect.SelectedIndex = (int)s.ConnectAction;
        CmbSvcDisconnect.SelectedIndex = (int)s.DisconnectAction;
        ChkSvcAskUser.IsChecked = s.AskUser;
        _svcFormDirty = false;
        _syncing = false;
        UpdateSvcState(FindService(s.Name));
        UpdateSvcFormHeader();
    }

    private void ClearSvcForm()
    {
        _selectedSvc = null;
        _syncing = true;
        TxtSvcName.Text = "";
        CmbSvcConnect.SelectedIndex = 0;
        CmbSvcDisconnect.SelectedIndex = 0;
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
    private void SvcForm_Changed(object sender, SelectionChangedEventArgs e) => MarkSvcDirty();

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
        if (idx >= 0) _draft.Services[idx] = svc;
        else _draft.Services.Add(svc);
        _selectedSvc = svc;
        _svcFormDirty = false;
        _svcListIndex = idx >= 0 ? idx : _draft.Services.Count - 1;
        LoadSvcList(selectFirst: false);
        UpdateSelectionBars();
        UpdateSvcFormHeader();
        if (!silent) ShowToast($"已{(creating ? "创建" : "保存更改")}服务动作：{svc.Name}", ToastKind.Success);
        return true;
    }

    /// <summary>列表页「新建服务」：清空表单并转入服务编辑视图，绝不自动添加空白条目。</summary>
    private void BtnSvcAdd_Click(object sender, RoutedEventArgs e)
    {
        ClearRowSelection("svc");
        UpdateSelectionBars();
        ClearSvcForm();
        EnterView(SvcListView, SvcEditView, ViewMode.SvcEdit);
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
        FillSvcForm(_selectedSvc);
        EnterView(SvcListView, SvcEditView, ViewMode.SvcEdit);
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
        var action = EnumText.ParseDisconnect(CmbDiscAction.SelectedItem?.ToString() ?? "");
        bool isClose = action == DisconnectAction.CloseApplication;
        TxtDiscGrace.IsEnabled = isClose;
        ChkDiscForce.IsEnabled = isClose;
        bool isCustom = action == DisconnectAction.CustomAction;
        CmbDiscCustomApp.IsEnabled = isCustom;
        TxtDiscCustomDelay.IsEnabled = isCustom;
    }

    /// <summary>程序列表变化后同步「断开时启动的程序」下拉的数据源，并尽量保持当前选中。</summary>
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
        ex.DaysMask = CmbExecDays.SelectedIndex switch
        {
            1 => 0x1F,   // 工作日
            2 => 0x60,   // 周末
            _ => 0x7F,   // 每天
        };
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
        BtnDryRunDraft.IsEnabled = false;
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
            BtnDryRunDraft.IsEnabled = true;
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
        BtnSave.IsEnabled = false;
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
            BtnSave.IsEnabled = true;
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
            }
        }
        // 规则可以只控制服务/动作链而不启动程序：程序、服务动作、启用动作步骤至少有一个有效条目即可。
        var activeApps = _draft.Applications.Where(a => a.Enabled).ToList();
        var activeSvcs = _draft.Services.Where(s => s.Enabled &&
            (s.ConnectAction != ServiceActionKind.None || s.DisconnectAction != ServiceActionKind.None)).ToList();
        var activeSteps = _draft.ActionSteps.Where(s => s.Enabled).ToList();
        if (activeApps.Count == 0 && activeSvcs.Count == 0 && activeSteps.Count == 0)
        {
            msg = "请至少关联一个启用的程序、有效的服务动作或动作链步骤。";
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
    private void LoadActionList()
    {
        _syncing = true;
        ActionList.ItemsSource = _draft.ActionSteps.Select(s => new EditorRow
        {
            Kind = "action",
            Model = s,
            Text = ActionLabel(s),
            Enabled = s.Enabled,
        }).ToList();
        _syncing = false;
        TxtNoAction.Visibility = _draft.ActionSteps.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        UpdateSelectionBars();
    }

    private void ActionList_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!_syncing) UpdateSelectionBars();
    }

    private void CmbActionKind_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing || PanelActionWait is null) return;
        RefreshActionPanels();
        if (CmbActionKind.SelectedIndex == 3) EnsureRuleListForChainAsync();
        if (CmbActionKind.SelectedIndex == 2) EnsureServiceCatalogAsync();
    }

    private void RefreshActionPanels()
    {
        if (PanelActionWait is null) return;
        int idx = Math.Clamp(CmbActionKind.SelectedIndex, 0, 6);
        PanelActionWait.Visibility = idx == 0 ? Visibility.Visible : Visibility.Collapsed;
        PanelActionApp.Visibility = idx == 1 ? Visibility.Visible : Visibility.Collapsed;
        PanelActionSvc.Visibility = idx == 2 ? Visibility.Visible : Visibility.Collapsed;
        PanelActionRule.Visibility = idx == 3 ? Visibility.Visible : Visibility.Collapsed;
        PanelActionCmd.Visibility = idx == 4 ? Visibility.Visible : Visibility.Collapsed;
        PanelActionAudio.Visibility = (idx == 5 || idx == 6) ? Visibility.Visible : Visibility.Collapsed;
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

    private void EnterActionEdit(ActionStep? step)
    {
        _selectedAction = step;
        _actionListIndex = step is null ? -1 : _draft.ActionSteps.IndexOf(step);
        _syncing = true;
        if (step is null)
        {
            TxtActionFormTitle.Text = L10n.Translate("新建步骤");
            CmbActionKind.SelectedIndex = 0;
            ChkActionEnabled.IsChecked = true;
            TxtActionDelayMs.Text = "1000";
            // CmbActionApp 的数据源与默认选中（第一项）统一在方法末尾由 RefreshActionAppCombo 处理
            CmbActionSvc.Text = "";
            CmbActionSvcOp.SelectedIndex = 0;
            ChkActionSvcAsk.IsChecked = false;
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
        }
        else
        {
            TxtActionFormTitle.Text = L10n.Translate("编辑步骤");
            CmbActionKind.SelectedIndex = (int)step.Kind;   // 枚举顺序与下拉项一致：Wait/RunApplication/RunService/TriggerRule/RunCommand
            ChkActionEnabled.IsChecked = step.Enabled;
            TxtActionDelayMs.Text = step.DelayMs.ToString();
            // CmbActionApp 的数据源与默认选中（按 TargetApplicationId 回填）统一在方法末尾处理
            CmbActionSvc.Text = step.TargetServiceName;
            CmbActionSvcOp.SelectedIndex = step.ServiceStart ? 0 : 1;
            ChkActionSvcAsk.IsChecked = step.AskUser;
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
        }
        RefreshActionPanels();
        // 程序下拉必须在所有字段就绪后统一刷新并回填选中项：
        // 设 ItemsSource 会把 SelectedIndex 清成 -1，所以 SelectedIndex 只能在 RefreshActionAppCombo 内、
        // 设完 ItemsSource 之后再设（否则新建步骤默认无选中，保存时报「请选择要启动的程序。」）。
        var appIdx = step is null
            ? 0
            : _draft.Applications.FindIndex(a => a.Id == step.TargetApplicationId);
        RefreshActionAppCombo(appIdx >= 0 ? appIdx : 0);
        _syncing = false;
        TxtActionFormHint.Text = L10n.Translate(step is null ? "填写步骤参数后点右上角保存" : "修改后点右上角保存，或点「取消编辑」放弃本次改动");
        EnterView(ActionListView, ActionEditView, ViewMode.ActionEdit);
        if (CmbActionKind.SelectedIndex == 3) EnsureRuleListForChainAsync();
        if (CmbActionKind.SelectedIndex == 2) EnsureServiceCatalogAsync();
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

    private bool TryCommitActionForm(bool silent, out string error)
    {
        error = "";
        if (_selectedAction is null) { /* 新建 */ }
        var kind = (ActionStepKind)Math.Clamp(CmbActionKind.SelectedIndex, 0, 4);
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
                step.AudioEndpointId = TxtActionAudioEndpoint.Text.Trim();
                step.AudioRender = ChkActionAudioRender.IsChecked == true;
                step.AudioMute = ChkActionAudioMute.IsChecked == true;
                step.AudioVolumePercent = int.TryParse(TxtActionAudioVolume.Text.Trim(), out var avp)
                    ? Math.Max(-1, Math.Min(100, avp)) : -1;
                step.TimeoutMs = cmdTimeoutMs;
                step.AskUser = ChkActionCmdAsk.IsChecked == true;
                break;
        }
        RecordUndoPoint();
        if (_selectedAction is not null && _draft.ActionSteps.Contains(_selectedAction))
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
    }

    private void BtnActionCancel_Click(object sender, RoutedEventArgs e)
    {
        _selectedAction = null;
        ExitEditView();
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
        // 保持勾选便于连续移动
        var rows = ActionList.ItemsSource as IEnumerable<EditorRow>;
        var target = rows?.FirstOrDefault(r => ReferenceEquals(r.Model, step));
        if (target is not null)
        {
            target.IsSelected = true;
            UpdateSelectionBars();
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
        if (BtnUndo is null || BtnRedo is null) return;
        BtnUndo.IsEnabled = _undoStack.Count > 0;
        BtnRedo.IsEnabled = _redoStack.Count > 0;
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

    private void BtnUndo_Click(object sender, RoutedEventArgs e) => DoUndo();

    private void BtnRedo_Click(object sender, RoutedEventArgs e) => DoRedo();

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
        _draft.Applications ??= new List<ApplicationConfig>();
        _draft.Services ??= new List<ServiceActionConfig>();
        _draft.ActionSteps ??= new List<ActionStep>();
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
}
