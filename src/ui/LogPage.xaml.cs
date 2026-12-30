using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Animation;
using WinRT.Interop;

namespace PlugOrbit;

/// <summary>
/// 日志页：事件日志流 + 执行历史双视图。
/// 事件日志：等级筛选 + 关键字搜索 + 导出，数据由服务层 StateChanged 驱动刷新。
/// 执行历史：成败筛选 + 关键字搜索 + 导出（JSONL），进入页签时主动拉取（无推送）。
/// 列表走 ListDiff 差分更新。
/// </summary>
public sealed partial class LogPage : Page
{
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    /// <summary>
    /// 日志行集合：绑定一次，之后只做差增删改。
    /// 原来每次刷新都 new 一个 List 塞给 ItemsSource，等于把整张表连同滚动位置、
    /// 悬停态一起丢掉重建 —— 日志一直在写，表就一直重建。
    /// </summary>
    private readonly System.Collections.ObjectModel.ObservableCollection<LogRowViewModel> _rows = new();

    /// <summary>执行历史行集合（与日志行同模式：绑定一次，差分更新）。</summary>
    private readonly System.Collections.ObjectModel.ObservableCollection<HistoryRowViewModel> _histRows = new();

    /// <summary>当前筛选后的日志（供导出使用，避免导出时再发一次 IPC）。</summary>
    private List<LogEntry> _filteredLogs = new();

    /// <summary>当前筛选后的执行历史（供导出使用）。</summary>
    private List<ExecutionHistoryEntry> _filteredHistory = new();

    private bool _ready;

    /// <summary>当前页签：false=事件日志（默认），true=执行历史。</summary>
    private bool _historyTab;

    /// <summary>右键快捷过滤：按设备名（空=不过滤）。</summary>
    private string _filterDevice = "";
    /// <summary>右键快捷过滤：按规则名（空=不过滤；两个页签共用，历史页签按规则名过滤）。</summary>
    private string _filterRule = "";

    // ---------------------------------------------------------------- 底部 Toast（与规则编辑器页同构）

    private enum ToastKind { Info, Success, Warning, Error }

    private Storyboard? _toastAnimation;
    private Microsoft.UI.Xaml.DispatcherTimer? _toastTimer;

    /// <summary>底部浮层提示：条数/匹配信息与操作反馈（导出、清空失败）统一入口，淡入后自动消失。</summary>
    private void ShowToast(string msg, ToastKind kind = ToastKind.Info)
    {
        if (string.IsNullOrWhiteSpace(msg)) return;
        // Toast 是动态弹出文本，不会经过 ApplyToPage 的可视化树翻译，必须在此按当前语言翻译
        // （Translate 幂等：已是英文/数字/用户数据时原样返回）。
        ToastText.Text = L10n.Translate(msg);
        ToastDot.Fill = HlBrush.Get(kind switch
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
            _toastTimer = new Microsoft.UI.Xaml.DispatcherTimer();
            _toastTimer.Tick += (_, _) =>
            {
                _toastTimer.Stop();
                ToastBorder.Visibility = Visibility.Collapsed;
            };
        }
        _toastTimer.Interval = TimeSpan.FromSeconds(kind == ToastKind.Error ? 5 : 3.5);
        _toastTimer.Start();
    }

    public LogPage()
    {
        InitializeComponent();
        LogList.ItemsSource = _rows;
        HistoryList.ItemsSource = _histRows;
        // XAML 里 SelectedIndex="0" 会在 InitializeComponent 期间同步触发 SelectionChanged，
        // 此时后续控件尚未赋值；Loaded 之后才允许响应筛选事件。
        Loaded += (s, e) => { _ready = true; _service.StateChanged += Refresh; };
        Unloaded += (s, e) =>
        {
            _ready = false;
            _service.StateChanged -= Refresh;
            // 页面卸载时停掉 Toast 动画与定时器，避免 DispatcherTimer 持有控件子树、
            // 在页面已从可视化树移除后继续触发回调（内存驻留 + 潜在状态错乱）。
            _toastAnimation?.Stop();
            _toastTimer?.Stop();
        };
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        Refresh();
    }

