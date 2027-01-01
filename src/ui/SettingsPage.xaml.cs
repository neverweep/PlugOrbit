using PlugOrbit.Helpers;
using PlugOrbit.Models;
using PlugOrbit.Services;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace PlugOrbit;

/// <summary>
/// 设置页：四个分区（常规 / 外观与监控 / 日志 / 数据与维护）。
/// 对齐老 UI（SettingsPage.cpp）语义：全部编辑先落工作副本 draft_，
/// 「保存设置」才落盘并触发副作用，「放弃更改」回滚；主题下拉即时生效并落盘
/// （daemon 持有托盘菜单配色，主题必须同步写进 daemon 配置，托盘与主窗口才会一致）。
/// </summary>
public sealed partial class SettingsPage : Page
{
    /// <summary>
    /// 必须用与其它页面同一个服务实例。
    ///
    /// 这里原本硬编码 DemoLauncherService.Instance —— 那是内存里的假实现，
    /// SaveSettings 只把对象赋给一个字段、根本不写盘，于是「日志等级/保留天数」
    /// 改完点保存看似成功（状态栏还显示「设置已保存」），重进页面又回到旧值，
    /// 因为真正的 daemon 配置从未被写入。切换到共享服务后走 IPC settings.set，
    /// 由 daemon 落盘并生效。
    /// </summary>
    private readonly ILauncherService _service = LauncherServiceProvider.Shared;

    /// <summary>配置文件所在目录：exe 同级的 config/（与 daemon ConfigManager 一致，按程序目录而非当前工作目录）。</summary>
    private static string ConfigDir => AppPaths.ConfigDir;

    /// <summary>日志默认目录：exe 同级的 logs/（与 daemon Logger::initialize 空值语义一致）。</summary>
    private static string DefaultLogDir => AppPaths.LogsDir;

    private Settings _draft = new();
    private bool _dirty;
    private bool _syncing;
    private bool _elevBusy;   // 提权操作进行中，抑制开关事件重入
    private readonly SemaphoreSlim _themeSaveLock = new(1, 1);   // 串行化主题落盘，避免快速切换乱序

    public SettingsPage()
    {
        InitializeComponent();
        // 数值框内容变化即标记脏
        TxtUsbDebounce.TextChanged += MarkDirty;
        TxtBtDebounce.TextChanged += MarkDirty;
        TxtDisplayDebounce.TextChanged += MarkDirty;
        TxtPnpDebounce.TextChanged += MarkDirty;
        TxtStableCount.TextChanged += MarkDirty;
        TxtDupSuppress.TextChanged += MarkDirty;
        TxtLogRetention.TextChanged += MarkDirty;
        TxtLogMaxSize.TextChanged += MarkDirty;
        ChkAutoStart.Checked += MarkDirty;
        ChkAutoStart.Unchecked += MarkDirty;
        ChkMinTrayStart.Checked += MarkDirty;
        ChkMinTrayStart.Unchecked += MarkDirty;
        ChkMinTrayClose.Checked += MarkDirty;
        ChkMinTrayClose.Unchecked += MarkDirty;
        ChkEnableLogging.Checked += MarkDirty;
        ChkEnableLogging.Unchecked += MarkDirty;
        ChkNotifySuccess.Checked += MarkDirty;
        ChkNotifySuccess.Unchecked += MarkDirty;
        ChkNotifyFailure.Checked += MarkDirty;
        ChkNotifyFailure.Unchecked += MarkDirty;
        CmbLogLevel.SelectionChanged += (s, e) => MarkDirty(s, e);
        CmbTheme.SelectionChanged += (s, e) => { /* 主题单独处理（即时预览） */ };
        // 「以管理员运行」不属于 daemon 配置草稿：计划任务的存在就是状态，
        // 立即生效（可能触发重启），不走「保存设置」落盘流程；事件绑定在 XAML。
    }

    protected override void OnNavigatedTo(Microsoft.UI.Xaml.Navigation.NavigationEventArgs e)
    {
        base.OnNavigatedTo(e);
        // 无未保存修改时跟随配置文件刷新（对齐老 UI 的 refresh 语义）
        if (!_dirty) LoadDraft();
    }

    private void MarkDirty(object sender, object e)
    {
        if (_syncing) return;
        ReadControlsIntoDraft();
        SetDirty(true);
    }

