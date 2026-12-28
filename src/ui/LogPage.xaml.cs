using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using WinRT.Interop;

namespace PlugOrbit;

/// <summary>
/// 日志页：事件日志流 + 等级筛选 + 关键字搜索 + 导出。
/// 数据变化由服务层 StateChanged 驱动刷新，列表走 ListDiff 差分更新。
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

    /// <summary>当前筛选后的日志（供导出使用，避免导出时再发一次 IPC）。</summary>
    private List<LogEntry> _filteredLogs = new();
    private bool _ready;

    /// <summary>右键快捷过滤：按设备名（空=不过滤）。</summary>
    private string _filterDevice = "";
    /// <summary>右键快捷过滤：按规则名（空=不过滤）。</summary>
    private string _filterRule = "";

    public LogPage()
    {
        InitializeComponent();
        LogList.ItemsSource = _rows;
        // XAML 里 SelectedIndex="0" 会在 InitializeComponent 期间同步触发 SelectionChanged，
        // 此时后续控件尚未赋值；Loaded 之后才允许响应筛选事件。
        Loaded += (s, e) => { _ready = true; _service.StateChanged += Refresh; };
        Unloaded += (s, e) => { _ready = false; _service.StateChanged -= Refresh; };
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

    private void Search_Changed(object sender, TextChangedEventArgs e)
    {
        if (_ready) Refresh();
    }

    /// <summary>
    /// 刷新日志列表。
    ///
    /// 与其它页同样的坑：原实现在 UI 线程的派发回调里同步调
    /// <c>GetRecentLogs()</c> / <c>GetSettings()</c>（都是 IPC）。
    /// daemon 不回应时先卡死、加超时后变崩溃。取数下沉到后台线程。
    /// </summary>
    private void Refresh()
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

        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => (Logs: _service.GetRecentLogs(0).ToList(), Settings: _service.GetSettings()),
            data =>
            {
                // 等级筛选：0=错误 1=警告 2=信息；「全部」不过滤
                var logs = data.Logs
                    .Where(l => maxLevel is null || l.Level <= maxLevel)
                    .Where(l => _filterDevice.Length == 0 || l.Device == _filterDevice)
                    .Where(l => _filterRule.Length == 0 || l.Rule == _filterRule)
                    .Where(l => keyword.Length == 0 || MatchesKeyword(l, keyword))
                    .ToList();
                _filteredLogs = logs;

                // 过滤条件条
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
                TxtCount.Text = logs.Count == 0
                    ? L10n.T("Log.NoMatch", "暂无匹配的日志记录")
                    : string.Format(L10n.T("Log.CountFmt", "共 {0} 条记录（保留 {1} 天）"),
                                    logs.Count, data.Settings.LogRetentionDays);
            },
            ex =>
            {
                TxtCount.Text = L10n.T("Log.ReadFail", "日志暂时无法读取：") + ex.Message;
            });
    }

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
        if (!ok) TxtCount.Text = L10n.T("Log.ClearFail", "清空日志失败");
    }

    private static bool Contains(string? text, string keyword) =>
        !string.IsNullOrEmpty(text) && text.Contains(keyword, StringComparison.OrdinalIgnoreCase);

    /// <summary>把当前筛选结果导出为 UTF-8 文本日志。</summary>
    private async void BtnExport_Click(object sender, RoutedEventArgs e)
    {
        if (_filteredLogs.Count == 0)
        {
            TxtCount.Text = L10n.T("Log.ExportEmpty", "当前没有可导出的日志记录");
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
            TxtCount.Text = string.Format(L10n.T("Log.ExportDone", "已导出 {0} 条日志到 {1}"),
                                          _filteredLogs.Count, file.Path);
        }
        catch (Exception ex)
        {
            TxtCount.Text = L10n.T("Log.ExportFail", "导出失败：") + ex.Message;
        }
    }
}
