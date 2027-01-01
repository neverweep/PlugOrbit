using System.ComponentModel;
using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using WinRT.Interop;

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
    /// <summary>场景下拉当前项（场景 Id），空 = 未选。</summary>
    private List<SceneConfig> _scenes = new();
    private string _selectedSceneId = "";
    private bool _sceneLoading;
    // IPC 刷新可能乱序返回（例如快速输入搜索词时），只应用最后一次请求的结果。
    private int _refreshVersion;

    public RulePage()
    {
        InitializeComponent();
        RuleList.ItemsSource = _rows;
        Loaded += (s, e) =>
        {
            _service.StateChanged += Refresh;
            _service.ScenesChanged += ReloadScenes;
            ReloadScenes();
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
        Unloaded += (s, e) =>
        {
            _service.StateChanged -= Refresh;
            _service.ScenesChanged -= ReloadScenes;
        };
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
        var version = Interlocked.Increment(ref _refreshVersion);
        // 筛选条件必须在 UI 线程读控件
        var stateFilter = (CmbState.SelectedItem as ComboBoxItem)?.Tag as string ?? "all";
        var keyword = TxtSearch?.Text?.Trim() ?? string.Empty;

        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.GetRules(),
            rules =>
            {
                if (version != Volatile.Read(ref _refreshVersion)) return;
                IEnumerable<RuleConfig> q = rules;
                if (stateFilter == "enabled") q = q.Where(r => r.Enabled);
                else if (stateFilter == "disabled") q = q.Where(r => !r.Enabled);
                if (keyword.Length > 0)
                {
                    q = q.Where(r => r.Name.Contains(keyword, StringComparison.OrdinalIgnoreCase) ||
                                     r.Description.Contains(keyword, StringComparison.OrdinalIgnoreCase));
                }

                var shown = q.ToList();
                // 冲突提示（审计 1.15）：基于「全部规则」判断——同一程序（小写完整路径）
                // 被多条启用规则绑定，运行时会互相争抢该程序实例（先启动者胜，后启动者
                // 按实例策略处理）。仅提示不阻止；禁用规则不参与冲突判断。
                var conflicts = ComputeAppConflicts(rules);
                var rows = shown.Select(r => new RuleCardViewModel(r, _service,
                    conflicts.TryGetValue(r.Id, out var c) ? c : string.Empty)).ToList();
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
                // 副标题只表达「共有多少条 / 已启用多少条 / 当前显示多少条」，为空时留白（空态给出引导）
                TxtCount.Text = rules.Count == 0
                    ? string.Empty
                    : L10n.Translate($"共 {rules.Count} 条规则 · {rules.Count(r => r.Enabled)} 条已启用"
                                     + (shown.Count != rules.Count ? $" · 显示 {shown.Count} 条" : string.Empty));
                // 空态区分「一条规则都没有」与「筛选后为空」，避免与筛选条件混淆
                TxtNoRule.Text = L10n.Translate(rules.Count == 0
                    ? "暂无规则，点击「新建规则」开始创建"
                    : "没有符合筛选条件的规则");
                TxtNoRule.Visibility = shown.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
            },
            ex =>
            {
                if (version != Volatile.Read(ref _refreshVersion)) return;
                TxtCount.Text = L10n.Translate("规则暂时无法读取：" + ex.Message);
            });
    }

    // ---------------------------------------------------------------- 冲突提示

    /// <summary>
    /// 计算「同一程序被多条启用规则绑定」的冲突提示（静态配置冲突）。
    /// 返回：规则 Id -> 冲突说明（如「程序「Notepad」也与规则「X」绑定」）。
    /// 只统计启用且启用的程序条目（enabled），路径按小写比较；仅提示不阻止。
    /// </summary>
    private static Dictionary<string, string> ComputeAppConflicts(IReadOnlyList<RuleConfig> rules)
    {
        // exe 路径（小写） -> 绑定该程序的启用规则名称列表
        var byExe = new Dictionary<string, List<string>>(StringComparer.OrdinalIgnoreCase);
        foreach (var r in rules)
        {
            if (!r.Enabled) continue;
            foreach (var a in r.Applications)
            {
                if (!a.Enabled || string.IsNullOrWhiteSpace(a.Path)) continue;
                var key = a.Path.Trim().ToLowerInvariant();
                if (!byExe.TryGetValue(key, out var list)) byExe[key] = list = new List<string>();
                if (!list.Contains(r.Name)) list.Add(r.Name);
            }
        }
        var result = new Dictionary<string, string>();
        foreach (var r in rules)
        {
            if (!r.Enabled) continue;
            var hits = new List<string>();
            foreach (var a in r.Applications)
            {
                if (!a.Enabled || string.IsNullOrWhiteSpace(a.Path)) continue;
                var key = a.Path.Trim().ToLowerInvariant();
                if (!byExe.TryGetValue(key, out var owners) || owners.Count < 2) continue;
                var others = owners.Where(n => n != r.Name).ToList();
                if (others.Count == 0) continue;
                var appName = string.IsNullOrWhiteSpace(a.Name) ? a.Path : a.Name;
                var sep = L10n.Translate("、");
                hits.Add(L10n.Translate($"程序「{appName}」还与规则「{string.Join(sep, others)}」绑定"));
            }
            if (hits.Count > 0)
                result[r.Id] = string.Join("；", hits.Distinct());
        }
        return result;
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
            await dialog.ShowDialogAsync();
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
            await dialog.ShowDialogAsync();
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
            }.ShowDialogAsync();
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
            }.ShowDialogAsync();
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
        if (await dialog.ShowDialogAsync() == ContentDialogResult.Primary)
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
                }.ShowDialogAsync();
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
            }.ShowDialogAsync();
        }
    }

    private static RuleConfig? TagRule(object sender) =>
        (sender as FrameworkElement)?.Tag as RuleConfig;

    // ---------------------------------------------------------------- 场景（互斥启用一组规则）

    /// <summary>加载场景下拉（后台取数，回到 UI 线程填充）。</summary>
    private void ReloadScenes()
    {
        PlugOrbit.Helpers.UiRefresh.Post(
            DispatcherQueue,
            () => _service.GetScenes(),
            scenes =>
            {
                _sceneLoading = true;
                try
                {
                    _scenes = scenes.ToList();
                    CmbScene.Items.Clear();
                    foreach (var s in _scenes)
                        CmbScene.Items.Add(new ComboBoxItem
                        {
                            // 场景名是用户数据，不能用整串片段替换（会把名字里的全角标点也改写）：
                            // 用本地化格式串拼接名称与规则条数。
                            Content = string.Format(L10n.T("Scene.ItemFmt", "{0}（{1} 条）"),
                                                     s.Name, s.RuleIds.Count),
                            Tag = s.Id,
                        });
                    var idx = _scenes.FindIndex(s => s.Id == _selectedSceneId);
                    CmbScene.SelectedIndex = idx >= 0 ? idx : (_scenes.Count > 0 ? 0 : -1);
                    if (idx < 0 && _scenes.Count > 0) _selectedSceneId = _scenes[0].Id;
                }
                finally
                {
                    _sceneLoading = false;
                }
            },
            _ => { /* 场景读取失败不影响规则列表使用 */ });
    }

    private SceneConfig? SelectedScene()
    {
        if (CmbScene.SelectedItem is ComboBoxItem item && item.Tag is string id)
            return _scenes.FirstOrDefault(s => s.Id == id);
        return null;
    }

    private void Scene_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_sceneLoading) return;
        if (CmbScene.SelectedItem is ComboBoxItem item && item.Tag is string id)
            _selectedSceneId = id;
    }

    private async void BtnSceneApply_Click(object sender, RoutedEventArgs e)
    {
        var scene = SelectedScene();
        if (scene is null)
        {
            await ShowInfo(L10n.T("Scene.None", "未选择场景"), L10n.T("Scene.NoneBody", "请先在下拉框中选择一个场景。"));
            return;
        }
        try
        {
            var err = await Task.Run(() => _service.ApplyScene(scene.Id));
            if (err.Length > 0)
                await ShowInfo(L10n.T("Scene.ApplyFail", "应用场景失败"), err);
            else
                Refresh();
        }
        catch (Exception ex)
        {
            await ShowInfo(L10n.T("Scene.ApplyFail", "应用场景失败"), ex.Message);
        }
    }

    private async void BtnSceneNew_Click(object sender, RoutedEventArgs e)
    {
        var name = await PromptText(L10n.T("Scene.NewTitle", "新建场景"),
            L10n.T("Scene.NewBody", "场景将保存当前已启用的规则（场景内规则启用，其余禁用）。"), "");
        if (name is null) return;
        if (string.IsNullOrWhiteSpace(name))
        {
            await ShowInfo(L10n.T("Scene.NameEmpty", "场景名称不能为空"), "");
            return;
        }
        var enabled = await Task.Run(() => _service.GetRules().Where(r => r.Enabled).Select(r => r.Id).ToList());
        var scene = new SceneConfig { Name = name.Trim(), RuleIds = enabled };
        var (saved, err) = await Task.Run(() => _service.SaveScene(scene, true));
        if (saved is null || err.Length > 0)
        {
            await ShowInfo(L10n.T("Scene.SaveFail", "保存场景失败"), err);
            return;
        }
        _selectedSceneId = saved.Id;
        ReloadScenes();
        Refresh();
    }

    private async void BtnSceneEdit_Click(object sender, RoutedEventArgs e)
    {
        var scene = SelectedScene();
        if (scene is null)
        {
            await ShowInfo(L10n.T("Scene.None", "未选择场景"), L10n.T("Scene.NoneBody", "请先在下拉框中选择一个场景。"));
            return;
        }
        var rules = await Task.Run(() => _service.GetRules());
        if (rules.Count == 0)
        {
            await ShowInfo(L10n.T("Scene.RulesEmpty", "暂无规则，请先创建规则。"), "");
            return;
        }
        var listPanel = new StackPanel { Spacing = 8 };
        var checks = new List<CheckBox>();
        foreach (var r in rules)
        {
            var cb = new CheckBox
            {
                Content = r.Name,
                IsChecked = scene.RuleIds.Contains(r.Id),
                Tag = r.Id,
            };
            checks.Add(cb);
            listPanel.Children.Add(cb);
        }
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.T("Scene.EditTitle", "编辑场景规则"),
            Content = new ScrollViewer { Content = listPanel, MaxHeight = 360 },
            PrimaryButtonText = L10n.T("Scene.Save", "保存"),
            CloseButtonText = L10n.T("Scene.Cancel", "取消"),
            DefaultButton = ContentDialogButton.Primary,
        };
        if (await dialog.ShowDialogAsync() != ContentDialogResult.Primary) return;
        scene.RuleIds = checks.Where(c => c.IsChecked == true)
            .Select(c => c.Tag as string ?? "")
            .Where(id => id.Length > 0).ToList();
        var (saved, err) = await Task.Run(() => _service.SaveScene(scene, false));
        if (saved is null || err.Length > 0)
        {
            await ShowInfo(L10n.T("Scene.SaveFail", "保存场景失败"), err);
            return;
        }
        ReloadScenes();
    }

    private async void BtnSceneRename_Click(object sender, RoutedEventArgs e)
    {
        var scene = SelectedScene();
        if (scene is null)
        {
            await ShowInfo(L10n.T("Scene.None", "未选择场景"), L10n.T("Scene.NoneBody", "请先在下拉框中选择一个场景。"));
            return;
        }
        var name = await PromptText(L10n.T("Scene.RenameTitle", "重命名场景"), scene.Name, scene.Name);
        if (name is null) return;
        if (string.IsNullOrWhiteSpace(name))
        {
            await ShowInfo(L10n.T("Scene.NameEmpty", "场景名称不能为空"), "");
            return;
        }
        scene.Name = name.Trim();
        var (saved, err) = await Task.Run(() => _service.SaveScene(scene, false));
        if (saved is null || err.Length > 0)
        {
            await ShowInfo(L10n.T("Scene.SaveFail", "保存场景失败"), err);
            return;
        }
        _selectedSceneId = saved.Id;
        ReloadScenes();
    }

    private async void BtnSceneDelete_Click(object sender, RoutedEventArgs e)
    {
        var scene = SelectedScene();
        if (scene is null)
        {
            await ShowInfo(L10n.T("Scene.None", "未选择场景"), L10n.T("Scene.NoneBody", "请先在下拉框中选择一个场景。"));
            return;
        }
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.T("Scene.DeleteTitle", "确认删除场景"),
            Content = string.Format(L10n.T("Scene.DeleteBody", "确定删除场景「{0}」吗？规则本身不受影响。"), scene.Name),
            PrimaryButtonText = L10n.T("Scene.Delete", "删除"),
            CloseButtonText = L10n.T("Scene.Cancel", "取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowDialogAsync() != ContentDialogResult.Primary) return;
        var err = await Task.Run(() => _service.DeleteScene(scene.Id));
        if (err.Length > 0)
        {
            await ShowInfo(L10n.T("Scene.DeleteFail", "删除场景失败"), err);
            return;
        }
        if (_selectedSceneId == scene.Id) _selectedSceneId = "";
        ReloadScenes();
    }

    // ---------------------------------------------------------------- 单条规则导出 / 导入

    private async void BtnExport_Click(object sender, RoutedEventArgs e)
    {
        var rule = TagRule(sender);
        if (rule is null) return;
        var (json, err) = await Task.Run(() => _service.ExportRuleJson(rule.Id));
        if (json is null || err.Length > 0)
        {
            await ShowInfo(L10n.T("Rule.ExportFail", "导出规则失败"), err);
            return;
        }
        try
        {
            var picker = new Windows.Storage.Pickers.FileSavePicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
            picker.SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.DocumentsLibrary;
            var safeName = string.Join("_", rule.Name.Split(System.IO.Path.GetInvalidFileNameChars()));
            picker.SuggestedFileName = "PlugOrbit-rule-" + (safeName.Length == 0 ? rule.Id : safeName);
            picker.FileTypeChoices.Add(L10n.T("Rule.JsonFile", "JSON 文件"), new List<string> { ".json" });
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;
            await Windows.Storage.FileIO.WriteTextAsync(file, json);
        }
        catch (Exception ex)
        {
            await ShowInfo(L10n.T("Rule.ExportFail", "导出规则失败"), ex.Message);
        }
    }

    private async void BtnImport_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new Windows.Storage.Pickers.FileOpenPicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
            picker.SuggestedStartLocation = Windows.Storage.Pickers.PickerLocationId.DocumentsLibrary;
            picker.FileTypeFilter.Add(".json");
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;
            var json = await Windows.Storage.FileIO.ReadTextAsync(file);
            var (rule, err) = await Task.Run(() => _service.ImportRuleJson(json));
            if (rule is null || err.Length > 0)
            {
                await ShowInfo(L10n.T("Rule.ImportFail", "导入规则失败"), err);
                return;
            }
            await ShowInfo(L10n.T("Rule.ImportDone", "导入规则成功"),
                string.Format(L10n.T("Rule.ImportDoneBody", "已导入规则「{0}」。"), rule.Name));
            Refresh();
        }
        catch (Exception ex)
        {
            await ShowInfo(L10n.T("Rule.ImportFail", "导入规则失败"), ex.Message);
        }
    }

    private async Task ShowInfo(string title, string body)
    {
        await new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = title,
            Content = body,
            CloseButtonText = L10n.Translate("关闭"),
        }.ShowDialogAsync();
    }

    /// <summary>单行文本输入对话框：返回输入内容；取消返回 null。</summary>
    private async Task<string?> PromptText(string title, string placeholder, string initial)
    {
        var box = new TextBox
        {
            Text = initial,
            PlaceholderText = placeholder,
            Style = (Style)Application.Current.Resources["HlTextBox"],
        };
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = title,
            Content = box,
            PrimaryButtonText = L10n.Translate("确定"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Primary,
        };
        return await dialog.ShowDialogAsync() == ContentDialogResult.Primary ? box.Text : null;
    }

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
            NotifyOnExecution = rule.NotifyOnExecution,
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
        foreach (var a in rule.Applications) copy.Applications.Add(CloneApp(a));
        foreach (var s in rule.Services) copy.Services.Add(CloneSvc(s));
        // 动作与流程控制：漏拷会让编辑保存 / 复制规则时链项被静默清空
        foreach (var st in rule.ActionSteps) copy.ActionSteps.Add(CloneStep(st));
        copy.StartChain.Parallel = rule.StartChain.Parallel;
        copy.StopChain.Parallel = rule.StopChain.Parallel;
        foreach (var it in rule.StopChain.Items) copy.StopChain.Items.Add(CloneChainItem(it));
        return copy;
    }

    /// <summary>深拷贝动作链步骤（全部字段）。</summary>
    public static Models.ActionStep CloneStep(Models.ActionStep s) => new()
    {
        Kind = s.Kind,
        Enabled = s.Enabled,
        DelayMs = s.DelayMs,
        TargetRuleId = s.TargetRuleId,
        TargetApplicationId = s.TargetApplicationId,
        TargetServiceName = s.TargetServiceName,
        ServiceStart = s.ServiceStart,
        ServiceWaitForState = s.ServiceWaitForState,
        ServiceTargetState = s.ServiceTargetState,
        ServiceWaitTimeoutMs = s.ServiceWaitTimeoutMs,
        ServiceStartType = s.ServiceStartType,
        FileOp = s.FileOp,
        FileSource = s.FileSource,
        FileDestination = s.FileDestination,
        FileOverwrite = s.FileOverwrite,
        FileCreateDirs = s.FileCreateDirs,
        CommandLine = s.CommandLine,
        WorkingDirectory = s.WorkingDirectory,
        WaitCompletion = s.WaitCompletion,
        TimeoutMs = s.TimeoutMs,
        CaptureOutput = s.CaptureOutput,
        UsePowerShell = s.UsePowerShell,
        AudioEndpointId = s.AudioEndpointId,
        AudioRender = s.AudioRender,
        AudioMute = s.AudioMute,
        AudioVolumePercent = s.AudioVolumePercent,
        AskUser = s.AskUser,
    };

    /// <summary>深拷贝统一执行链项（程序 / 服务 / 动作 / 流程控制）。</summary>
    public static Models.ChainItem CloneChainItem(Models.ChainItem it) =>
        System.Text.Json.JsonSerializer.Deserialize<Models.ChainItem>(
            System.Text.Json.JsonSerializer.Serialize(it)) ?? new Models.ChainItem();

    /// <summary>深拷贝事件源条件（进程 / 窗口 / 定时）。</summary>
    private static Models.EventSourceCondition CloneSource(Models.EventSourceCondition? s) => s is null
        ? new Models.EventSourceCondition()
        : new Models.EventSourceCondition
        {
            Type = s.Type,
            Process = ClonePattern(s.Process),
            ProcessEvent = s.ProcessEvent,
            WindowTitle = ClonePattern(s.WindowTitle),
            WindowClass = ClonePattern(s.WindowClass),
            WindowEvent = s.WindowEvent,
            ScheduleMinute = s.ScheduleMinute,
            ScheduleDaysMask = s.ScheduleDaysMask,
            // 第 4 轮续：电源/会话字段；第 5 轮续：服务字段
            PowerCond = s.PowerCond,
            BatteryPercent = s.BatteryPercent,
            SessionCond = s.SessionCond,
            ServiceName = s.ServiceName,
            ServiceCond = s.ServiceCond,
        };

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
            // 设备类型专有设置（专有条件）也必须完整拷贝，否则编辑保存 / 复制规则时
            // 无线网卡 / 有线链路 / 设备数量等条件会被静默重置为 None。
            Specific = n.Specific,
            LinkConnected = n.LinkConnected,
            WifiMode = n.WifiMode,
            Ssid = ClonePattern(n.Ssid),
            CountOp = n.CountOp,
            CountValue = n.CountValue,
            // v3 事件源条件：进程/窗口/定时字段同样必须完整拷贝
            Source = CloneSource(n.Source),
        };
}