    private void SetDirty(bool dirty)
    {
        _dirty = dirty;
        BtnSave.IsEnabled = dirty;
        BtnRevert.IsEnabled = dirty;
        TxtStatus.Text = L10n.Translate(dirty ? "有未保存的修改" : "设置已与配置文件同步");
    }

    // ---------------------------------------------------------------- 草稿 ↔ 控件

    private void LoadDraft()
    {
        _draft = Clone(_service.GetSettings());
        SyncControls();
        SetDirty(false);
    }

    private void SyncControls()
    {
        _syncing = true;
        ChkAutoStart.IsChecked = _draft.StartWithWindows;
        ChkMinTrayStart.IsChecked = _draft.MinimizeToTrayOnStart;
        ChkMinTrayClose.IsChecked = _draft.MinimizeToTrayOnClose;
        CmbTheme.SelectedIndex = _draft.Theme switch { "light" => 1, "dark" => 2, _ => 0 };
        TxtUsbDebounce.Text = _draft.UsbDebounceMs.ToString();
        TxtBtDebounce.Text = _draft.BluetoothDebounceMs.ToString();
        TxtDisplayDebounce.Text = _draft.DisplayDebounceMs.ToString();
        TxtPnpDebounce.Text = _draft.PnpDebounceMs.ToString();
        TxtStableCount.Text = _draft.StateStableCount.ToString();
        TxtDupSuppress.Text = _draft.DuplicateSuppressMs.ToString();
        ChkEnableLogging.IsChecked = _draft.EnableLogging;
        TglNotifications.IsOn = _draft.NotificationsEnabled;
        ChkNotifySuccess.IsChecked = _draft.NotifyOnSuccess;
        ChkNotifyFailure.IsChecked = _draft.NotifyOnFailure;
        CmbLogLevel.SelectedIndex = Math.Clamp(_draft.LogLevel, 0, 3);
        TxtLogRetention.Text = _draft.LogRetentionDays.ToString();
        TxtLogMaxSize.Text = _draft.LogMaxFileSizeKb.ToString();

        // 日志等级与保留天数始终可编辑。
        //
        // 这里原本写着 IsEnabled = _draft.EnableLogging，而 EnableLogging 默认 false
        // （「日志默认关闭」是刻意的默认值），于是默认状态下这两项永远是灰的，
        // 用户想设定「一旦开日志就保留几天、记到什么级别」根本点不进去 ——
        // 默认值把配置项锁死了，这是可用性缺陷，不是防误操作。
        // 策略值和开关本来就是两件事：可以先调好策略，再决定何时打开开关。
        CmbLogLevel.IsEnabled = true;
        TxtLogRetention.IsEnabled = true;
        // 日志目录为空 = 默认目录（exe 同级的 logs\），与 daemon Logger 的语义一致。
        // 以前这里错误地显示成 ConfigDir（config），看起来像日志写在配置目录里。
        TxtLogDir.Text = string.IsNullOrEmpty(_draft.LogDirectory)
            ? DefaultLogDir : _draft.LogDirectory;
        // 语言随设置存放在 config\rules.json；草稿为空时回退读取文件，兼容旧配置无此字段。
        var lang = string.IsNullOrEmpty(_draft.Language) ? L10n.SelectedLanguage : _draft.Language;
        CmbLanguage.SelectedIndex = Math.Max(0,
            CmbLanguage.Items.Cast<ComboBoxItem>().ToList().FindIndex(item =>
                string.Equals(item.Tag as string, lang, StringComparison.OrdinalIgnoreCase)));
        // 提权状态在每次进入页面时实测查询（任务可能被用户在系统里手动删除）
        TglRunAsAdmin.IsOn = Elevation.IsAdminLaunchActive;
        TxtAdminCaption.Text = AdminCaption();
        _syncing = false;
    }

