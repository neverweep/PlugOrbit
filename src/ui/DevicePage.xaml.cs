using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Collections.ObjectModel;

namespace PlugOrbit;

/// <summary>
/// 设备页：设备卡片列表（名称/类型/详情/状态点），
/// 支持按类型筛选、显示已忽略设备、手动扫描；
/// 每行最左多选框 → 顶部批量操作栏（批量建规则 / 忽略 / 分组）；
/// 「…」菜单提供单设备建规则与忽略切换。
///
/// 更新策略：daemon 推送的单条设备变化走 <see cref="ILauncherService.DeviceChanged"/>，
/// 只对目标设备做原位更新 / 单条插入 / 单条移除（必要时按排序移位），
/// 不再因每帧推送跑整表刷新；筛选、排序、重新扫描等才走全量 Refresh。
/// </summary>
public sealed partial class DevicePage : Page
{
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    /// <summary>设备列表数据源：常驻集合，配合增量更新（不整体重建 ItemsSource）。</summary>
    private readonly ObservableCollection<DeviceCardViewModel> _rows = new();

    /// <summary>当前完整设备快照（含被筛选隐藏的设备），供增量事件判断归属与重排。</summary>
    private Dictionary<string, DeviceInfo> _devicesById = new(StringComparer.Ordinal);

    /// <summary>跨刷新保持的勾选设备 Id 集合（行更新时据此回填勾选态）。</summary>
    private readonly HashSet<string> _selectedIds = new();

    /// <summary>设备别名/分组缓存；刷新时从服务层重读，保证与 daemon 配置一致。</summary>
    private IReadOnlyList<DeviceMeta> _metas = Array.Empty<DeviceMeta>();

    /// <summary>DeviceId → 元数据索引（随 _metas 一并重建），排序/筛选/建行一律 O(1) 查表。</summary>
    private Dictionary<string, DeviceMeta> _metaById = new();

    /// <summary>把元数据列表重建成字典索引（同 Id 后者覆盖，与 FirstOrDefault 语义一致）。</summary>
    private static Dictionary<string, DeviceMeta> BuildMetaIndex(IReadOnlyList<DeviceMeta> metas)
    {
        var index = new Dictionary<string, DeviceMeta>(metas.Count, StringComparer.Ordinal);
        foreach (var m in metas) index[m.DeviceId] = m;
        return index;
    }

    private bool _syncingGroups;
    private string _groupOptionsKey = "";

    /// <summary>空列表时的默认提示（读取失败会临时改为错误文案，成功后需恢复）。</summary>
    private const string NoDeviceText = "没有匹配当前筛选条件的设备。";

    /// <summary>上次观察到的连接状态：仅在连接/断开切换时走全量刷新。</summary>
    private bool? _lastConnected;

    public DevicePage()
    {
        InitializeComponent();
        DeviceCards.ItemsSource = _rows;
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
        // 排序下拉与表头点击共用同一份状态（互通，互相回显）
        CmbSortBy.SelectionChanged += CmbSortBy_SelectionChanged;
        BtnSortName.Click += (s, e) => SortByColumn("name");
        BtnSortState.Click += (s, e) => SortByColumn("state");
    }

    // ================================================================ 排序

    /// <summary>当前排序键：state（连接状态）/ name / type / group。默认按连接状态。</summary>
    private string _sortBy = "state";

    /// <summary>当前排序方向：true=升序。连接状态列恒为「已连接优先」，不受此值影响。</summary>
    private bool _sortAscending = true;

    /// <summary>防止「下拉回显」与「SelectionChanged」互相递归触发。</summary>
    private bool _sortUiSyncing;

    /// <summary>点击表头：同列反向，换列则切到该列并恢复升序。</summary>
    private void SortByColumn(string column)
    {
        if (_sortBy == column) _sortAscending = !_sortAscending;
        else
        {
            _sortBy = column;
            _sortAscending = true;
        }
        SyncSortUi();
        Refresh();
    }

