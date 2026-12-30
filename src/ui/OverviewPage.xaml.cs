using System.Collections.ObjectModel;
using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit;

/// <summary>
/// 总览页：仪表盘（关键指标 + 设备状态/最近事件，状态由服务层自动推送刷新）。
/// 数据变化由服务层的 StateChanged 驱动刷新；
/// 设备列表走 ListDiff 差分更新（新设备动态插入 / 断开设备动态移位，不重绘整表）。
/// </summary>
public sealed partial class OverviewPage : Page
{
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    /// <summary>设备状态列表数据源：常驻集合，配合 ListDiff 做差分更新。</summary>
    private readonly ObservableCollection<DeviceRowViewModel> _deviceRows = new();

    /// <summary>最近事件列表数据源：同为常驻集合，避免每帧推送整体重建。</summary>
    private readonly ObservableCollection<LogRowViewModel> _eventRows = new();

    /// <summary>规则实时状态列表数据源（只含执行中/失败的规则）。</summary>
    private readonly ObservableCollection<RuleActivityRowViewModel> _ruleActivityRows = new();
    // StateChanged 会连续触发多次后台 IPC；丢弃过期响应，避免旧快照覆盖新状态。
    private int _refreshVersion;

    /// <summary>
    /// 首页设备排序：已连接优先（固定主序），再按名称。
    /// 排序/分组属设备页的能力，首页保持简洁的一览视图。
    /// </summary>
    private static IReadOnlyList<DeviceInfo> SortDevices(IEnumerable<DeviceInfo> q) =>
        q.OrderByDescending(d => d.State == DeviceState.Connected)
         .ThenBy(d => d.Identity.FriendlyName is { Length: > 0 } n ? n : d.Identity.Description,
                 StringComparer.OrdinalIgnoreCase)
         .ToList();

    public OverviewPage()
    {
        InitializeComponent();
        DeviceList.ItemsSource = _deviceRows;
        EventList.ItemsSource = _eventRows;
        RuleActivityList.ItemsSource = _ruleActivityRows;
        Loaded += OnLoaded;
        Unloaded += OnUnloaded;
    }

    /// <summary>
    /// 刷新「规则实时状态」：状态缓存（_service.GetRuleStatus）来自 rule.get_list 的
    /// runtime 段与 rule.state_changed 推送。只保留需要用户关注的规则：
    /// 执行中（Executing / Delaying）/ 出错（Error）/ 上次动作失败，其余（Waiting/Active/Disabled）不显示。
    /// </summary>
    private void RefreshRuleActivity(IReadOnlyList<RuleConfig> rules)
    {
        var rows = BuildRuleActivityRows(rules);
        // 行少（只含需关注的规则）：直接比对键后原位更新或重建。
        var sameKeys = _ruleActivityRows.Count == rows.Count;
        if (sameKeys)
        {
            for (int i = 0; i < rows.Count; i++)
            {
                if (_ruleActivityRows[i].RuleId != rows[i].RuleId) { sameKeys = false; break; }
            }
        }
        if (sameKeys)
        {
            for (int i = 0; i < rows.Count; i++)
                _ruleActivityRows[i].Update(rows[i]);
        }
        else
        {
            _ruleActivityRows.Clear();
            foreach (var r in rows) _ruleActivityRows.Add(r);
        }
        PanelRuleActivity.Visibility = rows.Count == 0 ? Visibility.Collapsed : Visibility.Visible;
    }