    private void ReadControlsIntoDraft()
    {
        _draft.StartWithWindows = ChkAutoStart.IsChecked == true;
        _draft.MinimizeToTrayOnStart = ChkMinTrayStart.IsChecked == true;
        _draft.MinimizeToTrayOnClose = ChkMinTrayClose.IsChecked == true;
        _draft.Theme = CmbTheme.SelectedIndex switch { 1 => "light", 2 => "dark", _ => "system" };
        _draft.UsbDebounceMs = Parse(TxtUsbDebounce.Text, 500);
        _draft.BluetoothDebounceMs = Parse(TxtBtDebounce.Text, 1500);
        _draft.DisplayDebounceMs = Parse(TxtDisplayDebounce.Text, 1500);
        _draft.PnpDebounceMs = Parse(TxtPnpDebounce.Text, 500);
        _draft.StateStableCount = Parse(TxtStableCount.Text, 2);
        _draft.DuplicateSuppressMs = Parse(TxtDupSuppress.Text, 2000);
        _draft.EnableLogging = ChkEnableLogging.IsChecked == true;
        _draft.NotificationsEnabled = TglNotifications.IsOn;
        _draft.NotifyOnSuccess = ChkNotifySuccess.IsChecked == true;
        _draft.NotifyOnFailure = ChkNotifyFailure.IsChecked == true;
        _draft.LogLevel = CmbLogLevel.SelectedIndex;
        _draft.LogRetentionDays = Parse(TxtLogRetention.Text, 30);
        _draft.LogMaxFileSizeKb = Parse(TxtLogMaxSize.Text, 1024);
        _draft.LogDirectory = TxtLogDir.Text.Trim().Equals(DefaultLogDir, StringComparison.OrdinalIgnoreCase)
            ? "" : TxtLogDir.Text;
    }

    private static int Parse(string text, int fallback) =>
        int.TryParse(text, out int v) ? v : fallback;

    /// <summary>保存前校验数值输入：非法/负数/缺失不能静默回退默认值后仍报「已保存」。</summary>
    private bool ValidateNumbers(out string err)
    {
        foreach (var (box, label, min) in new[]
        {
            (TxtUsbDebounce, "USB 防抖", 0),
            (TxtBtDebounce, "蓝牙防抖", 0),
            (TxtDisplayDebounce, "显示器防抖", 0),
            (TxtPnpDebounce, "PnP 防抖", 0),
            (TxtStableCount, "状态稳定次数", 1),
            (TxtDupSuppress, "重复事件抑制", 0),
            (TxtLogRetention, "日志保留天数", 0),
            (TxtLogMaxSize, "日志单文件上限", 0),
        })
        {
            if (!int.TryParse(box.Text.Trim(), out int v) || v < min)
            {
                err = $"「{label}」请输入不小于 {min} 的整数。";
                return false;
            }
        }
        err = "";
        return true;
    }

    private static bool SettingsEquals(Settings a, Settings b) =>
        a.StartWithWindows == b.StartWithWindows &&
        a.MinimizeToTrayOnStart == b.MinimizeToTrayOnStart &&
        a.MinimizeToTrayOnClose == b.MinimizeToTrayOnClose &&
        a.Theme == b.Theme &&
        a.Language == b.Language &&
        a.EnableLogging == b.EnableLogging &&
        a.LogLevel == b.LogLevel &&
        a.LogRetentionDays == b.LogRetentionDays &&
        a.LogMaxFileSizeKb == b.LogMaxFileSizeKb &&
        a.LogDirectory == b.LogDirectory &&
        a.UsbDebounceMs == b.UsbDebounceMs &&
        a.BluetoothDebounceMs == b.BluetoothDebounceMs &&
        a.DisplayDebounceMs == b.DisplayDebounceMs &&
        a.PnpDebounceMs == b.PnpDebounceMs &&
        a.StateStableCount == b.StateStableCount &&
        a.DuplicateSuppressMs == b.DuplicateSuppressMs &&
        a.FilterCastDevices == b.FilterCastDevices &&
        a.McpEnabled == b.McpEnabled &&
        a.McpPort == b.McpPort &&
        a.McpToken == b.McpToken &&
        a.NotificationsEnabled == b.NotificationsEnabled &&
        a.NotifyOnSuccess == b.NotifyOnSuccess &&
        a.NotifyOnFailure == b.NotifyOnFailure &&
        a.HiddenDeviceTypes.Count == b.HiddenDeviceTypes.Count &&
        a.HiddenDeviceTypes.OrderBy(x => x, StringComparer.Ordinal)
            .SequenceEqual(b.HiddenDeviceTypes.OrderBy(x => x, StringComparer.Ordinal), StringComparer.Ordinal);

