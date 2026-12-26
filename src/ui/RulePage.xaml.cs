using System.ComponentModel;
using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit;

/// <summary>
/// 自动化规则页：规则卡片（启用开关 / 状态徽章 / 条件与程序摘要 / 编辑·复制·测试·删除）。
/// 操作语义与老 UI（RulePage.cpp）一致。
/// </summary>
public sealed partial class RulePage : Page
{
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    /// <summary>卡片集合（常驻，配合 ListDiff 差分更新，避免每次推送整表重建）。</summary>
    private readonly System.Collections.ObjectModel.ObservableCollection<RuleCardViewModel> _rows = new();
    private bool _suppressToggle;

    public RulePage()
    {
        InitializeComponent();
        RuleList.ItemsSource = _rows;
        Loaded += (s, e) =>
        {
            _service.StateChanged += Refresh;
            // 测试钩子：HL_UI_DRYRUN / HL_UI_DIAGNOSE=1 时自动打开对应报告，供截图与 UIA 验收。
            // 生产环境不设这些变量，行为不变。
            if (Environment.GetEnvironmentVariable("HL_UI_DRYRUN") == "1")
            {
                DispatcherQueue.TryEnqueue(() => BtnDryRun_Click(this, new RoutedEventArgs()));
            }
            if (Environment.GetEnvironmentVariable("HL_UI_DIAGNOSE") == "1")
            {
                DispatcherQueue.TryEnqueue(() => BtnDiagnose_Click(this, new RoutedEventArgs()));
            }
        };
        Unloaded += (s, e) => _service.StateChanged -= Refresh;
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        Refresh();
    }

    /// <summary>
    /// 刷新卡片列表（差分更新）。
    ///
    /// 取数（<c>GetRules()</c>，同步 IPC）从 UI 线程的派发回调里挪到后台线程：
    /// 原先 daemon 不回应会先卡死界面，加了超时之后异常又会从回调逸出杀进程。
    /// </summary>
    private void Refresh()
    {
        // 筛选条件必须在 UI 线程读控件
        var stateFilter = (CmbState.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var keyword = TxtSearch?.Text?.Trim() ?? string.Empty;

        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.GetRules(),
            rules =>
            {
                IEnumerable<RuleConfig> q = rules;
                if (stateFilter == "enabled") q = q.Where(r => r.Enabled);
                else if (stateFilter == "disabled") q = q.Where(r => !r.Enabled);
                if (keyword.Length > 0)
                {
                    q = q.Where(r => r.Name.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                                     r.Description.Contains(keyword, StringComparison.OrdinalIgnoreCase));
                }

                var shown = q.ToList();
                var rows = shown.Select(r => new RuleCardViewModel(r, _service)).ToList();
                // 差分更新会原地改写已有卡片；期间抑制开关回写。
                // ListDiff.Apply 若发生插入/移动，XAML 控件重建可能是异步的，
                // 所以仅在同步应用期间抑制，随后单个刷新周期内 Toggled 仍会走
                // 「IsOn == Rule.Enabled」等值判断，不产生误保存。
                _suppressToggle = true;
                try
                {
                    Helpers.ListDiff.Apply(_rows, rows, r => r.Rule.Id, (dst, src) => dst.Update(src));
                }
                finally
                {
                    _suppressToggle = false;
                }
                TxtCount.Text = L10n.Translate(
                    rules.Count == 0
                    ? "暂无规则，点击「新建规则」开始创建"
                    : $"共 {rules.Count} 条规则 · {rules.Count(r => r.Enabled)} 条已启用"
                      + (shown.Count != rules.Count ? $" · 显示 {shown.Count} 条" : string.Empty))
;
            },
            ex =>
            {
                TxtCount.Text = L10n.Translate("规则暂时无法读取：" + ex.Message);
            });
    }

    // ---------------------------------------------------------------- 操作

    private void Search_Changed(object sender, TextChangedEventArgs e) => Refresh();

    private void Filter_Changed(object sender, RoutedEventArgs e) => Refresh();