    private List<RuleActivityRowViewModel> BuildRuleActivityRows(IReadOnlyList<RuleConfig> rules)
    {
        var rows = new List<RuleActivityRowViewModel>();
        foreach (var r in rules)
        {
            if (!r.Enabled) continue;
            var status = _service.GetRuleStatus(r.Id);
            var rt = r.Runtime;   // rule.get_list 的 runtime 段（失败原因来自这里）
            bool executing = status is RuleStatus.Executing or RuleStatus.Delaying;
            bool failed = status == RuleStatus.Error
                || (rt != null && rt.ExecuteCount > 0 && !rt.LastResultSuccess
                    && !string.IsNullOrEmpty(rt.LastResultMessage));
            if (!executing && !failed) continue;

            string detail = "";
            if (failed && rt != null)
            {
                detail = string.IsNullOrEmpty(rt.LastResultMessage)
                    ? L10n.T("上次执行失败", "上次执行失败")
                    : L10n.T("上次失败：", "上次失败：") + rt.LastResultMessage;
            }
            else if (rt != null && rt.ExecuteCount > 0)
            {
                detail = L10n.T("正在执行动作…", "正在执行动作…");
            }
            var name = string.IsNullOrEmpty(r.Name) ? r.Id : r.Name;
            rows.Add(new RuleActivityRowViewModel(r.Id, name, detail, status));
        }
        return rows;
    }

    private void OnLoaded(object sender, RoutedEventArgs e) => _service.StateChanged += Refresh;

    private void OnUnloaded(object sender, RoutedEventArgs e)
    {
        _service.StateChanged -= Refresh;
        Interlocked.Increment(ref _refreshVersion);
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        Refresh();
    }