    // 注意：Clone 必须带上设备页管理的字段（隐藏分类 / 投屏过滤开关）。
    //
    // 设置页保存时走的是「读全量设置 → 改几个字段 → 整包写回」，
    // 而 SettingsToJson 每次都会把 hidden_device_types 一并写出。
    // 若 Clone 漏掉这些字段，草稿里的 HiddenDeviceTypes 就是空列表，
    // 用户在设置页随手点一次「保存设置」，设备页精心勾选的隐藏分类就被清空。
    private static Settings Clone(Settings s) => new()
    {
        StartWithWindows = s.StartWithWindows,
        MinimizeToTrayOnStart = s.MinimizeToTrayOnStart,
        MinimizeToTrayOnClose = s.MinimizeToTrayOnClose,
        Theme = s.Theme,
        Language = s.Language,
        EnableLogging = s.EnableLogging,
        LogLevel = s.LogLevel,
        LogRetentionDays = s.LogRetentionDays,
        LogMaxFileSizeKb = s.LogMaxFileSizeKb,
        LogDirectory = s.LogDirectory,
        UsbDebounceMs = s.UsbDebounceMs,
        BluetoothDebounceMs = s.BluetoothDebounceMs,
        DisplayDebounceMs = s.DisplayDebounceMs,
        PnpDebounceMs = s.PnpDebounceMs,
        StateStableCount = s.StateStableCount,
        DuplicateSuppressMs = s.DuplicateSuppressMs,
        FilterCastDevices = s.FilterCastDevices,
        McpEnabled = s.McpEnabled,
        McpPort = s.McpPort,
        McpToken = s.McpToken,
        NotificationsEnabled = s.NotificationsEnabled,
        NotifyOnSuccess = s.NotifyOnSuccess,
        NotifyOnFailure = s.NotifyOnFailure,
        HiddenDeviceTypes = new List<string>(s.HiddenDeviceTypes),
    };

    /// <summary>通知总开关切换：进草稿，随「保存设置」落盘生效。</summary>
    private void TglNotifications_Toggled(object sender, RoutedEventArgs e)
    {
        if (_syncing) return;
        ReadControlsIntoDraft();
        SetDirty(true);
    }

    /// <summary>测试通知：绕过总开关，由 daemon 直接发一条 Windows Toast。</summary>
    private async void BtnTestNotification_Click(object sender, RoutedEventArgs e)
    {
        BtnTestNotification.IsEnabled = false;
        TxtNotifyStatus.Text = L10n.Translate("正在发送测试通知……");
        try
        {
            bool ok = await Task.Run(() => _service.TestNotification());
            TxtNotifyStatus.Text = L10n.Translate(ok ? "测试通知已发送" : "测试通知发送失败，请检查系统通知权限");
        }
        catch (Exception ex)
        {
            TxtNotifyStatus.Text = L10n.Translate("测试通知发送失败：") + ex.Message;
        }
        finally
        {
            BtnTestNotification.IsEnabled = true;
        }
    }

    // ---------------------------------------------------------------- 保存 / 放弃 / 主题预览

    private async void BtnSave_Click(object sender, RoutedEventArgs e)
    {
        if (!ValidateNumbers(out var numErr))
        {
            TxtStatus.Text = numErr;
            return;
        }
        ReadControlsIntoDraft();
        // settings.update / settings.get 是同步 IPC：放后台线程执行，
        // 否则 daemon 忙时保存会卡住 UI 线程（界面看似冻结）。
        BtnSave.IsEnabled = false;
        try
        {
            await Task.Run(() => _service.SaveSettings(_draft));
        }
        catch (Exception ex)
        {
            // 保存失败必须说出来。此前这里无条件显示「设置已保存」，
            // 而底层可能根本没写盘（连不上 daemon 时会退回内存演示源），
            // 于是用户以为改好了、重启后却全部还原 —— 静默失败比报错更糟。
            TxtStatus.Text = L10n.Translate("保存失败：" + ex.Message);
            BtnSave.IsEnabled = true;
            return;
        }

        SetDirty(false);
        // 保存后回读，逐字段确认磁盘上真的是新值（而不是只改了内存）。
        try
        {
            var actual = await Task.Run(() => _service.GetSettings());
            if (!SettingsEquals(actual, _draft))
            {
                TxtStatus.Text = L10n.Translate("已提交，但回读值不一致（daemon 可能未接续配置）。");
                BtnSave.IsEnabled = true;
                return;
            }
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("已提交，回读失败：" + ex.Message);
            BtnSave.IsEnabled = true;
            return;
        }

        TxtStatus.Text = L10n.Translate("设置已保存");
        // SetDirty(false) 已把「保存」置灰，无需再改 BtnSave.IsEnabled
    }