    private async void BtnDryRun_Click(object sender, RoutedEventArgs e)
    {
        BtnDryRun.IsEnabled = false;
        try
        {
            // 试运行是同步 IPC（规则多/设备多时耗时可达数百毫秒），放后台线程避免冻结界面
            var plans = await Task.Run(() => _service.GetDryRun());
            await DryRunView.ShowAsync(XamlRoot, plans, "试运行全部规则");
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
            await dialog.ShowAsync();
        }
        finally
        {
            BtnDryRun.IsEnabled = true;
        }
    }

    private async void BtnDiagnose_Click(object sender, RoutedEventArgs e)
    {
        BtnDiagnose.IsEnabled = false;
        try
        {
            // 诊断是同步 IPC：放后台线程，避免规则/设备较多时冻结界面。
            var plans = await Task.Run(() => _service.GetRuleDiagnostics());
            await RuleDiagnoseView.ShowAsync(XamlRoot, plans, "规则诊断");
        }
        catch (Exception ex)
        {
            var dialog = new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("诊断失败"),
                Content = ex.Message,
                CloseButtonText = L10n.Translate("关闭"),
            };
            await dialog.ShowAsync();
        }
        finally
        {
            BtnDiagnose.IsEnabled = true;
        }
    }

    private void BtnNew_Click(object sender, RoutedEventArgs e)
    {
        var draft = new RuleConfig { Name = "新规则", Enabled = true };
        // 编辑页保存时自行写回服务层并导航返回
        Frame.Navigate(typeof(RuleEditorPage), draft);
    }

    private void BtnEdit_Click(object sender, RoutedEventArgs e)
    {
        var rule = TagRule(sender);
        if (rule is null) return;
        // 编辑副本：保存才落库，取消不影响原规则（对齐老 UI 的编辑语义）
        var copy = CloneRule(rule);
        copy.Id = rule.Id;   // 编辑保持原 Id 不变（编辑页直接以该副本保存）
        Frame.Navigate(typeof(RuleEditorPage), copy);
    }

    private async void BtnCopy_Click(object sender, RoutedEventArgs e)
    {
        var rule = TagRule(sender);
        if (rule is null) return;
        var duplicate = CloneRule(rule);
        duplicate.Id = "";   // 置空 → SaveRule 生成新 Id
        duplicate.Name = rule.Name + " 副本";
        try
        {
            await Task.Run(() => _service.SaveRule(duplicate));
        }
        catch (Exception ex)
        {
            // async void 不捕获异常会直接逸出到 UI 同步上下文并杀死进程
            await new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("复制规则失败"),
                Content = ex.Message,
                CloseButtonText = L10n.Translate("关闭"),
            }.ShowAsync();
        }
    }

    private async void BtnTest_Click(object sender, RoutedEventArgs e)
    {
        var rule = TagRule(sender);
        if (rule is null) return;
        // rule.test 会同步跑完整条规则（含启动程序 / 服务控制），在 UI 线程上调用会冻结界面；
        // 若规则含「执行前向用户询问」条目，还会等到确认框超时（最长 60s）。
        // 超时时间由 IpcLauncherService 内部按请求类型延长，此处只需 await。
        try
        {
            await Task.Run(() => _service.TestRule(rule.Id));
        }
        catch (Exception ex)
        {
            await new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("测试规则失败"),
                Content = ex.Message,
                CloseButtonText = L10n.Translate("关闭"),
            }.ShowAsync();
        }
    }

    private async void BtnDelete_Click(object sender, RoutedEventArgs e)
    {
        var rule = TagRule(sender);
        if (rule is null) return;

        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate("确认删除"),
            Content = L10n.Translate($"确定删除规则「{rule.Name}」吗？\n此操作不可撤销。"),
            PrimaryButtonText = L10n.Translate("删除"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowAsync() == ContentDialogResult.Primary)
        {
            try
            {
                await Task.Run(() => _service.DeleteRule(rule.Id));
            }
            catch (Exception ex)
            {
                await new ContentDialog
                {
                    XamlRoot = XamlRoot,
                    Title = L10n.Translate("删除规则失败"),
                    Content = ex.Message,
                    CloseButtonText = L10n.Translate("关闭"),
                }.ShowAsync();
            }
        }
    }

    private async void RuleToggle_Toggled(object sender, RoutedEventArgs e)
    {
        if (sender is not ToggleSwitch ts) return;
        if (ts.DataContext is not RuleCardViewModel vm) return;
        // 防止初始化阶段/差分原地更新时误触发（IsOn 随绑定变化也会触发 Toggled）
        if (_suppressToggle) return;
        if (ts.IsOn == vm.Rule.Enabled) return;
        vm.Rule.Enabled = ts.IsOn;
        try
        {
            await Task.Run(() => _service.SaveRule(vm.Rule));
        }
        catch (Exception ex)
        {
            // 先回滚模型再回滚开关，否则开关回写再次触发 Toggled 时会重复保存并弹两次错误框
            bool original = !ts.IsOn;
            vm.Rule.Enabled = original;
            ts.IsOn = original;
            await new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("保存规则失败"),
                Content = ex.Message,
                CloseButtonText = L10n.Translate("关闭"),
            }.ShowAsync();
        }
    }

    private static RuleConfig? TagRule(object sender) =>
        (sender as FrameworkElement)?.Tag as RuleConfig;

    /// <summary>
    /// 深拷贝规则（编辑 / 复制共用）。必须逐字段覆盖全部模型字段：
    /// 漏一个字段，编辑后保存就会把该字段静默清回默认值。
    /// （此前漏了 Exclusions、Enabled、AskUser 以及属性匹配条件的全部字段。）
    /// </summary>
    private static RuleConfig CloneRule(RuleConfig rule)
    {
        var copy = new RuleConfig
        {
            Id = rule.Id,
            Name = rule.Name,
            Description = rule.Description,
            Enabled = rule.Enabled,
            Priority = rule.Priority,
            Conditions = CloneGroup(rule.Conditions),
            Exclusions = CloneGroup(rule.Exclusions),
            Disconnect = CloneDisconnect(rule.Disconnect),
            Execution = rule.Execution is null ? new ExecutionPolicy() : new ExecutionPolicy
            {
                TriggerDelayMs = rule.Execution.TriggerDelayMs,
                CooldownMs = rule.Execution.CooldownMs,
                ReconnectGraceMs = rule.Execution.ReconnectGraceMs,
                MaxTriggers = rule.Execution.MaxTriggers,
                TimeWindowEnabled = rule.Execution.TimeWindowEnabled,
                TimeWindowStart = rule.Execution.TimeWindowStart,
                TimeWindowEnd = rule.Execution.TimeWindowEnd,
                DaysMask = rule.Execution.DaysMask,
            },
        };
        copy.Applications.AddRange(rule.Applications.Select(CloneApp));
        copy.Services.AddRange(rule.Services.Select(CloneSvc));
        return copy;
    }

    private static DisconnectPolicy CloneDisconnect(DisconnectPolicy? d) => d is null
        ? new DisconnectPolicy()
        : new DisconnectPolicy
        {
            Action = d.Action,
            GracePeriodMs = d.GracePeriodMs,
            ForceTerminate = d.ForceTerminate,
            CustomApplicationId = d.CustomApplicationId,
            CustomDelayMs = d.CustomDelayMs,
        };

    public static ServiceActionConfig CloneSvc(ServiceActionConfig s) => new()
    {
        Name = s.Name, DisplayName = s.DisplayName,
        Enabled = s.Enabled, AskUser = s.AskUser,
        ConnectAction = s.ConnectAction, DisconnectAction = s.DisconnectAction,
    };

    public static ApplicationConfig CloneApp(ApplicationConfig a) => new()
    {
        Id = a.Id, Enabled = a.Enabled, AskUser = a.AskUser,
        Name = a.Name, Path = a.Path,
        WorkingDirectory = a.WorkingDirectory, Arguments = a.Arguments,
        InstancePolicy = a.InstancePolicy, StartupDelayMs = a.StartupDelayMs,
        Minimize = a.Minimize, Hidden = a.Hidden,
        WaitForProcess = a.WaitForProcess, RunAsAdmin = a.RunAsAdmin,
        SourceStartupName = a.SourceStartupName,
        SourceStartupLocation = a.SourceStartupLocation,
        SourceStartupCategoryInt = a.SourceStartupCategoryInt,
        SourceStartupIsHklm = a.SourceStartupIsHklm,
        Disconnect = CloneDisconnect(a.Disconnect),
    };

    public static ConditionGroup CloneGroup(ConditionGroup g) => new()
    {
        Logic = g.Logic,
        Children = g.Children.Select(CloneNode).ToList(),
    };

    private static MatchPattern ClonePattern(MatchPattern? p) => p is null
        ? new MatchPattern()
        : new MatchPattern { Mode = p.Mode, Pattern = p.Pattern };

    private static ConditionNode CloneNode(ConditionNode n) => n.IsGroup
        ? new ConditionNode
        {
            IsGroup = true,
            Enabled = n.Enabled,
            Group = CloneGroup(n.Group),
        }
        : new ConditionNode
        {
            Enabled = n.Enabled,
            DeviceId = n.DeviceId,
            State = n.State,
            // 启动策略随规则条件保存：漏拷会在「编辑保存 / 复制规则」时被静默重置为
            // Inherit（开机补触发一次），用户设置的「仅快照 / 模拟刚插入」全部丢失。
            StartupPolicy = n.StartupPolicy,
            Category = n.Category,
            Type = n.Type,
            Name = ClonePattern(n.Name),
            PropertyKey = n.PropertyKey,
            Property = ClonePattern(n.Property),
        };
}

