using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit;

/// <summary>
/// 应用页：从全部规则中收集受管程序（同一程序被多条规则引用时合并为一行），
/// 提供关键字搜索与按规则筛选，展示运行状态与策略摘要。
/// </summary>
public sealed partial class ApplicationPage : Page
{
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;
    private List<AppRowViewModel> _allRows = new();
    private bool _syncingFilter;
    private bool _ready;

    public ApplicationPage()
    {
        InitializeComponent();
        // XAML 里 SelectedIndex="0" 会在 InitializeComponent 期间同步触发 SelectionChanged，
        // 此时后续控件（AppList 等）尚未赋值；Loaded 之后才允许响应筛选事件。
        Loaded += (s, e) => { _ready = true; _service.StateChanged += Refresh; };
        Unloaded += (s, e) => { _ready = false; _service.StateChanged -= Refresh; };
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        Refresh();
    }

    private void Search_Changed(object sender, TextChangedEventArgs e)
    {
        if (_ready) ApplyFilter();
    }

    private void RuleFilter_Changed(object sender, SelectionChangedEventArgs e)
    {
        if (_ready && !_syncingFilter) ApplyFilter();
    }

    /// <summary>当前绑定的行集合（常驻，配合 ListDiff 差分更新）。</summary>
    private readonly System.Collections.ObjectModel.ObservableCollection<AppRowViewModel> _visibleRows = new();

    /// <summary>
    /// 刷新关联程序列表。
    ///
    /// 原先在 UI 线程的派发回调里直接调 <c>GetRules()</c>（同步 IPC），
    /// daemon 不回应时会先卡死界面；给它加超时后异常又会从回调逸出杀掉进程
    /// （stowed exception，实测 0xc000027b）。这里把取数挪到后台线程。
    /// 若数据源为 IPC 源，同一次后台取数里附带刷新「程序运行状态」批量快照
    /// （application.get_list），行视图模型只读批量结果，不再逐行枚举系统进程。
    /// </summary>
    private void Refresh()
    {
        if (AppList.ItemsSource is null) AppList.ItemsSource = _visibleRows;
        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () =>
            {
                var rules = _service.GetRules();
                try { _service.RefreshApplicationRunningStates(1000); }
                catch { /* 运行状态取数失败不阻塞规则列表 */ }
                return rules;
            },
            rules =>
            {
                var rows = new List<AppRowViewModel>();
                var rowById = new Dictionary<string, AppRowViewModel>(StringComparer.Ordinal);
                var ruleNames = new List<string>();
                foreach (var rule in rules)
                {
                    ruleNames.Add(rule.Name);
                    foreach (var app in rule.Applications)
                    {
                        if (rowById.TryGetValue(app.Id, out var existing))
                        {
                            existing.AddRule(rule.Name);
                            continue;
                        }
                        var vm = new AppRowViewModel(app, rule.Name, _service);
                        rowById[app.Id] = vm;
                        rows.Add(vm);
                    }
                }
                _allRows = rows;

                // 重建规则下拉，保留当前已选规则名（列表未变时不重建，避免下拉闪烁）
                var selected = (CmbRuleFilter.SelectedItem as ComboBoxItem)?.Tag as string ?? "";
                var newNames = ruleNames.Distinct(StringComparer.Ordinal).ToList();
                if (!_filterNames.SequenceEqual(newNames, StringComparer.Ordinal))
                {
                    _filterNames = newNames;
                    _syncingFilter = true;
                    CmbRuleFilter.Items.Clear();
                    CmbRuleFilter.Items.Add(new ComboBoxItem { Content = L10n.Translate("全部规则"), Tag = "" });
                    foreach (var name in newNames)
                        CmbRuleFilter.Items.Add(new ComboBoxItem { Content = name, Tag = name });
                    var matched = CmbRuleFilter.Items.OfType<ComboBoxItem>()
                        .FirstOrDefault(i => (i.Tag as string ?? "") == selected);
                    CmbRuleFilter.SelectedItem = matched ?? CmbRuleFilter.Items[0];
                    _syncingFilter = false;
                }

                ApplyFilter();
            },
            ex =>
            {
                TxtCount.Text = L10n.Translate("规则暂时无法读取：" + ex.Message);
            });
    }

    private List<string> _filterNames = new();

    private void ApplyFilter()
    {
        if (AppList is null || TxtSearch is null || CmbRuleFilter is null) return;
        var keyword = TxtSearch.Text.Trim();
        var ruleName = (CmbRuleFilter.SelectedItem as ComboBoxItem)?.Tag as string ?? "";
        var rows = _allRows
            .Where(r => ruleName.Length == 0 || r.HasRule(ruleName))
            .Where(r => keyword.Length == 0 ||
                        Contains(r.DisplayName, keyword) ||
                        Contains(r.App.Path, keyword) ||
                        Contains(r.RuleNames, keyword))
            .ToList();

        // 差分更新：保留整表滚动位置与行容器；运行状态等字段变化走 INotifyPropertyChanged
        ListDiff.Apply(_visibleRows, rows, r => r.App.Id, (dst, src) => dst.Update(src));
        // 空态文案区分「完全没有程序」与「筛选后为空」，避免与工具行计数重复表达同一信息
        TxtNoApp.Text = L10n.Translate(_allRows.Count == 0
            ? "尚未关联任何程序。在规则编辑器里为规则绑定程序后会显示在这里。"
            : "没有符合条件的程序");
        TxtNoApp.Visibility = rows.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        // 计数只表达「有多少条」，为空时留白（空态已给出说明）
        TxtCount.Text = rows.Count == 0
            ? string.Empty
            : L10n.Translate($"共 {rows.Count} 个关联程序" + (rows.Count != _allRows.Count ? $"（总计 {_allRows.Count} 个）" : ""));

    }

    private static bool Contains(string? text, string keyword) =>
        !string.IsNullOrEmpty(text) && text.Contains(keyword, StringComparison.OrdinalIgnoreCase);
}