    private void CmbSortBy_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_sortUiSyncing) return;
        _sortBy = (CmbSortBy.SelectedItem as ComboBoxItem)?.Tag as string ?? "state";
        // 下拉只选列，方向沿用当前值；切列时恢复升序更符合直觉
        _sortAscending = true;
        Refresh();
    }

    /// <summary>把当前排序状态回显到下拉（表头点击后下拉不能与列表显示不一致）。</summary>
    private void SyncSortUi()
    {
        _sortUiSyncing = true;
        try
        {
            var item = CmbSortBy.Items.OfType<ComboBoxItem>()
                .FirstOrDefault(i => (i.Tag as string) == _sortBy);
            if (item is not null) CmbSortBy.SelectedItem = item;
        }
        finally
        {
            _sortUiSyncing = false;
        }
    }

    /// <summary>
    /// 应用排序。「已连接优先」是固定主序（无论选哪列，断开设备都不插到在线设备之间），
    /// 用户选定的列作为次关键字；除连接状态外，次关键字可升/降序。
    /// </summary>
    private IEnumerable<DeviceInfo> ApplySort(IEnumerable<DeviceInfo> q)
    {
        // 与 CompareDevices 保持同一口径：空别名必须回退到友好名/描述，
        // 否则全量排序与单条增量插入的位置不一致，列表会跳动。
        string Alias(DeviceInfo d) =>
            (_metaById.TryGetValue(d.Identity.Id, out var m) && m.Alias.Length > 0 ? m.Alias : null)
            ?? (d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description);

        string GroupOf(DeviceInfo d) =>
            _metaById.TryGetValue(d.Identity.Id, out var m) ? (m.Group ?? "") : "";

        var primary = q.OrderByDescending(d => d.State == DeviceState.Connected);
        return _sortBy switch
        {
            "name" => _sortAscending
                ? primary.ThenBy(Alias, StringComparer.OrdinalIgnoreCase)
                : primary.ThenByDescending(Alias, StringComparer.OrdinalIgnoreCase),
            "type" => _sortAscending
                ? primary.ThenBy(d => d.Identity.Type).ThenBy(Alias, StringComparer.OrdinalIgnoreCase)
                : primary.ThenByDescending(d => d.Identity.Type).ThenBy(Alias, StringComparer.OrdinalIgnoreCase),
            "group" => _sortAscending
                ? primary.ThenBy(GroupOf, StringComparer.OrdinalIgnoreCase)
                         .ThenBy(Alias, StringComparer.OrdinalIgnoreCase)
                : primary.ThenByDescending(GroupOf, StringComparer.OrdinalIgnoreCase)
                         .ThenBy(Alias, StringComparer.OrdinalIgnoreCase),
            // 连接状态：主序已经是「已连接优先」，再用最后可见时间做稳定次序
            _ => primary.ThenByDescending(d => d.LastSeen),
        };
    }

    /// <summary>单条增量更新时判断两台设备的先后关系（与 ApplySort 的排序键完全一致）。</summary>
    private int CompareDevices(DeviceInfo a, DeviceInfo b)
    {
        bool ac = a.State == DeviceState.Connected;
        bool bc = b.State == DeviceState.Connected;
        if (ac != bc) return ac ? -1 : 1;

        string Alias(DeviceInfo d) =>
            (_metaById.TryGetValue(d.Identity.Id, out var m) && m.Alias.Length > 0 ? m.Alias : null)
            ?? (d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description);

        string GroupOf(DeviceInfo d) =>
            _metaById.TryGetValue(d.Identity.Id, out var m) ? (m.Group ?? "") : "";

        int Sign(int cmp) => _sortAscending ? cmp : -cmp;

        switch (_sortBy)
        {
            case "name":
                return Sign(string.Compare(Alias(a), Alias(b), StringComparison.OrdinalIgnoreCase));
            case "type":
            {
                int t = Sign(((int)a.Identity.Type).CompareTo((int)b.Identity.Type));
                if (t != 0) return t;
                return Sign(string.Compare(Alias(a), Alias(b), StringComparison.OrdinalIgnoreCase));
            }
            case "group":
            {
                int g = Sign(string.Compare(GroupOf(a), GroupOf(b), StringComparison.OrdinalIgnoreCase));
                if (g != 0) return g;
                return string.Compare(Alias(a), Alias(b), StringComparison.OrdinalIgnoreCase);
            }
            default:
                return b.LastSeen.CompareTo(a.LastSeen);
        }
    }

    // ================================================================ 生命周期与订阅

    private void OnLoaded(object sender, RoutedEventArgs e)
    {
        _service.DeviceChanged += OnDeviceChanged;
        _service.DevicesReset += Refresh;
        // StateChanged 仍会因日志/规则状态等高频触发：设备页只在连接状态变化时才全量刷新
        _service.StateChanged += OnServiceStateChanged;
    }

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _service.DeviceChanged -= OnDeviceChanged;
        _service.DevicesReset -= Refresh;
        _service.StateChanged -= OnServiceStateChanged;
    }

    private void OnServiceStateChanged()
    {
        var connected = _service.DaemonConnected;
        if (_lastConnected == connected) return;
        _lastConnected = connected;
        Refresh();
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        _lastConnected = _service.DaemonConnected;
        // 从规则编辑器返回时排序保持用户上次的选择；首次进入 SyncSortUi 回显默认值
        SyncSortUi();
        Refresh();
    }

    private async void BtnScan_Click(object sender, RoutedEventArgs e)
    {
        BtnScan.IsEnabled = false;
        try
        {
            await _service.RescanDevicesAsync();
        }
        catch (Exception ex)
        {
            ShowBatchStatus("重新扫描失败：" + ex.Message);
        }
        finally
        {
            BtnScan.IsEnabled = true;
        }
    }

    // ================================================================ 单设备菜单

    private void MenuCreateRule_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is not DeviceCardViewModel vm) return;
        // 预填条件：此设备已连接（可编辑），名称默认取设备友好名
        var draft = new RuleConfig { Name = vm.Name, Enabled = true };
        draft.Conditions.Children.Add(new ConditionNode { DeviceId = vm.Device.Identity.Id });
        // 编辑页保存时自行写回服务层，返回后 StateChanged 驱动刷新
        Frame.Navigate(typeof(RuleEditorPage), draft);
    }

    /// <summary>
    /// 基于当前设备「自动生成」规则：按设备二级分类填成属性匹配条件
    /// （名称精确 + 分类 + 已连接），比只填一个裸 deviceId 更可复用——
    /// 同类新设备插入时规则也能命中。用户进入编辑页仍可继续微调。
    /// </summary>
    private void MenuAutoCreateRule_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is not DeviceCardViewModel vm) return;
        var d = vm.Device;
        var type = d.Identity.Type;
        var name = d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description;

        var draft = new RuleConfig
        {
            Name = name.Length > 0 ? name + " 自动规则" : "新规则",
            Enabled = true,
        };
        var leaf = new ConditionNode
        {
            Category = DeviceDisplay.CategoryOf(type),
            Type = type,
            State = ConditionState.Connected,
            Name = new MatchPattern
            {
                Mode = MatchMode.Contains,
                // 名称可能带型号后缀，用包含比精确更稳
                Pattern = name,
            },
        };
        // 有专有条件的设备类型：自动预填最实用的专有设置，进入编辑页即可改连接/未连接、SSID、数量
        switch (type)
        {
        case DeviceType.WiredNetwork:
            leaf.Specific = SpecificCondition.NetworkLink;
            leaf.LinkConnected = 1;                       // 已连接（进入编辑页可改「未连接」）
            leaf.Name = new MatchPattern();               // 不限定网卡名，覆盖所有有线网卡
            break;
        case DeviceType.WirelessNetwork:
            leaf.Specific = SpecificCondition.WifiSsid;
            var curSsid = d.Attributes.TryGetValue("ssid", out var s) ? s.Trim() : "";
            if (curSsid.Length > 0)
            {
                leaf.WifiMode = WifiSsidCondition.ConnectedTo;
                leaf.Ssid = new MatchPattern(MatchMode.Exact, curSsid);
            }
            else
            {
                leaf.WifiMode = WifiSsidCondition.AnyConnected;
            }
            leaf.Name = new MatchPattern();
            break;
        case DeviceType.Display:
            leaf.Specific = SpecificCondition.DeviceCount;
            leaf.CountOp = CountCompare.GreaterOrEqual;
            leaf.CountValue = 1;
            leaf.Name = new MatchPattern();
            break;
        }
        draft.Conditions.Children.Add(leaf);

        // 存储类设备保留名称包含匹配：提醒用户可在此处填卷标/排除 DCIM
        if (DeviceDisplay.CategoryOf(type) == DeviceCategory.Storage)
        {
            draft.Conditions.Logic = LogicOp.And;
        }

        Frame.Navigate(typeof(RuleEditorPage), draft);
    }

    private async void MenuIgnoreToggle_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is not DeviceCardViewModel vm) return;
        var id = vm.Device.Identity.Id;
        var target = !vm.Ignored;
        // 同步 IPC 不能留在 UI 线程：daemon 忙时 5s 超时异常会从 async void 逸出，
        // 被全局拦截器吞掉后表现就是「点了没反应」。
        try
        {
            await Task.Run(() => _service.SetDeviceIgnored(id, target));
            await _service.RescanDevicesAsync();
        }
        catch (Exception ex)
        {
            ShowBatchStatus($"{(target ? "忽略" : "取消忽略")}失败：{ex.Message}");
        }
    }

    /// <summary>单设备别名与分组：分组下拉可编辑，允许直接输入新分组名。</summary>
    private async void MenuEditMeta_Click(object sender, RoutedEventArgs e)
    {
        if ((sender as FrameworkElement)?.Tag is not DeviceCardViewModel vm) return;
        var existing = _metaById.TryGetValue(vm.Id, out var foundMeta) ? foundMeta : null;
        var aliasBox = new TextBox
        {
            Header = L10n.Translate("别名"),
            Text = existing?.Alias ?? "",
            PlaceholderText = L10n.Translate("留空则使用设备原名称"),
        };
        PlugOrbit.Helpers.Localize.Apply(aliasBox, "Tip.Device.EditAlias",
            "列表里显示的名称；留空则使用设备原始名称");
        var groupBox = new ComboBox
        {
            Header = L10n.Translate("分组"),
            IsEditable = true,
            Text = existing?.Group ?? "",
            ItemsSource = ExistingGroups(),
            PlaceholderText = L10n.Translate("留空表示未分组"),
        };
        PlugOrbit.Helpers.Localize.Apply(groupBox, "Tip.Device.EditGroup",
            "把设备归入某个分组，便于筛选和用 group:分组名 作为规则条件；留空表示不分组");
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate($"设置别名与分组 · {vm.Name}"),
            Content = new StackPanel { Spacing = 12, Children = { aliasBox, groupBox } },
            PrimaryButtonText = L10n.Translate("保存"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Primary,
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;

        // device.set_meta 是同步 IPC：放后台线程，避免 daemon 忙时弹窗关闭后界面卡住。
        // device.set_meta 只写别名与分组：启动策略随自动化规则的条件保存，不是设备全局属性。
        string err;
        try
        {
            err = await Task.Run(() => _service.SetDeviceMeta(
                vm.Id, aliasBox.Text.Trim(), groupBox.Text.Trim()));
        }
        catch (Exception ex)
        {
            await new ContentDialog { XamlRoot = XamlRoot, Title = L10n.Translate("保存失败"), Content = ex.Message,
                                      CloseButtonText = L10n.Translate("关闭") }.ShowAsync();
            return;
        }
        if (!string.IsNullOrEmpty(err))
        {
            await new ContentDialog { XamlRoot = XamlRoot, Title = L10n.Translate("保存失败"), Content = err,
                                      CloseButtonText = L10n.Translate("关闭") }.ShowAsync();
            return;
        }
        // SetDeviceMeta 内部已触发 DevicesReset → Refresh() 重读元数据并刷新分组下拉
    }

    // ================================================================ 批量操作

    /// <summary>
    /// 显示操作反馈；空串隐藏。有勾选时写批量栏第二行（与批量按钮同框），
    /// 无勾选（BatchBar 折叠）时改写到常显的 TxtPageNotice，否则「重新扫描失败」
    /// 这类提示会被折叠的批量栏吞掉，用户只看到「点了没反应」。
    /// </summary>
    private void ShowBatchStatus(string msg)
    {
        if (TxtBatchStatus is null || TxtPageNotice is null) return;
        var visible = !string.IsNullOrEmpty(msg);
        var inBatchBar = _selectedIds.Count > 0;
        TxtBatchStatus.Text = inBatchBar ? msg : "";
        TxtBatchStatus.Visibility = visible && inBatchBar ? Visibility.Visible : Visibility.Collapsed;
        TxtPageNotice.Text = inBatchBar ? "" : msg;
        TxtPageNotice.Visibility = visible && !inBatchBar ? Visibility.Visible : Visibility.Collapsed;
    }

    private void BatchCreateRule_Click(object sender, RoutedEventArgs e)
    {
        // 直接使用已加载的行数据（行 VM 持有设备快照），避免在 UI 线程再打一轮阻塞 IPC
        var devices = _rows.Where(r => _selectedIds.Contains(r.Id))
            .Select(r => r.Device).ToList();
        if (devices.Count == 0)
        {
            ShowBatchStatus("勾选的设备已不在列表中，请重新勾选。");
            return;
        }

        // 一条规则覆盖全部选中设备：OR 组（任意一台在指定状态即满足）
        var draft = new RuleConfig
        {
            Name = devices[0].Identity.FriendlyName is { Length: > 0 } n0
                ? n0 + (devices.Count > 1 ? $" 等 {devices.Count} 台设备" : "")
                : "新规则",
            Enabled = true,
        };
        draft.Conditions.Logic = LogicOp.Or;
        foreach (var d in devices)
        {
            draft.Conditions.Children.Add(new ConditionNode { DeviceId = d.Identity.Id });
        }

        // 编辑页保存时自行写回服务层；清选择在导航返回后由刷新完成
        _selectedIds.Clear();
        Frame.Navigate(typeof(RuleEditorPage), draft);
    }

    /// <summary>逐台执行忽略/取消忽略：单台失败不中断整批，最终汇总反馈到工具条。</summary>
    private async void BatchSetIgnored(bool ignored, string verb)
    {
        var ids = _selectedIds.ToList();
        if (ids.Count == 0) return;
        // 每台的 device.set_ignored 都是同步 IPC：放后台线程跑，UI 线程只负责汇总显示。
        var (okCount, failures) = await Task.Run(() =>
        {
            int ok = 0;
            var fails = new List<string>();
            foreach (var id in ids)
            {
                try
                {
                    _service.SetDeviceIgnored(id, ignored);
                    ok++;
                }
                catch (Exception ex)
                {
                    fails.Add($"{id}: {ex.Message}");
                }
            }
            try
            {
                _service.RescanDevicesAsync().GetAwaiter().GetResult();
            }
            catch (Exception ex)
            {
                fails.Add("重扫设备失败: " + ex.Message);
            }
            return (ok, fails);
        });

        _selectedIds.Clear();
        ShowBatchStatus(failures.Count > 0
            ? $"{verb} {okCount} 台成功，{failures.Count} 台失败：{string.Join("；", failures.Take(3))}"
                + (failures.Count > 3 ? " 等" : "")
            : okCount > 0 ? $"已{verb} {okCount} 台设备。" : "");
        Refresh();
    }

    private void BatchIgnore_Click(object sender, RoutedEventArgs e) => BatchSetIgnored(true, "忽略");

    private void BatchUnignore_Click(object sender, RoutedEventArgs e) => BatchSetIgnored(false, "取消忽略");

    /// <summary>批量把勾选设备移到同一分组；已有别名保持不变。</summary>
    private async void BatchSetGroup_Click(object sender, RoutedEventArgs e)
    {
        if (_selectedIds.Count == 0) return;
        var groupBox = new ComboBox
        {
            Header = L10n.Translate("分组"),
            IsEditable = true,
            ItemsSource = ExistingGroups(),
            PlaceholderText = L10n.Translate("留空表示未分组"),
        };
        PlugOrbit.Helpers.Localize.Apply(groupBox, "Tip.Device.BatchGroupDialog",
            "选中的设备会统一移到这个分组；留空表示取消分组");
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate($"把已选 {_selectedIds.Count} 台设备移到分组"),
            Content = groupBox,
            PrimaryButtonText = L10n.Translate("移动"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Primary,
        };
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
        var group = groupBox.Text.Trim();
        // 逐台的 device.set_meta 也是同步 IPC → 整批放后台线程，不阻塞 UI。
        // 结果都在后台算好再返回，避免跨线程共享 List/计数器。
        var ids = _selectedIds.ToList();
        var metaIndex = _metaById;   // 捕获快照，避免后台线程读 UI 字段
        (int okCount, List<string> failures) result;
        try
        {
            result = await Task.Run(() =>
            {
                int ok = 0;
                var fails = new List<string>();
                foreach (var id in ids)
                {
                    var meta = metaIndex.TryGetValue(id, out var found) ? found : null;
                    var alias = meta?.Alias ?? "";
                    // 只改别名与分组；启动策略不在这里，随自动化规则的条件保存。
                    var err = _service.SetDeviceMeta(id, alias, group);
                    if (err.Length > 0) fails.Add($"{id}: {err}");
                    else ok++;
                }
                return (ok, fails);
            });
        }
        catch (Exception ex)
        {
            ShowBatchStatus("移动分组失败：" + ex.Message);
            return;
        }
        var (okCount, failures) = result;
        _selectedIds.Clear();
        ShowBatchStatus(failures.Count > 0
            ? $"移动 {okCount} 台成功，{failures.Count} 台失败：{string.Join("；", failures.Take(3))}"
                + (failures.Count > 3 ? " 等" : "")
            : $"已把 {okCount} 台设备移到分组「{group}」。");
        Refresh();
    }

    private void BatchClear_Click(object sender, RoutedEventArgs e)
    {
        _selectedIds.Clear();
        Refresh();
    }

    // ================================================================ 筛选

    private void CmbFilter_SelectionChanged(object sender, SelectionChangedEventArgs e) => Refresh();

    private void Filter_Changed(object sender, RoutedEventArgs e)
    {
        if (!_syncingGroups) Refresh();
    }

    /// <summary>分组下拉的可选项：所有已登记分组，按名称排序。</summary>
    private IReadOnlyList<string> ExistingGroups() =>
        _metas.Select(m => m.Group)
              .Where(g => !string.IsNullOrWhiteSpace(g))
              .Distinct(StringComparer.OrdinalIgnoreCase)
              .OrderBy(g => g, StringComparer.OrdinalIgnoreCase)
              .ToList();

    private void Search_Changed(object sender, TextChangedEventArgs e) => Refresh();

    /// <summary>勾选/取消勾选某设备：更新选择集并同步批量操作栏。</summary>
    private void Select_Changed(object sender, RoutedEventArgs e)
    {
        if (sender is CheckBox cb && cb.Tag is DeviceCardViewModel vm)
        {
            if (cb.IsChecked == true) _selectedIds.Add(vm.Id);
            else _selectedIds.Remove(vm.Id);
        }
        UpdateBatchBar();
    }

    /// <summary>批量操作栏仅在勾选数 > 0 时显示，文案带当前数量。</summary>
    private void UpdateBatchBar()
    {
        // 解析阶段可能提前走到（见 Refresh 里的时序说明）
        if (BatchBar is null || TxtBatchCount is null) return;

        var count = _selectedIds.Count;
        BatchBar.Visibility = count > 0 ? Visibility.Visible : Visibility.Collapsed;
        TxtBatchCount.Text = L10n.Translate($"已选 {count} 台设备");
        // 一旦重新勾选，之前留在页面上的旧反馈（如「已忽略 2 台」）就过期了，
        // 收起常显提示，避免与批量栏里的新状态重复显示。
        if (count > 0 && TxtPageNotice is not null)
        {
            TxtPageNotice.Text = "";
            TxtPageNotice.Visibility = Visibility.Collapsed;
        }
    }

    /// <summary>当前筛选条件是否接受该设备（与 Refresh 的过滤逻辑保持一致）。</summary>
    private bool MatchesFilters(DeviceInfo d, DeviceMeta? meta)
    {
        var filter = (CmbFilter?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var stateFilter = (CmbState?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var groupFilter = (CmbGroup?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var showIgnored = ChkShowIgnored?.IsChecked == true;
        var keyword = TxtSearch?.Text?.Trim() ?? string.Empty;

        if (filter != "all" && Enum.TryParse<DeviceType>(filter, out var type) &&
            d.Identity.Type != type) return false;
        if (stateFilter == "connected" && d.State != DeviceState.Connected) return false;
        if (stateFilter == "disconnected" && d.State == DeviceState.Connected) return false;
        if (!showIgnored && d.Ignored) return false;
        if (groupFilter == "ungrouped" && !string.IsNullOrWhiteSpace(meta?.Group)) return false;
        if (groupFilter.StartsWith("group:", StringComparison.Ordinal) &&
            meta?.Group != groupFilter[6..]) return false;
        if (keyword.Length > 0)
        {
            var alias = meta?.Alias ?? "";
            bool hit = d.Identity.FriendlyName.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                       d.Identity.Description.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                       d.Identity.Id.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                       alias.Contains(keyword, StringComparison.OrdinalIgnoreCase);
            if (!hit) return false;
        }
        return true;
    }

    /// <summary>按当前排序找到新行应插入的位置。</summary>
    private int FindInsertIndex(DeviceCardViewModel vm)
    {
        for (int i = 0; i < _rows.Count; i++)
        {
            if (CompareDevices(vm.Device, _rows[i].Device) < 0) return i;
        }
        return _rows.Count;
    }

    /// <summary>
    /// 单条设备变化：只更新/插入/移除涉及的那一行；设备排序键变化时只移动该行。
    /// 由服务层封送到 UI 线程后调用。
    /// </summary>
    private void OnDeviceChanged(DeviceInfo d)
    {
        if (d is null) return;
        if (!DispatcherQueue.HasThreadAccess)
        {
            DispatcherQueue.TryEnqueue(() => OnDeviceChanged(d));
            return;
        }
        if (CmbFilter is null) return;   // 页面尚未完成解析

        var id = d.Identity.Id;
        _devicesById[id] = d;
        var meta = _metaById.TryGetValue(id, out var found) ? found : null;
        bool visible = MatchesFilters(d, meta);

        int idx = -1;
        for (int i = 0; i < _rows.Count; i++)
        {
            if (_rows[i].Id == id) { idx = i; break; }
        }

        if (visible)
        {
            if (idx >= 0)
            {
                var vm = _rows[idx];
                vm.Update(d, _selectedIds.Contains(id), meta);
                // 排序键（连接状态 / 名称 / 延迟可见时间等）变化时仅移动这一行
                bool outOfOrder =
                    (idx > 0 && CompareDevices(_rows[idx - 1].Device, vm.Device) > 0) ||
                    (idx < _rows.Count - 1 && CompareDevices(vm.Device, _rows[idx + 1].Device) > 0);
                if (outOfOrder)
                {
                    _rows.RemoveAt(idx);
                    _rows.Insert(FindInsertIndex(vm), vm);
                }
            }
            else
            {
                var vm = new DeviceCardViewModel(d, _selectedIds.Contains(id), meta);
                _rows.Insert(FindInsertIndex(vm), vm);
            }
        }
        else if (idx >= 0)
        {
            _rows.RemoveAt(idx);
        }

        var noDevice = L10n.Translate(NoDeviceText);
        if (TxtNoDevice.Text != noDevice) TxtNoDevice.Text = noDevice;
        TxtNoDevice.Visibility = _rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        UpdateBatchBar();
    }

    /// <summary>
    /// 全量刷新设备列表（进入页面 / 筛选排序变化 / 重新扫描 / 元数据或忽略标记变化 / 连接切换）。
    ///
    /// 阻塞取数全部下沉到后台线程，UI 线程只做控件赋值；随后用 ListDiff 做差分，
    /// 行容器尽量复用。daemon 周期推送不再触发这里（单条变化走 OnDeviceChanged）。
    /// </summary>
    private void Refresh()
    {
        // 第一步：在 UI 线程读筛选条件（读控件不能离开 UI 线程）。
        // 容忍控件为 null：XAML 解析阶段 SelectionChanged 就会触发。
        var filter = (CmbFilter?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var stateFilter = (CmbState?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var groupFilter = (CmbGroup?.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var showIgnored = ChkShowIgnored?.IsChecked == true;
        var keyword = TxtSearch?.Text?.Trim() ?? string.Empty;

        // 第二步：后台取数（可能阻塞/超时，都不影响 UI），第三步：回 UI 写控件
        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => (Metas: _service.GetDeviceMetas().ToList(), Devices: _service.GetDevices().ToList()),
            data =>
            {
                _metas = data.Metas;
                _metaById = BuildMetaIndex(data.Metas);
                _devicesById = data.Devices.ToDictionary(d => d.Identity.Id, StringComparer.Ordinal);
                ApplyGroupFilterItems();

                IEnumerable<DeviceInfo> q = data.Devices;
                if (filter != "all" && Enum.TryParse<DeviceType>(filter, out var type))
                {
                    q = q.Where(d => d.Identity.Type == type);
                }
                if (stateFilter == "connected")
                {
                    q = q.Where(d => d.State == DeviceState.Connected);
                }
                else if (stateFilter == "disconnected")
                {
                    q = q.Where(d => d.State != DeviceState.Connected);
                }
                if (!showIgnored)
                {
                    q = q.Where(d => !d.Ignored);
                }
                // 分组/别名筛选全部走 _metaById 字典 O(1) 查表
                if (groupFilter == "ungrouped")
                {
                    q = q.Where(d => !_metaById.TryGetValue(d.Identity.Id, out var m) ||
                                     string.IsNullOrWhiteSpace(m.Group));
                }
                else if (groupFilter.StartsWith("group:", StringComparison.Ordinal))
                {
                    var name = groupFilter[6..];
                    q = q.Where(d => _metaById.TryGetValue(d.Identity.Id, out var m) && m.Group == name);
                }
                if (keyword.Length > 0)
                {
                    q = q.Where(d =>
                        d.Identity.FriendlyName.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                        d.Identity.Description.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                        d.Identity.Id.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                        ((_metaById.TryGetValue(d.Identity.Id, out var m) ? m.Alias : null) ?? "")
                            .Contains(keyword, StringComparison.OrdinalIgnoreCase));
                }

                var rows = ApplySort(q)
                    .Select(d => new DeviceCardViewModel(
                        d, _selectedIds.Contains(d.Identity.Id),
                        _metaById.TryGetValue(d.Identity.Id, out var m) ? m : null))
                    .ToList();

                // 差分更新：新设备动态插入、断开设备按排序动态移到底部、
                // 消失的设备移除，其余行容器原样保留（不重绘整张列表）。
                ListDiff.Apply(_rows, rows, vm => vm.Id,
                               (dst, src) => dst.Update(src.Device, src.IsSelected, src.Meta));
                TxtNoDevice.Text = L10n.Translate(NoDeviceText);
                TxtNoDevice.Visibility = rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
                UpdateBatchBar();
            },
            // 取数失败：把原因写到列表区，不静默、不上抛
            ex =>
            {
                if (TxtNoDevice is null) return;   // 页面正在销毁
                TxtNoDevice.Visibility = Visibility.Visible;
                TxtNoDevice.Text = L10n.Translate("设备列表暂时无法读取：" + ex.Message);
            });
    }

    /// <summary>把分组下拉的可选项刷新到当前元数据（保留用户选择）。</summary>
    private void ApplyGroupFilterItems()
    {
        // XAML 解析阶段可能已经走到这里，控件尚未赋值
        if (CmbGroup is null) return;

        var groups = ExistingGroups();
        var key = string.Join("\u0001", groups);
        // 分组没变化时不动下拉项：每次全量刷新都 Clear/Add 会让正在展开的下拉闪断。
        if (key == _groupOptionsKey) return;
        _groupOptionsKey = key;

        var selectedTag = (CmbGroup.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        _syncingGroups = true;
        try
        {
            while (CmbGroup.Items.Count > 2) CmbGroup.Items.RemoveAt(CmbGroup.Items.Count - 1);
            foreach (var group in groups)
                CmbGroup.Items.Add(new ComboBoxItem { Content = group, Tag = "group:" + group });
            var target = CmbGroup.Items.OfType<ComboBoxItem>()
                .FirstOrDefault(i => (i.Tag as string) == selectedTag);
            CmbGroup.SelectedItem = target ?? CmbGroup.Items[0];
        }
        finally
        {
            _syncingGroups = false;
        }
    }
}