/// <summary>规则卡片的展示视图模型（条件/程序/断开摘要 + 实时状态）。可原位更新。</summary>
public class RuleCardViewModel : INotifyPropertyChanged
{
    public RuleConfig Rule { get; }

    private readonly ILauncherService _service;

    public RuleCardViewModel(RuleConfig rule, ILauncherService service)
    {
        Rule = rule;
        _service = service;
    }

    /// <summary>
    /// 用最新解析结果原位刷新（保留 Rule 实例身份，按钮 Tag 绑定不失效）。
    /// </summary>
    public void Update(RuleCardViewModel src)
    {
        var s = src.Rule;
        Rule.Name = s.Name;
        Rule.Description = s.Description;
        Rule.Priority = s.Priority;
        Rule.Conditions = s.Conditions;
        Rule.Exclusions = s.Exclusions;
        Rule.Applications = s.Applications;
        Rule.Services = s.Services;
        Rule.Disconnect = s.Disconnect;
        Rule.Execution = s.Execution;
        // 放在最后：Enabled 变化触发开关控件回写 IsOn，进而触发 RuleToggle_Toggled，
        // 此时 Rule 其它字段已是新值；Handle 中会用当前 _suppressToggle 屏蔽回写。
        Rule.Enabled = s.Enabled;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Enabled)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Name)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(StatusText)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(StatusBrush)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ConditionSummary)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(AppSummary)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(DisconnectSummaryText)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs("Rule"));
    }

    public string Name => Rule.Name;
    public bool Enabled => Rule.Enabled;

    public string StatusText => EnumText.RuleStatus(_service.GetRuleStatus(Rule.Id));

    public Brush StatusBrush => EnumText.RuleStatusColor(_service.GetRuleStatus(Rule.Id));

    public string ConditionSummary => L10n.Translate(
        Rule.Conditions.Children.Count == 0 ? "（无条件）" : RuleDisplay.ConditionSummary(Rule.Conditions));

    public string AppSummary => Rule.Applications.Count switch
    {
        0 => L10n.Translate("未绑定程序"),
        1 => L10n.Translate("程序: ") + Rule.Applications[0].Name,
        _ => L10n.Translate($"程序: {Rule.Applications.Count} 个"),
    };

    public string DisconnectSummaryText => L10n.Translate(RuleDisplay.DisconnectSummary(Rule));

    // 属性变化统一由 Update 用空属性名整行刷新；PropertyChanged 保留给 XAML 绑定。
    public event PropertyChangedEventHandler? PropertyChanged;
}