    /// <summary>
    /// 刷新仪表盘；设备列表做差分更新，其余指标为轻量文本赋值。
    ///
    /// 这一页原先就带了 try/catch，所以 daemon 不回应时它表现为「状态栏写异常」而不是
    /// 崩溃 —— 但代价是 <c>GetDevices/GetRules/GetManagedProcessCount/GetRecentLogs</c>
    /// 四条同步 IPC 仍然压在 <b>UI 线程</b>上跑，每次超时都会让界面僵 5 秒。
    /// 现在取数全部下沉到后台线程，UI 线程只做控件赋值。
    /// </summary>
    private void Refresh()
    {
        var version = Interlocked.Increment(ref _refreshVersion);
        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => (
                Devices: _service.GetDevices().ToList(),
                Rules: _service.GetRules().ToList(),
                Apps: _service.GetManagedProcessCount(),
                Logs: _service.GetRecentLogs(4).ToList(),
                Paused: _service.MonitoringPaused,
                Connected: _service.DaemonConnected,
                // 设备页「隐藏分类」同样作用于概览页：隐藏的分类不再计入「已连接设备」
                // 也不出现在首页设备列表中（口径与设备页一致）。
                HiddenTypes: _service.GetSettings().HiddenDeviceTypes,
                Error: LauncherServiceProvider.Ipc?.LastError ?? ""
            ),
            data =>
            {
                if (version != Volatile.Read(ref _refreshVersion)) return;
                var hiddenTypes = new HashSet<string>(data.HiddenTypes, StringComparer.Ordinal);
                bool Hidden(DeviceInfo d) => hiddenTypes.Contains(d.Identity.Type.ToString());

                // 与下方设备列表、IPC connected_count 同口径：排除已忽略设备，
                // 否则忽略一台设备后卡片数字不变、列表里却消失了。
                TxtDevices.Text = data.Devices.Count(d =>
                    d.State == DeviceState.Connected && !d.Ignored && !Hidden(d)).ToString();
                TxtRules.Text = data.Rules.Count(r => r.Enabled).ToString();
                TxtApps.Text = data.Apps.ToString();

                // 监控状态与后台服务合并为同一张卡片：连接状态优先，异常时必须可见。
                var stateBrush = !data.Connected
                    ? Helpers.HlBrush.Get("HlErrorBrush", this)
                    : data.Paused
                        ? Helpers.HlBrush.Get("HlWarningBrush", this)
                        : Helpers.HlBrush.Get("HlSuccessBrush", this);
                TxtMonitorCard.Text = L10n.Translate(!data.Connected ? "未连接" : data.Paused ? "已暂停" : "正常");
                TxtMonitorCard.Foreground = stateBrush;
                StatusDot.Fill = stateBrush;
                TxtDaemonStatus.Text = data.Connected
                    ? L10n.Translate("后台服务已连接")
                    : string.IsNullOrWhiteSpace(data.Error)
                        ? L10n.Translate("后台服务未连接")
                        : L10n.Translate("连接异常：") + data.Error;
                BtnToggleMonitor.IsEnabled = data.Connected;
                BtnToggleMonitor.Content = L10n.Translate(data.Paused ? "恢复监控" : "暂停监控");

                // 只显示未忽略且未被隐藏分类过滤的设备（首页只做一览，排序与分组在设备页）。
                // 不做 Take(8) 截断：截断会「静默丢掉设备」，用户以为只连了 8 台。
                // 表格高度由 XAML 的 ScrollViewer MaxHeight 约束，超出部分滚动查看。
                var query = SortDevices(data.Devices.Where(d => !d.Ignored && !Hidden(d)));

                var rows = query
                    .Select(d => new DeviceRowViewModel(d))
                    .ToList();
                // 差分更新：新扫描到的设备动态插入、断开设备按排序移到底部，
                // 已有行容器复用，不重绘整个列表。
                ListDiff.Apply(_deviceRows, rows,
                               vm => vm.Device.Identity.Id,
                               (dst, src) => dst.Update(src.Device));
                TxtNoDevice.Visibility = rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

                var logs = data.Logs
                    .Select(l => new LogRowViewModel(l))
                    .ToList();
                // 事件列表同样改差分：原来每帧推送都整体换 ItemsSource，
                // 四行事件反复销毁重建，滚动与悬停态全丢。
                // 键用「时间+内容」，因为日志没有稳定 Id。
                Helpers.ListDiff.Apply(
                    _eventRows, logs,
                    vm => vm.DiffKey,
                    (dst, src) => { /* LogRowViewModel 字段只读，内容一致即无需搬运 */ });
                TxtNoEvent.Visibility = logs.Count == 0 ? Visibility.Visible : Visibility.Collapsed;

                // ---- 规则实时状态（审计 1.15「正在执行的动作 / 失败原因直达」）----
                // 只展示「正在执行」或「上次结果失败」的规则；全绿时隐藏整块不占版面。
                RefreshRuleActivity(data.Rules);
            },
            ex =>
            {
                if (version != Volatile.Read(ref _refreshVersion)) return;
                // 取数失败时页面仍可显示原因，不静默、不上抛
                TxtMonitorCard.Text = L10n.Translate("连接异常");
                TxtMonitorCard.Foreground = Helpers.HlBrush.Get("HlErrorBrush", this);
                TxtDaemonStatus.Text = L10n.Translate("连接异常：" + ex.Message);
                StatusDot.Fill = Helpers.HlBrush.Get("HlErrorBrush", this);
                BtnToggleMonitor.IsEnabled = false;
            });
    }

    /// <summary>概览页「查看全部」快捷入口：跳转到设备页（沿用 MainWindow.NavigateTo）。</summary>
    private void BtnAllDevices_Click(object sender, RoutedEventArgs e) => MainWindow.Instance?.NavigateTo("DevicePage");

    /// <summary>概览页「规则实时状态」的「查看全部」快捷入口：跳转到规则页。</summary>
    private void BtnAllRules_Click(object sender, RoutedEventArgs e) => MainWindow.Instance?.NavigateTo("RulePage");

    /// <summary>概览页「查看全部」快捷入口：跳转到日志页。</summary>
    private void BtnAllEvents_Click(object sender, RoutedEventArgs e) => MainWindow.Instance?.NavigateTo("LogPage");

    /// <summary>暂停/恢复后台监控：与托盘菜单「暂停监控」同一状态（IPC monitor.pause/resume）。</summary>
    private void BtnToggleMonitor_Click(object sender, RoutedEventArgs e)
    {
        var targetPaused = !_service.MonitoringPaused;
        BtnToggleMonitor.IsEnabled = false;
        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.SetMonitoringPaused(targetPaused),
            () => Refresh(),
            ex =>
            {
                BtnToggleMonitor.IsEnabled = true;
                TxtDaemonStatus.Text = L10n.Translate("切换监控状态失败：" + ex.Message);
            });
    }
}
