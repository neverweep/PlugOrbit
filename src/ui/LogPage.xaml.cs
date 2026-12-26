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
                    .Where(l => keyword.Length == 0 || MatchesKeyword(l, keyword))
                    .ToList();
                _filteredLogs = logs;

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