/// <summary>应用页行视图模型（可原位更新，配合 ListDiff 保留行容器）。</summary>
public class AppRowViewModel : System.ComponentModel.INotifyPropertyChanged
{
    public ApplicationConfig App { get; private set; }
    private readonly ILauncherService _service;
    private readonly List<string> _ruleNames = new();

    public AppRowViewModel(ApplicationConfig app, string ruleName, ILauncherService service)
    {
        App = app;
        _service = service;
        _ruleNames.Add(ruleName);
        RefreshRunning();
    }

    /// <summary>用最新一行（可能含新规则名/新配置）刷新本行可显示状态。</summary>
    public void Update(AppRowViewModel src)
    {
        if (!ReferenceEquals(App, src.App)) App = src.App;
        _ruleNames.Clear();
        _ruleNames.AddRange(src._ruleNames);
        OnPropertyChanged(nameof(RuleNames));
        OnPropertyChanged(nameof(DisplayName));
        OnPropertyChanged(nameof(PathShort));
        OnPropertyChanged(nameof(PolicySummary));
        RefreshRunning();
    }

    public void AddRule(string ruleName) => _ruleNames.Add(ruleName);

    /// <summary>某一规则是否引用了本行程序。</summary>
    public bool HasRule(string ruleName) => _ruleNames.Contains(ruleName, StringComparer.Ordinal);

    public string DisplayName => string.IsNullOrWhiteSpace(App.Name)
        ? System.IO.Path.GetFileName(App.Path)
        : App.Name;

    public string PolicySummary
    {
        get
        {
            var policy = App.InstancePolicy switch
            {
                InstancePolicy.Skip => "跳过",
                InstancePolicy.Activate => "激活",
                InstancePolicy.NewInstance => "新实例",
                InstancePolicy.SingleInstance => "单实例",
                InstancePolicy.Ask => "询问",
                _ => "",
            };
            return L10n.Translate($"多实例：{L10n.Translate(policy)}　延迟：{App.StartupDelayMs} 毫秒");
        }
    }

    public string PathShort
    {
        get
        {
            const int max = 64;
            return App.Path.Length <= max ? App.Path : "…" + App.Path[^(max - 1)..];
        }
    }

    public string RuleNames => string.Join(", ", _ruleNames);

    // 运行状态来自服务层批量快照（application.get_list 的 running 字段 / 演示源），
    // 不在 x:Bind getter 里逐行枚举系统进程。
    private bool _running;
    private string _runningText = L10n.Translate("未运行");
    private Brush _runningBrush = EnumText.BrushFor("#9E9E9E");

    public bool Running => _running;

    public string RunningText => _runningText;

    public Brush RunningBrush => _runningBrush;

    private void RefreshRunning()
    {
        var running = false;
        try { running = _service.IsApplicationRunningCached(App.Path); } catch { /* 取数失败按未运行显示 */ }
        if (running == _running) return;
        _running = running;
        _runningText = L10n.Translate(running ? "运行中" : "未运行");
        _runningBrush = EnumText.BrushFor(running ? "#4CAF50" : "#9E9E9E");
        OnPropertyChanged(nameof(Running));
        OnPropertyChanged(nameof(RunningText));
        OnPropertyChanged(nameof(RunningBrush));
    }

    public event System.ComponentModel.PropertyChangedEventHandler? PropertyChanged;

    private void OnPropertyChanged(string name) =>
        PropertyChanged?.Invoke(this, new System.ComponentModel.PropertyChangedEventArgs(name));
}