/// <summary>规则卡片的展示视图模型（条件/程序/断开摘要 + 实时状态）。可原位更新。</summary>
public class RuleCardViewModel : INotifyPropertyChanged
{
    public RuleConfig Rule { get; }

    private readonly ILauncherService _service;

    // 冲突提示（静态配置冲突：同一程序被多条启用规则绑定）——由列表页在构造时注入，
    // 空串 = 无冲突。与运行时 ProcessCoordinator 的「多规则共享保护」不同：那是
    // 协调器在断开时避免误关他规则程序；这里提示的是「两条规则同时会启动同一程序」。
    public string ConflictText { get; private set; } = string.Empty;

    public RuleCardViewModel(RuleConfig rule, ILauncherService service, string conflictText = "")
    {
        Rule = rule;
        _service = service;
        ConflictText = conflictText ?? string.Empty;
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
        Rule.NotifyOnExecution = s.NotifyOnExecution;
        Rule.Conditions = s.Conditions;
        Rule.Exclusions = s.Exclusions;
        Rule.StartChain = s.StartChain;
        Rule.StopChain = s.StopChain;
        Rule.Disconnect = s.Disconnect;
        Rule.Execution = s.Execution;
        // 放在最后：Enabled 变化触发开关控件回写 IsOn，进而触发 RuleToggle_Toggled，
        // 此时 Rule 其它字段已是新值；Handle 中会用当前 _suppressToggle 屏蔽回写。
        Rule.Enabled = s.Enabled;
        ConflictText = src.ConflictText;
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Enabled)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(Name)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(StatusText)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(StatusBrush)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ConditionSummary)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ConditionToolTip)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(AppSummary)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(DisconnectSummaryText)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ActionSummary)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ActionSummaryVisible)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ConflictText)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(nameof(ConflictVisible)));
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs("Rule"));
    }

    public Visibility ConflictVisible =>
        ConflictText.Length == 0 ? Visibility.Collapsed : Visibility.Visible;

    public string Name => Rule.Name;
    public bool Enabled => Rule.Enabled;

    public string StatusText => EnumText.RuleStatus(_service.GetRuleStatus(Rule.Id));

    public Brush StatusBrush => EnumText.RuleStatusColor(_service.GetRuleStatus(Rule.Id));

    public string ConditionSummary => L10n.Translate(
        Rule.Conditions.Children.Count == 0 ? "（无条件）" : RuleDisplay.ConditionSummary(Rule.Conditions));

    /// <summary>触发条件中涉及的实际设备名（原始 DeviceId），悬停显示。</summary>
    public string ConditionToolTip => RuleDisplay.ConditionGroupToolTip(Rule.Conditions);

    public string AppSummary => Rule.Applications.Count switch
    {
        0 => L10n.Translate("未绑定程序"),
        1 => L10n.Translate("程序: ") + Rule.Applications[0].Name,
        _ => L10n.Translate($"程序: {Rule.Applications.Count} 个"),
    };

    public string DisconnectSummaryText => L10n.Translate(RuleDisplay.DisconnectSummary(Rule));

    /// <summary>动作链摘要（无启用步骤时为空）。</summary>
    public string ActionSummary => L10n.Translate(RuleDisplay.ActionStepsSummary(Rule));

    public Visibility ActionSummaryVisible =>
        ActionSummary.Length == 0 ? Visibility.Collapsed : Visibility.Visible;

    // 属性变化统一由 Update 用空属性名整行刷新；PropertyChanged 保留给 XAML 绑定。
    public event PropertyChangedEventHandler? PropertyChanged;
}