    private void BtnRevert_Click(object sender, RoutedEventArgs e) => LoadDraft();

    /// <summary>语言切换：立即写入设置（config\rules.json 的 settings.language）并应用 override，提示重启后资源树全部生效。</summary>
    private void CmbLanguage_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing) return;
        var tag = (CmbLanguage.SelectedItem as ComboBoxItem)?.Tag as string ?? "auto";
        _draft.Language = tag;
        _ = PersistLanguageAsync(tag);
    }

    private readonly SemaphoreSlim _languageSaveLock = new(1, 1);

    /// <summary>把语言选择落盘到设置（daemon 在线走 IPC 与 daemon 内存保持一致；否则直接写配置文件）。</summary>
    private async Task PersistLanguageAsync(string tag)
    {
        await _languageSaveLock.WaitAsync();
        try
        {
            if (LauncherServiceProvider.UsingDaemon)
            {
                await Task.Run(() =>
                {
                    var current = LauncherServiceProvider.Ipc is { } ipc
                        ? ipc.GetSettings(forceRefresh: true)
                        : _service.GetSettings();
                    current.Language = tag;
                    _service.SaveSettings(current);
                });
            }
            else
            {
                AppPaths.WriteSetting("language", tag);
            }
            L10n.ApplyLanguageOverride();
            TxtStatus.Text = L10n.Translate("界面语言已保存，重启应用后完全生效。");
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("语言保存失败：" + ex.Message);
        }
        finally
        {
            _languageSaveLock.Release();
        }
    }

    private void CmbTheme_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_syncing) return;
        var theme = CmbTheme.SelectedIndex switch { 1 => "light", 2 => "dark", _ => "system" };
        _draft.Theme = theme;
        // 主窗口即时预览；同时把 theme 写入 daemon 配置，使托盘菜单同步配色，
        // 下次启动也由 MainWindow 读回该值，不再退回系统主题。
        MainWindow.Instance?.ApplyTheme(theme);
        _ = PersistThemeAsync();
    }

    /// <summary>把当前下拉选中的主题增量落盘到 daemon（不改动草稿的其他字段）。</summary>
    private async Task PersistThemeAsync()
    {
        await _themeSaveLock.WaitAsync();
        try
        {
            // 串行化等待期间用户可能再次切换：以控件当前值为准，防止旧值覆盖新值。
            var latest = CmbTheme.SelectedIndex switch { 1 => "light", 2 => "dark", _ => "system" };
            await Task.Run(() =>
            {
                var current = LauncherServiceProvider.Ipc is { } ipc
                    ? ipc.GetSettings(forceRefresh: true)
                    : _service.GetSettings();
                if (current.Theme == latest) return;
                current.Theme = latest;
                _service.SaveSettings(current);
            });
            _draft.Theme = latest;
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("主题保存失败：" + ex.Message);
        }
        finally
        {
            _themeSaveLock.Release();
        }
    }

    // ---------------------------------------------------------------- 以管理员身份运行（免 UAC）

    private static string AdminCaption()
    {
        if (Elevation.IsRunningElevated)
        {
            return Elevation.TaskExists()
                ? "当前以管理员权限运行；此后所有启动均免 UAC"
                : "当前以管理员权限运行（本次为手动提权，尚未注册免 UAC 任务）";
        }
        return Elevation.IsAdminLaunchActive
            ? "下次启动将以管理员权限运行（免 UAC）"
            : "当前以标准权限运行，服务控制等提权操作将按需弹 UAC";
    }

    /// <summary>
    /// 开关切换：立即执行（不走草稿保存）。
    /// 开：已提权 → 仅注册免 UAC 任务；未提权 → runas 重启一次（唯一一次 UAC），
    ///     提权实例启动时注册任务（App.OnLaunched 的 --plugorbit-register-task 分支）。
    /// 关：删除免 UAC 任务；当前已提权则经 explorer 降权重启。
    /// </summary>
    private async void TglRunAsAdmin_Toggled(object sender, RoutedEventArgs e)
    {
        if (_syncing || _elevBusy) return;
        var tgl = (ToggleSwitch)sender;
        _elevBusy = true;
        try
        {
            if (tgl.IsOn)
            {
                if (Elevation.IsRunningElevated)
                {
                    // 已经是管理员（比如手动右键管理员启动）：注册任务即可，无需重启
                    Elevation.RegisterElevationTask();
                    TxtAdminCaption.Text = AdminCaption();
                    TxtStatus.Text = L10n.Translate("已注册免 UAC 提权任务，之后启动均以管理员运行。");
                    return;
                }

                var confirm = new ContentDialog
                {
                    XamlRoot = XamlRoot,
                    Title = L10n.Translate("以管理员身份运行"),
                    Content = L10n.Translate("将以管理员身份重启应用：本次需要一次 UAC 确认，之后启动不再弹 UAC。\n未保存的设置修改将丢失。"),
                    PrimaryButtonText = L10n.Translate("重启并提权"),
                    CloseButtonText = L10n.Translate("取消"),
                    DefaultButton = ContentDialogButton.Primary,
                };
                if (await confirm.ShowDialogAsync() != ContentDialogResult.Primary)
                {
                    _syncing = true; tgl.IsOn = false; _syncing = false;
                    return;
                }

                try
                {
                    Elevation.RestartElevatedOnce();   // UAC 确认 → 新实例提权启动
                    Environment.Exit(0);               // 让位给提权实例（新实例在等互斥体）
                }
                catch (OperationCanceledException)
                {
                    _syncing = true; tgl.IsOn = false; _syncing = false;
                    TxtStatus.Text = L10n.Translate("已取消管理员授权，保持以标准权限运行。");
                }
            }
            else
            {
                if (!Elevation.DeleteElevationTask())
                {
                    _syncing = true; tgl.IsOn = true; _syncing = false;
                    TxtStatus.Text = L10n.Translate("提权任务删除失败，可尝试以管理员运行后再关闭此开关。");
                    return;
                }

                if (Elevation.IsRunningElevated)
                {
                    var confirm = new ContentDialog
                    {
                        XamlRoot = XamlRoot,
                        Title = L10n.Translate("恢复标准权限"),
                        Content = L10n.Translate("将删除提权计划任务，并以标准权限重启应用。\n未保存的设置修改将丢失。"),
                        PrimaryButtonText = L10n.Translate("重启"),
                        CloseButtonText = L10n.Translate("取消"),
                        DefaultButton = ContentDialogButton.Primary,
                    };
                    if (await confirm.ShowDialogAsync() == ContentDialogResult.Primary)
                    {
                        Elevation.RestartUnelevated();
                        Environment.Exit(0);
                    }
                    else
                    {
                        _syncing = true; tgl.IsOn = true; _syncing = false;
                    }
                }
                else
                {
                    TxtAdminCaption.Text = AdminCaption();
                    TxtStatus.Text = L10n.Translate("已关闭管理员运行，之后启动回到标准权限。");
                }
            }
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("提权操作失败：" + ex.Message);
            _syncing = true; tgl.IsOn = Elevation.IsAdminLaunchActive; _syncing = false;
            TxtAdminCaption.Text = AdminCaption();
        }
        finally
        {
            _elevBusy = false;
        }
    }

    // ---------------------------------------------------------------- 数据与维护

    private async void BtnBrowseLogDir_Click(object sender, RoutedEventArgs e)
    {
        var picker = new FolderPicker();
        Initialize(picker);
        picker.FileTypeFilter.Add("*");
        var folder = await picker.PickSingleFolderAsync();
        if (folder is not null)
        {
            TxtLogDir.Text = folder.Path;
            MarkDirty(sender, e);
        }
    }

    private async void BtnExport_Click(object sender, RoutedEventArgs e)
    {
        // 旧实现只把本页 Settings 草稿序列化成 JSON，而「导入配置」读的是 daemon 的
        // 完整规则配置（rules + settings + device_meta）：导出再导入会静默清空全部规则。
        // 改为走 daemon 的 config.export，与导入/备份格式完全对称。
        var picker = new FileSavePicker();
        Initialize(picker);
        picker.SuggestedFileName = "plugorbit-config-" + DateTime.Now.ToString("yyyyMMdd-HHmmss");
        picker.FileTypeChoices.Add("JSON 配置", new List<string> { ".json" });
        var file = await picker.PickSaveFileAsync();
        if (file is null) return;
        try
        {
            var error = await Task.Run(() => _service.ExportConfigFile(file.Path));
            TxtStatus.Text = L10n.Translate(
                string.IsNullOrEmpty(error)
                ? "完整配置（规则 / 设置 / 设备元数据）已导出到 " + file.Path
                : "导出失败：" + error)
;
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("导出失败：" + ex.Message);
        }
    }

    private async void BtnImport_Click(object sender, RoutedEventArgs e) =>
        await ImportWithPreviewAsync("导入配置预览");

    private async void BtnRestoreBackup_Click(object sender, RoutedEventArgs e) =>
        await ImportWithPreviewAsync("从备份还原预览");

    /// <summary>
    /// 导入配置 / 从备份还原共用：先只读拉取差异摘要并弹窗确认，确认后才覆盖写盘。
    /// 旧版「导入配置」直接把整份 config JSON 当 Settings 反序列化，导致全部设置
    /// 变成默认值且规则完全没导入；「从备份还原」则无任何确认直接覆盖。这里统一修复。
    /// </summary>
    private async Task ImportWithPreviewAsync(string title)
    {
        var picker = new FileOpenPicker();
        Initialize(picker);
        picker.FileTypeFilter.Add(".json");
        picker.FileTypeFilter.Add(".bak");
        var file = await picker.PickSingleFileAsync();
        if (file is null) return;
        try
        {
            // config.preview / config.import 都是同步 IPC：放后台线程，避免冻结界面。
            var preview = await Task.Run(() => _service.GetConfigPreview(file.Path));
            var sb = new System.Text.StringBuilder();
            sb.AppendLine($"当前：{preview.CurrentRuleCount} 条规则 / {preview.CurrentMetaCount} 条设备元数据");
            sb.AppendLine($"导入：{preview.ImportedRuleCount} 条规则 / {preview.ImportedMetaCount} 条设备元数据（v{preview.Version}）");
            sb.AppendLine($"规则变化：+{preview.AddedRules} 新增　~{preview.ChangedRules} 修改　-{preview.RemovedRules} 删除");
            sb.AppendLine($"设置变化：{preview.ChangedSettings} 项");
            if (preview.RuleChanges.Count > 0)
            {
                sb.AppendLine();
                foreach (var line in preview.RuleChanges.Take(12)) sb.AppendLine(line);
                if (preview.RuleChanges.Count > 12)
                    sb.AppendLine($"... 其余 {preview.RuleChanges.Count - 12} 项省略");
            }
            if (preview.SettingChanges.Count > 0)
            {
                sb.AppendLine();
                foreach (var line in preview.SettingChanges) sb.AppendLine(line);
            }
            foreach (var w in preview.Warnings) sb.AppendLine("提示：" + w);
            sb.AppendLine();
            sb.AppendLine("确认将覆盖当前全部规则、设置与设备元数据？" +
                          "此操作不可撤销（系统会自动保留最近 3 份备份）。" +
                          (_dirty ? "本页尚未保存的修改也会丢失。" : ""));

            var dialog = new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = title,
                Content = new ScrollViewer
                {
                    Content = new TextBlock { Text = sb.ToString(), TextWrapping = TextWrapping.Wrap },
                    MaxHeight = 420,
                    HorizontalScrollMode = ScrollMode.Disabled,
                },
                PrimaryButtonText = L10n.Translate("确认导入"),
                CloseButtonText = L10n.Translate("取消"),
                DefaultButton = ContentDialogButton.Close,
            };
            if (await dialog.ShowDialogAsync() != ContentDialogResult.Primary)
            {
                TxtStatus.Text = L10n.Translate("已取消导入，配置未改动");
                return;
            }
            var error = await Task.Run(() => _service.ImportConfigFile(file.Path));
            if (string.IsNullOrEmpty(error))
            {
                LoadDraft();   // 导入整份配置（含设置），刷新本页控件与脏标记
                MainWindow.Instance?.ApplyTheme(_draft.Theme);   // 与主题下拉即时预览一致
                TxtStatus.Text = L10n.Translate("导入成功，已覆盖并写盘");
            }
            else TxtStatus.Text = L10n.Translate("导入失败：" + error);
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("导入失败：" + ex.Message);
        }
    }

    private void BtnOpenDir_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            System.Diagnostics.Process.Start(new System.Diagnostics.ProcessStartInfo
            {
                FileName = ConfigDir,
                UseShellExecute = true,
            });
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("打开目录失败：" + ex.Message);
        }
    }

    private async void BtnReset_Click(object sender, RoutedEventArgs e)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate("恢复默认设置"),
            Content = L10n.Translate("将所有设置恢复为默认值？需点击「保存设置」后写入。"),
            PrimaryButtonText = L10n.Translate("恢复"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await dialog.ShowDialogAsync() == ContentDialogResult.Primary)
        {
            _draft = new Settings();
            SyncControls();
            SetDirty(true);
            MainWindow.Instance?.ApplyTheme("system");
            _ = PersistThemeAsync();   // 恢复默认主题也同步到托盘菜单与下次启动
        }
    }

    /// <summary>
    /// 卸载：二次确认后清除自启动、后台服务、提权任务、配置、日志与注册表残留，
    /// 并恢复被规则转移的 Windows 启动项，随后退出应用，用户可直接删除程序目录。
    /// </summary>
    private async void BtnUninstall_Click(object sender, RoutedEventArgs e)
    {
        if (!BtnUninstall.IsEnabled) return;

        var confirm = new ContentDialog
        {
            XamlRoot = XamlRoot,
            Title = L10n.Translate("卸载 PlugOrbit"),
            Content = L10n.Translate("将清除以下内容并退出应用：\n· 开机自启动（含任务管理器启动审批记录）\n· 后台监控服务与托盘进程\n· 免 UAC 提权计划任务\n· 配置与备份（保留默认模板 rules.default.json）\n· 日志与诊断文件\n· 界面设置与注册表残留\n同时恢复此前被规则禁用的 Windows 启动项。\n此操作不可撤销；完成后可直接删除程序目录。"),
            PrimaryButtonText = L10n.Translate("卸载并退出"),
            CloseButtonText = L10n.Translate("取消"),
            DefaultButton = ContentDialogButton.Close,
        };
        if (await confirm.ShowDialogAsync() != ContentDialogResult.Primary) return;

        BtnUninstall.IsEnabled = false;
        TxtStatus.Text = L10n.Translate("正在清除自启动、配置与日志……");

        Uninstaller.Result result;
        try
        {
            result = await Task.Run(() => Uninstaller.Run());
        }
        catch (Exception ex)
        {
            TxtStatus.Text = L10n.Translate("卸载失败：" + ex.Message);
            BtnUninstall.IsEnabled = true;
            return;
        }

        if (result.ResidualPaths.Count > 0 || result.UnrestoredStartupNames.Count > 0)
        {
            var sb = new System.Text.StringBuilder();
            if (result.ResidualPaths.Count > 0)
            {
                sb.AppendLine(L10n.Translate("以下项目未能自动清除，请手动处理："));
                foreach (var p in result.ResidualPaths) sb.AppendLine("· " + p);
            }
            if (result.UnrestoredStartupNames.Count > 0)
            {
                if (sb.Length > 0) sb.AppendLine();
                sb.AppendLine(L10n.Translate("以下已转移的 Windows 启动项未能恢复，请在任务管理器「启动」页手动启用："));
                foreach (var n in result.UnrestoredStartupNames) sb.AppendLine("· " + n);
            }
            var residualDialog = new ContentDialog
            {
                XamlRoot = XamlRoot,
                Title = L10n.Translate("卸载完成，但有部分残留"),
                Content = new ScrollViewer
                {
                    Content = new TextBlock { Text = sb.ToString(), TextWrapping = TextWrapping.Wrap },
                    MaxHeight = 360,
                    HorizontalScrollMode = ScrollMode.Disabled,
                },
                CloseButtonText = L10n.Translate("关闭"),
                DefaultButton = ContentDialogButton.Close,
            };
            await residualDialog.ShowDialogAsync();
        }

        Environment.Exit(0);
    }

    /// <summary>未打包应用使用文件选择器必须绑定窗口句柄。</summary>
    private static void Initialize(object picker)
    {
        InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(MainWindow.Instance!));
    }
}