    private void CmbFilter_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_ready) Refresh();
    }

    private void CmbHistFilter_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_ready) Refresh();
    }

    private void Search_Changed(object sender, TextChangedEventArgs e)
    {
        if (_ready) Refresh();
    }

    /// <summary>页签切换：换筛选控件/列表/操作按钮可见性并刷新数据。</summary>
    private void ViewBar_SelectionChanged(SelectorBar sender, SelectorBarSelectionChangedEventArgs args)
    {
        if (!_ready) return;   // 初始化期间的同步触发直接忽略
        _historyTab = ReferenceEquals(ViewBar.SelectedItem, TabHistory);
        // 右键快捷过滤是页签维度的（设备过滤对执行历史无意义），切页签时清掉
        _filterDevice = "";
        _filterRule = "";
        ApplyTabVisualState();
        Refresh();
    }

    /// <summary>按当前页签切换工具卡与列表的可见性。</summary>
    private void ApplyTabVisualState()
    {
        CmbFilter.Visibility = _historyTab ? Visibility.Collapsed : Visibility.Visible;
        CmbHistFilter.Visibility = _historyTab ? Visibility.Visible : Visibility.Collapsed;
        LogList.Visibility = _historyTab ? Visibility.Collapsed : Visibility.Visible;
        HistoryList.Visibility = _historyTab ? Visibility.Visible : Visibility.Collapsed;
        // 清空日志仅对事件日志有意义：执行历史由 daemon 按保留天数自动清理
        BtnClear.Visibility = _historyTab ? Visibility.Collapsed : Visibility.Visible;
    }

    /// <summary>
    /// 刷新当前页签的数据。
    ///
    /// 与其它页同样的坑：原实现在 UI 线程的派发回调里同步调
    /// <c>GetRecentLogs()</c> / <c>GetSettings()</c>（都是 IPC）。
    /// daemon 不回应时先卡死、加超时后变崩溃。取数下沉到后台线程。
    /// </summary>
    private void Refresh()
    {
        if (_historyTab) RefreshHistory();
        else RefreshLogs();
    }

    /// <summary>刷新事件日志列表（等级 + 设备/规则快捷过滤 + 关键字）。</summary>
    private void RefreshLogs()
    {
        // 筛选条件在 UI 线程读，取数在后台做
        int? maxLevel = CmbFilter.SelectedIndex switch
        {
            1 => 0,
            2 => 1,
            3 => 2,
            _ => null,
        };
        var keyword = TxtSearch.Text.Trim();
        // 条数/匹配信息走 Toast：仅当用户设置了任一筛选（关键字/等级/快捷过滤）时提示，
        // 无筛选时的全量总数不弹（避免每次进页/自动刷新都打扰）
        bool userFiltered = keyword.Length > 0 || maxLevel.HasValue ||
                            _filterDevice.Length > 0 || _filterRule.Length > 0;

        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.GetRecentLogs(0).ToList(),
            allLogs =>
            {
                // 等级筛选：0=错误 1=警告 2=信息；「全部」不过滤
                var logs = allLogs
                    .Where(l => maxLevel is null || l.Level <= maxLevel)
                    .Where(l => _filterDevice.Length == 0 || l.Device == _filterDevice)
                    .Where(l => _filterRule.Length == 0 || l.Rule == _filterRule)
                    .Where(l => keyword.Length == 0 || MatchesKeyword(l, keyword))
                    .ToList();
                _filteredLogs = logs;

                // 过滤条件条（仅事件日志页签使用）
                if (_filterDevice.Length > 0 || _filterRule.Length > 0)
                {
                    FilterBar.Visibility = Visibility.Visible;
                    var parts = new List<string>();
                    if (_filterDevice.Length > 0)
                        parts.Add(string.Format(L10n.T("Log.FilterDevice", "设备：{0}"), _filterDevice));
                    if (_filterRule.Length > 0)
                        parts.Add(string.Format(L10n.T("Log.FilterRule", "规则：{0}"), _filterRule));
                    TxtFilterChip.Text = L10n.T("Log.FilterChip", "已按以下条件过滤：") + string.Join("  ·  ", parts);
                }
                else
                {
                    FilterBar.Visibility = Visibility.Collapsed;
                }

                // 差分更新：日志只增不减，已有行容器复用，不重建整表。
                // 键用「时间 + 内容」：日志没有唯一 Id，而同一毫秒两条不同内容必须区分开。
                var rows = logs.Select(l => new LogRowViewModel(l)).ToList();
                Helpers.ListDiff.Apply(
                    _rows, rows,
                    vm => vm.DiffKey,
                    (dst, src) => { /* LogRowViewModel 的字段全部只读，内容一致即无需搬运 */ });

                TxtNoLog.Visibility = logs.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
                if (userFiltered)
                {
                    ShowToast(logs.Count == 0
                        ? L10n.T("Log.NoMatch", "暂无匹配的日志记录")
                        : string.Format(L10n.T("Log.MatchFmt", "匹配 {0} 条（共 {1} 条）"),
                                        logs.Count, allLogs.Count));
                }
            },
            ex =>
            {
                ShowToast(L10n.T("Log.ReadFail", "日志暂时无法读取：") + ex.Message, ToastKind.Error);
            });
    }

    /// <summary>刷新执行历史列表（成败 + 规则名快捷过滤 + 关键字）。</summary>
    private void RefreshHistory()
    {
        var keyword = TxtSearch.Text.Trim();
        // 成败筛选：1=成功 2=失败；「全部」不过滤
        int? successFilter = CmbHistFilter.SelectedIndex switch
        {
            1 => 1,
            2 => 0,
            _ => null,
        };
        // 条数/匹配信息走 Toast：仅当用户设置了任一筛选（关键字/成败/规则快捷过滤）时提示
        bool userFiltered = keyword.Length > 0 || successFilter.HasValue || _filterRule.Length > 0;
        // 拉取上限：daemon 内存环形 500 条，一次拉满即可，过滤在 UI 侧做
        const int fetchCount = 500;

        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.GetExecutionHistory(fetchCount),
            records =>
            {
                var list = records
                    .Where(r => successFilter is null || (r.Success ? 1 : 0) == successFilter)
                    .Where(r => _filterRule.Length == 0 || r.RuleName == _filterRule || r.RuleId == _filterRule)
                    .Where(r => keyword.Length == 0 || MatchesHistoryKeyword(r, keyword))
                    .ToList();
                _filteredHistory = list;

                // 过滤条件条：历史页签只支持按规则名过滤（无设备维度）
                if (_filterRule.Length > 0)
                {
                    FilterBar.Visibility = Visibility.Visible;
                    TxtFilterChip.Text = L10n.T("Log.FilterChip", "已按以下条件过滤：") +
                        string.Format(L10n.T("Log.FilterRule", "规则：{0}"), _filterRule);
                }
                else
                {
                    FilterBar.Visibility = Visibility.Collapsed;
                }

                var rows = list.Select(r => new HistoryRowViewModel(r)).ToList();
                Helpers.ListDiff.Apply(
                    _histRows, rows,
                    vm => vm.DiffKey,
                    (dst, src) => { /* HistoryRowViewModel 的字段全部只读，内容一致即无需搬运 */ });

                TxtNoLog.Visibility = list.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
                if (userFiltered)
                {
                    ShowToast(list.Count == 0
                        ? L10n.T("Log.Hist.NoMatch", "暂无匹配的执行记录")
                        : string.Format(L10n.T("Log.Hist.MatchFmt", "匹配 {0} 条执行记录（共 {1} 条）"),
                                        list.Count, records.Count));
                }
            },
            ex =>
            {
                ShowToast(L10n.T("Log.Hist.ReadFail", "执行历史暂时无法读取：") + ex.Message, ToastKind.Error);
            });
    }

    /// <summary>历史关键字匹配：规则名/Id、形态、动作、详情任一命中即可。</summary>
    private static bool MatchesHistoryKeyword(ExecutionHistoryEntry r, string keyword) =>
        Contains(r.RuleName, keyword) || Contains(r.RuleId, keyword) ||
        Contains(r.EventKind, keyword) || Contains(r.Action, keyword) ||
        Contains(r.Detail, keyword);

    /// <summary>大小写不敏感包含匹配：事件、设备、规则、结果任一字段命中即可。</summary>
    private static bool MatchesKeyword(LogEntry l, string keyword) =>
        Contains(l.Action, keyword) || Contains(l.Device, keyword) ||
        Contains(l.Rule, keyword) || Contains(l.Result, keyword);

    /// <summary>右键某条日志：按设备 / 按规则快捷过滤（点击后加入筛选并刷新）。</summary>
    /// <remarks>WinUI 3 ListView 的 ListViewItemPresenter 会吞掉行模板内的右键事件，
    /// 因此挂在 LogList 上，再从 OriginalSource 沿可视化树向上定位行 DataContext。</remarks>
    private void LogList_ContextRequested(UIElement sender, Microsoft.UI.Xaml.Input.ContextRequestedEventArgs e)
    {
        FrameworkElement? fe = null;
        LogRowViewModel? vm = null;
        for (DependencyObject? cur = e.OriginalSource as DependencyObject; cur is not null;
             cur = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(cur))
        {
            if (cur is not FrameworkElement f) continue;
            fe ??= f;
            if (f.DataContext is LogRowViewModel row) { vm = row; fe = f; break; }
        }
        if (vm is null || fe is null) return;
        var menu = new MenuFlyout();
        if (!string.IsNullOrEmpty(vm.Device))
        {
            var item = new MenuFlyoutItem { Text = L10n.T("Log.FilterByDevice", "按此设备过滤") };
            item.Click += (_, _) => { _filterDevice = vm.Device; _filterRule = ""; Refresh(); };
            menu.Items.Add(item);
        }
        if (!string.IsNullOrEmpty(vm.Rule))
        {
            var item = new MenuFlyoutItem { Text = L10n.T("Log.FilterByRule", "按此规则过滤") };
            item.Click += (_, _) => { _filterRule = vm.Rule; _filterDevice = ""; Refresh(); };
            menu.Items.Add(item);
        }
        if (menu.Items.Count == 0)
        {
            var copy = new MenuFlyoutItem { Text = L10n.T("Log.CopyLine", "复制此条日志") };
            copy.Click += async (_, _) => await CopyLogLineAsync(vm);
            menu.Items.Add(copy);
        }
        // L10n.ApplyTo 处理非可视化树里的菜单项文案
        PlugOrbit.L10n.ApplyTo(menu);
        if (e.TryGetPosition(fe, out var pos)) menu.ShowAt(fe, pos);
        else menu.ShowAt(fe);
        e.Handled = true;
    }

    /// <summary>右键历史行：按规则名快捷过滤 / 复制整行。</summary>
    private void HistoryList_ContextRequested(UIElement sender, Microsoft.UI.Xaml.Input.ContextRequestedEventArgs e)
    {
        FrameworkElement? fe = null;
        HistoryRowViewModel? vm = null;
        for (DependencyObject? cur = e.OriginalSource as DependencyObject; cur is not null;
             cur = Microsoft.UI.Xaml.Media.VisualTreeHelper.GetParent(cur))
        {
            if (cur is not FrameworkElement f) continue;
            fe ??= f;
            if (f.DataContext is HistoryRowViewModel row) { vm = row; fe = f; break; }
        }
        if (vm is null || fe is null) return;
        var menu = new MenuFlyout();
        var ruleName = !string.IsNullOrEmpty(vm.RuleName) ? vm.RuleName : vm.RuleId;
        if (!string.IsNullOrEmpty(ruleName))
        {
            var item = new MenuFlyoutItem { Text = L10n.T("Log.FilterByRule", "按此规则过滤") };
            item.Click += (_, _) => { _filterRule = ruleName; Refresh(); };
            menu.Items.Add(item);
        }
        var copy = new MenuFlyoutItem { Text = L10n.T("Log.Hist.CopyLine", "复制此条记录") };
        copy.Click += async (_, _) => await CopyHistoryLineAsync(vm);
        menu.Items.Add(copy);
        PlugOrbit.L10n.ApplyTo(menu);
        if (e.TryGetPosition(fe, out var pos)) menu.ShowAt(fe, pos);
        else menu.ShowAt(fe);
        e.Handled = true;
    }

    private async Task CopyLogLineAsync(LogRowViewModel vm)
    {
        var l = vm.Entry;
        var text = $"[{l.Time:yyyy-MM-dd HH:mm:ss}] {l.Action} | {l.Result}";
        if (!string.IsNullOrEmpty(l.Device)) text += L10n.T("Log.ExportDevice", " | 设备: ") + l.Device;
        if (!string.IsNullOrEmpty(l.Rule)) text += L10n.T("Log.ExportRule", " | 规则: ") + l.Rule;
        var dp = new Windows.ApplicationModel.DataTransfer.DataPackage();
        dp.SetText(text);
        Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(dp);
        await Task.CompletedTask;
    }

    private async Task CopyHistoryLineAsync(HistoryRowViewModel vm)
    {
        var r = vm.Entry;
        var text = $"[{r.Time:yyyy-MM-dd HH:mm:ss}] {vm.RuleText} | {r.EventKind} | {r.Action} | {vm.ResultText}";
        if (!string.IsNullOrEmpty(r.Detail)) text += " | " + r.Detail;
        var dp = new Windows.ApplicationModel.DataTransfer.DataPackage();
        dp.SetText(text);
        Windows.ApplicationModel.DataTransfer.Clipboard.SetContent(dp);
        await Task.CompletedTask;
    }

    private void BtnClearFilter_Click(object sender, RoutedEventArgs e)
    {
        _filterDevice = "";
        _filterRule = "";
        Refresh();
    }

    /// <summary>清空全部日志历史（先确认，不可撤销）。</summary>
    private async void BtnClear_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.T("Log.ClearTitle", "确认清空日志"),
            Content = L10n.T("Log.ClearBody", "将清空全部历史日志，此操作不可撤销。"),
            PrimaryButtonText = L10n.T("Log.ClearConfirm", "清空"),
            CloseButtonText = L10n.T("Log.ClearCancel", "取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowDialogAsync() != ContentDialogResult.Primary) return;
        var ok = await Task.Run(() => _service.ClearLogs());
        if (!ok) ShowToast(L10n.T("Log.ClearFail", "清空日志失败"), ToastKind.Error);
        else ShowToast(L10n.T("Log.ClearDone", "日志已清空"), ToastKind.Success);
    }

    private static bool Contains(string? text, string keyword) =>
        !string.IsNullOrEmpty(text) && text.Contains(keyword, StringComparison.OrdinalIgnoreCase);

    /// <summary>把当前筛选结果导出为 UTF-8 文本日志。</summary>
    private async void BtnExport_Click(object sender, RoutedEventArgs e)
    {
        if (_historyTab) await ExportHistoryAsync();
        else await ExportLogsAsync();
    }

    private async Task ExportLogsAsync()
    {
        if (_filteredLogs.Count == 0)
        {
            ShowToast(L10n.T("Log.ExportEmpty", "当前没有可导出的日志记录"), ToastKind.Warning);
            return;
        }
        try
        {
            var picker = new Windows.Storage.Pickers.FileSavePicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
            picker.SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.DocumentsLibrary;
            picker.SuggestedFileName = "PlugOrbit-logs-" + DateTime.Now.ToString("yyyyMMdd-HHmmss");
            picker.FileTypeChoices.Add(L10n.T("Log.TextFile", "文本文件"), new List<string> { ".txt" });
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;

            var sb = new System.Text.StringBuilder();
            sb.AppendLine(string.Format(L10n.T("Log.ExportHeader", "PlugOrbit 日志导出　{0}　共 {1} 条"),
                                        DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"), _filteredLogs.Count));
            sb.AppendLine();
            foreach (var l in _filteredLogs)
            {
                var level = l.Level switch
                {
                    0 => L10n.T("Log.Level.Error", "错误"),
                    1 => L10n.T("Log.Level.Warning", "警告"),
                    3 => L10n.T("Log.Level.Debug", "调试"),
                    _ => L10n.T("Log.Level.Info", "信息"),
                };
                sb.Append('[').Append(l.Time.ToString("yyyy-MM-dd HH:mm:ss")).Append("] [")
                  .Append(level).Append(']').Append(' ').Append(l.Action);
                if (!string.IsNullOrEmpty(l.Device))
                    sb.Append(L10n.T("Log.ExportDevice", " | 设备: ")).Append(l.Device);
                if (!string.IsNullOrEmpty(l.Rule))
                    sb.Append(L10n.T("Log.ExportRule", " | 规则: ")).Append(l.Rule);
                sb.Append(" | ").Append(l.Result);
                sb.AppendLine();
            }
            await Windows.Storage.FileIO.WriteTextAsync(file, sb.ToString());
            ShowToast(string.Format(L10n.T("Log.ExportDone", "已导出 {0} 条日志到 {1}"),
                                    _filteredLogs.Count, file.Path), ToastKind.Success);
        }
        catch (Exception ex)
        {
            ShowToast(L10n.T("Log.ExportFail", "导出失败：") + ex.Message, ToastKind.Error);
        }
    }

    /// <summary>把当前筛选后的执行历史导出为 JSONL（与 daemon 落盘格式同构，机器可读）。</summary>
    private async Task ExportHistoryAsync()
    {
        if (_filteredHistory.Count == 0)
        {
            ShowToast(L10n.T("Log.Hist.ExportEmpty", "当前没有可导出的执行记录"), ToastKind.Warning);
            return;
        }
        try
        {
            var picker = new Windows.Storage.Pickers.FileSavePicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
            picker.SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.DocumentsLibrary;
            picker.SuggestedFileName = "PlugOrbit-execution-history-" + DateTime.Now.ToString("yyyyMMdd-HHmmss");
            picker.FileTypeChoices.Add(L10n.T("Log.Hist.JsonlFile", "JSON 行文件"), new List<string> { ".jsonl" });
            picker.FileTypeChoices.Add(L10n.T("Log.TextFile", "文本文件"), new List<string> { ".txt" });
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;

            string content;
            if (file.Path.EndsWith(".jsonl", StringComparison.OrdinalIgnoreCase))
            {
                // JSONL：每行一条完整记录，字段名与 daemon 落盘格式一致
                var sb = new System.Text.StringBuilder();
                foreach (var r in _filteredHistory)
                {
                    sb.Append("{\"time\":\"").Append(r.Time.ToString("O"))
                      .Append("\",\"rule_id\":\"").Append(EscJson(r.RuleId))
                      .Append("\",\"rule_name\":\"").Append(EscJson(r.RuleName))
                      .Append("\",\"event_kind\":\"").Append(EscJson(r.EventKind))
                      .Append("\",\"action\":\"").Append(EscJson(r.Action))
                      .Append("\",\"success\":").Append(r.Success ? "true" : "false")
                      .Append(",\"detail\":\"").Append(EscJson(r.Detail))
                      .Append("\"}\n");
                }
                content = sb.ToString();
            }
            else
            {
                // .txt：人读文本格式，与日志导出同风格
                var sb = new System.Text.StringBuilder();
                sb.AppendLine(string.Format(L10n.T("Log.Hist.ExportHeader", "PlugOrbit 执行历史导出　{0}　共 {1} 条"),
                                            DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss"), _filteredHistory.Count));
                sb.AppendLine();
                foreach (var r in _filteredHistory)
                {
                    var vm = new HistoryRowViewModel(r);
                    sb.Append('[').Append(r.Time.ToString("yyyy-MM-dd HH:mm:ss")).Append("] ");
                    sb.Append(vm.RuleText).Append(" | ").Append(r.EventKind);
                    if (!string.IsNullOrEmpty(r.Action) && r.Action != r.EventKind)
                        sb.Append(" | ").Append(r.Action);
                    sb.Append(" | ").Append(vm.ResultText);
                    if (!string.IsNullOrEmpty(r.Detail)) sb.Append(" | ").Append(r.Detail);
                    sb.AppendLine();
                }
                content = sb.ToString();
            }
            await Windows.Storage.FileIO.WriteTextAsync(file, content);
            ShowToast(string.Format(L10n.T("Log.ExportDone", "已导出 {0} 条日志到 {1}"),
                                    _filteredHistory.Count, file.Path), ToastKind.Success);
        }
        catch (Exception ex)
        {
            ShowToast(L10n.T("Log.Hist.ExportFail", "导出失败：") + ex.Message, ToastKind.Error);
        }
    }

    /// <summary>JSON 字符串转义（导出 JSONL 用，覆盖引号/反斜杠/控制字符）。</summary>
    private static string EscJson(string s)
    {
        var sb = new System.Text.StringBuilder(s.Length + 8);
        foreach (var c in s)
        {
            switch (c)
            {
                case '\"': sb.Append("\\\""); break;
                case '\\': sb.Append("\\\\"); break;
                case '\b': sb.Append("\\b"); break;
                case '\f': sb.Append("\\f"); break;
                case '\n': sb.Append("\\n"); break;
                case '\r': sb.Append("\\r"); break;
                case '\t': sb.Append("\\t"); break;
                default:
                    if (c < ' ') sb.Append("\\u").Append(((int)c).ToString("x4"));
                    else sb.Append(c);
                    break;
            }
        }
        return sb.ToString();
    }
}
