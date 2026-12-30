using System.Collections.ObjectModel;
using System.Text;
using System.Text.RegularExpressions;
using PlugOrbit.Helpers;
using PlugOrbit.Models;

namespace PlugOrbit.Services;

/// <summary>
/// 演示数据源：内存中维护一组设备 / 规则 / 日志，用于在 daemon 接入前
/// 开发与验证全部界面。数据变化通过 StateChanged 通知页面。
/// </summary>
public class DemoLauncherService : ILauncherService
{
    public static DemoLauncherService Instance { get; } = new();

    private readonly ObservableCollection<DeviceInfo> _devices = new();
    private readonly ObservableCollection<RuleConfig> _rules = new();
    private readonly ObservableCollection<LogEntry> _logs = new();
    private readonly ObservableCollection<SceneConfig> _scenes = new();
    private readonly Dictionary<string, RuleStatus> _ruleStatus = new();
    private readonly Dictionary<string, DeviceMeta> _metas = new();
    private Settings _settings = new();
    private readonly object _lock = new();

    public bool DaemonConnected => true;

    public bool MonitoringPaused { get; private set; }

    public event Action? StateChanged;
    // 演示数据源通过 StateChanged 全量刷新，不模拟 daemon 的单设备增量推送。
    public event Action<DeviceInfo>? DeviceChanged
    {
        add { }
        remove { }
    }
    public event Action? DevicesReset;
    public event Action? ScenesChanged;

    // 接口要求的事件声明（演示源不模拟 daemon 主动退出，永不触发）
    public event Action? DaemonExiting
    {
        add { }
        remove { }
    }

    private DemoLauncherService()
    {
        SeedDevices();
        SeedRules();
        SeedScenes();
        SeedLogs();
        LoadSettingsFromDisk();
    }

    // ---------------------------------------------------------------- 设置持久化
    //
    // 这个类只在 daemon 连不上时作为回退数据源使用，但它原先的 SaveSettings
    // 只把对象赋给字段（_settings = settings），完全不落盘。
    // 结果：设置页在这种状态下点「保存设置」显示成功，重启后又全部还原。
    // 配置本身是纯文本 JSON，不依赖 daemon，所以这里也真实读写同一个文件，
    // 让「保存」在任何数据源下都有实际效果。

    /// <summary>与 daemon 共用的配置文件（release\config\rules.json）。</summary>
    private static string ConfigPath =>
        System.IO.Path.Combine(AppContext.BaseDirectory, "config", "rules.json");

    private void LoadSettingsFromDisk()
    {
        try
        {
            if (!System.IO.File.Exists(ConfigPath)) return;
            using var doc = System.Text.Json.JsonDocument.Parse(
                System.IO.File.ReadAllText(ConfigPath));
            if (!doc.RootElement.TryGetProperty("settings", out var s)) return;
            _settings = SettingsFromJson(s);
        }
        catch { /* 配置损坏时保持内存默认值，不影响界面可用 */ }
    }

    private static Settings SettingsFromJson(System.Text.Json.JsonElement s)
    {
        // 只取本文件存在的键，缺失的保持默认值（daemon 侧 asBool/asInt 同样有默认）
        var d = new Settings();
        if (s.TryGetProperty("enable_logging", out var v1)) d.EnableLogging = v1.GetBoolean();
        if (s.TryGetProperty("log_level", out var v2)) d.LogLevel = v2.GetInt32();
        if (s.TryGetProperty("log_retention_days", out var v3)) d.LogRetentionDays = v3.GetInt32();
        if (s.TryGetProperty("theme", out var v4)) d.Theme = v4.GetString() ?? "system";
        if (s.TryGetProperty("language", out var v5)) d.Language = v5.GetString() ?? "auto";
        return d;
    }

    /// <summary>把设置回写配置文件（保留其余键，不整文件覆盖）。</summary>
    private static void SaveSettingsToDisk(Settings settings)
    {
        var path = ConfigPath;
        System.Text.Json.Nodes.JsonObject root;
        System.Text.Json.Nodes.JsonObject settingsNode;

        if (System.IO.File.Exists(path))
        {
            var existing = System.Text.Json.Nodes.JsonNode.Parse(
                System.IO.File.ReadAllText(path)) as System.Text.Json.Nodes.JsonObject;
            root = existing ?? new System.Text.Json.Nodes.JsonObject();
        }
        else
        {
            root = new System.Text.Json.Nodes.JsonObject();
        }

        settingsNode = root["settings"] as System.Text.Json.Nodes.JsonObject
                       ?? new System.Text.Json.Nodes.JsonObject();
        settingsNode["enable_logging"] = settings.EnableLogging;
        settingsNode["log_level"] = settings.LogLevel;
        settingsNode["log_retention_days"] = settings.LogRetentionDays;
        settingsNode["theme"] = settings.Theme;
        settingsNode["language"] = settings.Language;
        root["settings"] = settingsNode;

        var dir = System.IO.Path.GetDirectoryName(path);
        if (!string.IsNullOrEmpty(dir)) System.IO.Directory.CreateDirectory(dir);
        System.IO.File.WriteAllText(path,
            root.ToJsonString(new System.Text.Json.JsonSerializerOptions { WriteIndented = true }));
    }

    // ---------------------------------------------------------------- 查询

    public IReadOnlyList<DeviceInfo> GetDevices()
    {
        lock (_lock) return _devices.ToList();
    }

    public IReadOnlyList<RuleConfig> GetRules()
    {
        lock (_lock) return _rules.ToList();
    }

    public int GetManagedProcessCount()
    {
        // 演示数据：按启用规则数造一个非零值
        lock (_lock) return Math.Max(1, _rules.Count(r => r.Enabled) - 1);
    }

    public IReadOnlyList<LogEntry> GetRecentLogs(int count)
    {
        lock (_lock)
        {
            // 日志列表恒为新→旧（AddLog 头插、种子按时间降序加入），直接截取即可，无需排序。
            int n = _logs.Count;
            int take = count > 0 ? Math.Min(count, n) : n;
            var result = new List<LogEntry>(take);
            for (int i = 0; i < take; i++) result.Add(_logs[i]);
            return result;
        }
    }

    /// <summary>演示模式无 daemon 执行历史，返回空列表（页签显示空态）。</summary>
    public IReadOnlyList<ExecutionHistoryEntry> GetExecutionHistory(int count) => Array.Empty<ExecutionHistoryEntry>();

    public Settings GetSettings() => _settings;

    public void SaveSettings(Settings settings)
    {
        _settings = settings;
        // 落盘后再算成功：写盘失败必须抛出去让调用方显示错误，
        // 不能只改内存还告诉用户「已保存」。
        SaveSettingsToDisk(settings);
        ApplyAutoStart(settings);
        AddLog(EventType.Info, "设置", "保存设置", "成功");
    }

    public bool TestNotification() => false;

    public bool IsApplicationRunning(string path) => LocalCapabilities.IsApplicationRunning(path);

    public bool IsApplicationRunningCached(string path) => LocalCapabilities.IsApplicationRunning(path);

    public IReadOnlyList<DeviceMeta> GetDeviceMetas()
    {
        lock (_lock) return _metas.Values.ToList();
    }

    public string SetDeviceMeta(string deviceId, string alias, string group, bool remove = false)
    {
        lock (_lock)
        {
            if (remove) _metas.Remove(deviceId);
            else _metas[deviceId] = new DeviceMeta { DeviceId = deviceId, Alias = alias, Group = group };
        }
        DevicesReset?.Invoke();
        StateChanged?.Invoke();
        return "";
    }

    /// <summary>
    /// 演示源的试运行：与 daemon 共用同一套语义（含 group: 分组与忽略设备），
    /// 只是进程状态来自本机进程快照。不启动/关闭任何程序。
    /// </summary>
    public IReadOnlyList<DryRunRule> GetDryRun(RuleConfig? draft = null)
    {
        lock (_lock)
        {
            var devices = _devices.ToList();
            var metas = _metas.Values.ToList();
            var rules = draft is null ? _rules.ToList() : new List<RuleConfig> { draft };
            return rules.Select(r => BuildDemoDryRun(r, devices, metas)).ToList();
        }
    }

    private static DryRunRule BuildDemoDryRun(RuleConfig rule, List<DeviceInfo> devices,
                                              List<DeviceMeta> metas)
    {
        bool GetState(string target, ConditionState state)
        {
            if (target.StartsWith("group:", StringComparison.Ordinal))
            {
                var name = target[6..];
                var ids = metas.Where(m => m.Group == name).Select(m => m.DeviceId).ToHashSet();
                var group = devices.Where(d => ids.Contains(d.Identity.Id) && !d.Ignored).ToList();
                if (group.Count == 0) return false;
                int connected = group.Count(d => d.State == DeviceState.Connected);
                return state switch
                {
                    ConditionState.Connected or ConditionState.AnyConnected => connected > 0,
                    ConditionState.AllConnected => connected == group.Count,
                    ConditionState.Disconnected => connected < group.Count,
                    ConditionState.AllDisconnected => connected == 0,
                    _ => false,
                };
            }
            var dev = devices.FirstOrDefault(d => d.Identity.Id == target);
            if (dev is null || dev.Ignored) return false;
            bool c = dev.State == DeviceState.Connected;
            return state is ConditionState.Disconnected or ConditionState.AllDisconnected ? !c : c;
        }

        DryRunCondition Eval(ConditionGroup g)
        {
            var node = new DryRunCondition
            {
                IsGroup = true,
                Logic = g.Logic switch
                {
                    LogicOp.Or => "OR",
                    LogicOp.Not => "NOT",
                    _ => "AND",
                },
            };
            foreach (var child in g.Children)
            {
                if (child.IsGroup)
                {
                    node.Children.Add(Eval(child.Group));
                    continue;
                }
                node.Children.Add(child.IsAttribute
                    ? EvalAttrLeaf(child)
                    : EvalDeviceLeaf(child));
            }
            node.Met = g.Logic switch
            {
                LogicOp.Or => node.Children.Any(c => c.Met),
                LogicOp.Not => node.Children.Any(c => !c.Met),
                _ => node.Children.All(c => c.Met),
            };
            node.Detail = $"{EnumText.Logic(g.Logic)}（{node.Children.Count} 项）：{(node.Met ? "满足" : "不满足")}";
            return node;
        }

        // ---- 叶子求值（演示源）：设备 Id 形态 / 属性匹配形态 ----

        DryRunCondition EvalDeviceLeaf(ConditionNode child)
        {
            bool met = GetState(child.DeviceId, child.State);
            return new DryRunCondition
            {
                Met = met,
                Target = child.DeviceId,
                State = child.State,
                Detail = $"{child.DeviceId} · {EnumText.Condition(child.State)}：{(met ? "满足" : "不满足")}",
            };
        }

        DryRunCondition EvalAttrLeaf(ConditionNode leaf)
        {
            var candidates = devices.Where(d => !d.Ignored && AttrLeafMatchesDevice(leaf, d)).ToList();
            int hits = candidates.Count, ready = 0;
            bool met;
            string detail;
            if (leaf.Specific == SpecificCondition.NetworkLink)
            {
                bool want = leaf.LinkConnected != 0;
                met = candidates.Any(d => d.Identity.Type == DeviceType.WiredNetwork &&
                    (d.Attributes.TryGetValue("link", out var link)
                        ? (link == "connected") : (d.State == DeviceState.Connected)) == want &&
                    (want ? d.State == DeviceState.Connected : d.State == DeviceState.Disconnected));
                detail = RuleDisplay.ConditionText(leaf) + (met ? "：满足" : "：不满足");
            }
            else if (leaf.Specific == SpecificCondition.WifiSsid)
            {
                var wireless = candidates.Where(d => d.Identity.Type == DeviceType.WirelessNetwork).ToList();
                var ssids = wireless.Where(d => d.State == DeviceState.Connected &&
                        d.Attributes.TryGetValue("ssid", out var s) && !string.IsNullOrWhiteSpace(s))
                    .Select(d => d.Attributes["ssid"]).ToList();
                bool hasPattern = !string.IsNullOrWhiteSpace(leaf.Ssid.Pattern);
                var mode = !hasPattern && leaf.WifiMode == WifiSsidCondition.ConnectedTo
                    ? WifiSsidCondition.AnyConnected
                    : (!hasPattern && leaf.WifiMode == WifiSsidCondition.DisconnectedFrom
                        ? WifiSsidCondition.NoneConnected : leaf.WifiMode);
                met = mode switch
                {
                    WifiSsidCondition.ConnectedTo => ssids.Any(s => MatchText(s, leaf.Ssid)),
                    WifiSsidCondition.DisconnectedFrom => wireless.Count > 0 && !ssids.Any(s => MatchText(s, leaf.Ssid)),
                    WifiSsidCondition.AnyConnected => ssids.Count > 0,
                    WifiSsidCondition.NoneConnected => wireless.Count > 0 && ssids.Count == 0,
                    _ => false,
                };
                detail = RuleDisplay.ConditionText(leaf) + (met ? "：满足" : "：不满足");
            }
            else if (leaf.Specific == SpecificCondition.DeviceCount)
            {
                int connected = candidates.Count(d => d.State == DeviceState.Connected);
                met = leaf.CountOp switch
                {
                    CountCompare.Equal => connected == leaf.CountValue,
                    CountCompare.GreaterOrEqual => connected >= leaf.CountValue,
                    CountCompare.LessThan => connected < leaf.CountValue,
                    CountCompare.LessOrEqual => connected <= leaf.CountValue,
                    _ => connected > leaf.CountValue,
                };
                detail = RuleDisplay.ConditionText(leaf) + $"：当前 {connected} 台，{(met ? "满足" : "不满足")}";
            }
            else
            {
                foreach (var d in candidates)
                {
                    bool stateOk = leaf.State == ConditionState.Disconnected
                        ? d.State != DeviceState.Connected
                        : d.State == DeviceState.Connected;
                    if (stateOk) ready++;
                }
                // 已连接/已禁用：任一命中设备处于在线态即满足；已断开：有匹配设备且全部离线
                met = leaf.State == ConditionState.Disconnected
                    ? hits > 0 && ready == hits
                    : ready > 0;
                detail = $"{RuleDisplay.ConditionText(leaf)}：命中 {hits} 台设备，{ready} 台满足状态，{(met ? "满足" : "不满足")}";
            }
            return new DryRunCondition
            {
                Met = met,
                Target = RuleDisplay.ConditionText(leaf),
                State = leaf.State,
                Detail = detail,
            };
        }

        bool AttrLeafMatchesDevice(ConditionNode leaf, DeviceInfo d)
        {
            var category = DeviceDisplay.CategoryOf(d.Identity.Type);
            if (leaf.Category != DeviceCategory.Unknown && category != leaf.Category) return false;
            if (leaf.Type != DeviceType.Unknown && d.Identity.Type != leaf.Type) return false;
            if (!leaf.Name.IsEmpty)
            {
                // 名称匹配：友好名或别名任一命中即可
                var alias = metas.FirstOrDefault(m => m.DeviceId == d.Identity.Id)?.Alias;
                if (!MatchText(d.Identity.FriendlyName, leaf.Name) &&
                    !MatchText(alias, leaf.Name)) return false;
            }
            // 属性匹配：指定属性键时按设备属性字典匹配；未指定键（空）视为不限
            if (!leaf.Property.IsEmpty && leaf.PropertyKey.Length > 0)
            {
                d.Attributes.TryGetValue(leaf.PropertyKey, out var value);
                if (!MatchText(value, leaf.Property)) return false;
            }
            return true;
        }

        var plan = new DryRunRule
        {
            Id = rule.Id,
            Name = rule.Name,
            Enabled = rule.Enabled,
            Conditions = Eval(rule.Conditions),
            DisconnectSummary = RuleDisplay.DisconnectSummary(rule),
        };
        if (rule.Exclusions.Children.Count > 0)
        {
            // 排除组固定 OR 语义（任一命中即否决），与 daemon EvaluateRuleConditions 一致
            plan.Exclusions = Eval(new ConditionGroup { Logic = LogicOp.Or, Children = rule.Exclusions.Children });
        }
        plan.Matched = plan.Conditions.Met
            && !(plan.Exclusions.Children.Count > 0 && plan.Exclusions.Met);
        foreach (var app in rule.Applications)
        {
            bool running = LocalCapabilities.IsApplicationRunning(app.Path);
            var (action, text, reason) = app.InstancePolicy switch
            {
                InstancePolicy.Activate when running => (1, "激活已有窗口", "已在运行，将激活已有窗口"),
                InstancePolicy.Skip when running => (1, "跳过（已运行）", "已在运行，按策略跳过"),
                InstancePolicy.SingleInstance when running => (1, "跳过（单实例）", "已有运行实例，按策略跳过"),
                InstancePolicy.Ask when running => (1, "询问用户", "已在运行，按策略询问用户"),
                _ when string.IsNullOrWhiteSpace(app.Path) => (1, "路径缺失", "未设置程序路径，无法启动"),
                _ => (0, "将启动", "未检测到运行实例，将启动"),
            };
            plan.Actions.Add(new DryRunAction
            {
                AppName = string.IsNullOrWhiteSpace(app.Name) ? app.Path : app.Name,
                Path = app.Path,
                DelayMs = app.StartupDelayMs,
                Action = action,
                ActionText = text,
                Reason = reason,
            });
            plan.DelayMs = Math.Max(plan.DelayMs, app.StartupDelayMs);
        }
        return plan;
    }

    /// <summary>演示源的文本匹配（与 daemon matcher 语义对齐；非法正则按不匹配处理）。</summary>
    private static bool MatchText(string? text, MatchPattern p)
    {
        if (p.IsEmpty) return true;
        if (string.IsNullOrEmpty(text)) return false;
        return p.Mode switch
        {
            MatchMode.Exact => string.Equals(text, p.Pattern, StringComparison.OrdinalIgnoreCase),
            MatchMode.Wildcard => RegexMatch(text, WildcardToRegex(p.Pattern)),
            MatchMode.Regex => RegexMatch(text, p.Pattern),   // 子串语义（regex_search 等价）
            _ => text.Contains(p.Pattern, StringComparison.OrdinalIgnoreCase),
        };
    }

    // 编译后的正则缓存（模式字符串 → Regex；非法模式缓存 null）。
    // 原实现每次匹配都 Regex.IsMatch(text, pattern) 重新解析/编译正则，
    // 通配符还要重新拼 WildcardToRegex，且不随设备/条件规模摊薄。
    private static readonly System.Collections.Concurrent.ConcurrentDictionary<string, Regex?> s_regexCache = new();
    private const int RegexCacheMax = 512;

    /// <summary>通配符 → 正则（* 任意序列、? 单个字符，其余字面量转义）。</summary>
    private static string WildcardToRegex(string pattern)
    {
        var sb = new StringBuilder("^");
        foreach (var ch in pattern)
        {
            sb.Append(ch switch { '*' => ".*", '?' => ".", _ => Regex.Escape(ch.ToString()) });
        }
        sb.Append('$');
        return sb.ToString();
    }

    private static Regex? CompileRegex(string pattern)
    {
        if (s_regexCache.TryGetValue(pattern, out var cached)) return cached;
        Regex? re = null;
        try { re = new Regex(pattern, RegexOptions.IgnoreCase, TimeSpan.FromMilliseconds(500)); }
        catch (ArgumentException) { re = null; }   // 非法正则：视为不匹配
        if (s_regexCache.Count > RegexCacheMax) s_regexCache.Clear();
        s_regexCache[pattern] = re;
        return re;
    }

    private static bool RegexMatch(string text, string pattern)
    {
        var re = CompileRegex(pattern);
        if (re is null) return false;
        try { return re.IsMatch(text); }
        catch (RegexMatchTimeoutException) { return false; }
    }

    private void ApplyAutoStart(Settings settings) => LocalCapabilities.ApplyAutoStart(settings);

    // ---------------------------------------------------------------- 操作

    public void SetMonitoringPaused(bool paused)
    {
        MonitoringPaused = paused;
        StateChanged?.Invoke();
    }

    // ---------------------------------------------------------------- Windows 服务控制（演示源）

    public IReadOnlyList<WinServiceInfo> GetServices(bool forceRefresh = false) => new List<WinServiceInfo>
    {
        new() { Name = "W32Time", DisplayName = "Windows Time", State = 1, StartType = 3 },
        new() { Name = "Spooler", DisplayName = "Print Spooler", State = 4, StartType = 2 },
        new() { Name = "AudioSrv", DisplayName = "Windows Audio", State = 4, StartType = 2 },
        new() { Name = "BitsManager", DisplayName = "Background Intelligent Transfer Service", State = 1, StartType = 3 },
    };

    public void InvalidateServiceList() { }

    public ServiceControlResult ControlService(string name, bool start)
    {
        AddLog(EventType.Info, "", (start ? "启动服务 " : "停止服务 ") + name, "演示源：不执行真实操作");
        return new ServiceControlResult { Ok = true, Detail = "演示源：已模拟" };
    }

    public async Task<bool> RescanDevicesAsync()
    {
        AddLog(EventType.Info, "", "手动扫描设备", "已完成");
        // 演示：模拟一次设备抖动（最后两台设备状态翻转）
        lock (_lock)
        {
            var list = _devices.Where(d => !d.Ignored).ToList();
            foreach (var d in list.TakeLast(2))
            {
                d.State = d.State == DeviceState.Connected
                    ? DeviceState.Disconnected
                    : DeviceState.Connected;
                d.LastSeen = DateTime.Now;
            }
        }
        DevicesReset?.Invoke();
        StateChanged?.Invoke();
        await Task.CompletedTask;
        return true;
    }

    public void SetDeviceIgnored(string deviceId, bool ignored)
    {
        lock (_lock)
        {
            var d = _devices.FirstOrDefault(x => x.Identity.Id == deviceId);
            if (d is null) return;
            d.Ignored = ignored;
            AddLog(EventType.Info, d.Identity.FriendlyName,
                ignored ? "忽略设备" : "取消忽略", "成功");
        }
        DevicesReset?.Invoke();
        StateChanged?.Invoke();
    }

    // ---------------------------------------------------------------- 规则管理

    public RuleStatus GetRuleStatus(string ruleId)
    {
        lock (_lock)
        {
            var rule = _rules.FirstOrDefault(r => r.Id == ruleId);
            if (rule is null || !rule.Enabled) return RuleStatus.Disabled;
            return _ruleStatus.GetValueOrDefault(ruleId, RuleStatus.Waiting);
        }
    }

    public RuleConfig SaveRule(RuleConfig rule)
    {
        lock (_lock)
        {
            if (string.IsNullOrWhiteSpace(rule.Id))
            {
                // 新建：生成唯一 Id（避免与现有 Id 冲突，老 UI 语义一致）
                rule.Id = "rule_" + Guid.NewGuid().ToString("N")[..8];
                while (_rules.Any(r => r.Id == rule.Id)) rule.Id += "_1";
                _rules.Add(rule);
                AddLog(EventType.Info, "", "新建规则", rule.Name);
            }
            else
            {
                var idx = _rules.ToList().FindIndex(r => r.Id == rule.Id);
                if (idx < 0) { _rules.Add(rule); }
                else { _rules[idx] = rule; }
                AddLog(EventType.Info, "", "更新规则", rule.Name);
            }
            // 重新启用后回到等待状态
            if (rule.Enabled) _ruleStatus[rule.Id] = RuleStatus.Waiting;
        }
        StateChanged?.Invoke();
        return rule;
    }

    public void DeleteRule(string ruleId)
    {
        string name = "";
        lock (_lock)
        {
            var rule = _rules.FirstOrDefault(r => r.Id == ruleId);
            if (rule is null) return;
            name = rule.Name;
            _rules.Remove(rule);
            _ruleStatus.Remove(ruleId);
        }
        AddLog(EventType.Info, "", "删除规则", name);
        StateChanged?.Invoke();
    }

    public void TestRule(string ruleId)
    {
        lock (_lock)
        {
            var rule = _rules.FirstOrDefault(r => r.Id == ruleId);
            if (rule is null) return;
            // 演示：随机把规则置为 Active / Waiting，模拟引擎一次求值
            _ruleStatus[ruleId] = Random.Shared.Next(2) == 0 ? RuleStatus.Active : RuleStatus.Waiting;
            AddLog(EventType.RuleTriggered, "", "测试规则：" + rule.Name,
                _ruleStatus[ruleId] == RuleStatus.Active ? "条件满足" : "条件未满足");
        }
        StateChanged?.Invoke();
    }

    // ---------------------------------------------------------------- 启动项导入

    public IReadOnlyList<StartupItemInfo> ScanStartupItems() => LocalCapabilities.ScanStartupItems();

    public string DisableStartupItem(StartupItemInfo item) => LocalCapabilities.DisableStartupItem(item);

    public string RestoreStartupItem(ApplicationConfig app) => LocalCapabilities.RestoreStartupItem(app);

    public string ExportConfigFile(string path) => "演示数据源不支持导出配置";

    public string ImportConfigFile(string path) => "演示数据源不支持导入配置";

    public ConfigPreview GetConfigPreview(string path) =>
        throw new NotSupportedException("演示数据源不支持导入配置");

    public ConfigValidation ValidateConfig(string? path = null) => new() { Valid = true, Version = 3 };

    public IReadOnlyList<DryRunRule> GetRuleDiagnostics(string? ruleId = null) => GetDryRun();

    // ---------------------------------------------------------------- v3：日志 / 场景 / 单条规则导入导出

    public bool ClearLogs()
    {
        lock (_lock) _logs.Clear();
        StateChanged?.Invoke();
        return true;
    }

    public IReadOnlyList<SceneConfig> GetScenes()
    {
        lock (_lock) return _scenes.ToList();
    }

    public (SceneConfig? Scene, string Error) SaveScene(SceneConfig scene, bool isNew)
    {
        if (string.IsNullOrWhiteSpace(scene.Name)) return (null, "场景名称不能为空");
        lock (_lock)
        {
            if (isNew || string.IsNullOrEmpty(scene.Id))
            {
                scene.Id = "scene_" + Guid.NewGuid().ToString("N")[..8];
                while (_scenes.Any(s => s.Id == scene.Id)) scene.Id += "_1";
                _scenes.Add(scene);
            }
            else
            {
                var idx = _scenes.ToList().FindIndex(s => s.Id == scene.Id);
                if (idx < 0) _scenes.Add(scene);
                else _scenes[idx] = scene;
            }
        }
        ScenesChanged?.Invoke();
        StateChanged?.Invoke();
        return (scene, "");
    }

    public string DeleteScene(string sceneId)
    {
        lock (_lock)
        {
            var scene = _scenes.FirstOrDefault(s => s.Id == sceneId);
            if (scene is null) return "场景不存在";
            _scenes.Remove(scene);
        }
        ScenesChanged?.Invoke();
        StateChanged?.Invoke();
        return "";
    }

    public string ApplyScene(string sceneId)
    {
        lock (_lock)
        {
            var scene = _scenes.FirstOrDefault(s => s.Id == sceneId);
            if (scene is null) return "场景不存在";
            var ids = scene.RuleIds.ToHashSet();
            foreach (var rule in _rules)
            {
                rule.Enabled = ids.Contains(rule.Id);
                if (rule.Enabled) _ruleStatus[rule.Id] = RuleStatus.Waiting;
                else _ruleStatus.Remove(rule.Id);
            }
        }
        AddLog(EventType.Info, "", "应用场景", sceneId);
        StateChanged?.Invoke();
        return "";
    }

    public (string? Json, string Error) ExportRuleJson(string ruleId) =>
        (null, "演示数据源不支持导出规则");

    public (RuleConfig? Rule, string Error) ImportRuleJson(string json) =>
        (null, "演示数据源不支持导入规则");

    /// <summary>写一条日志（演示数据源内部使用，IPC 版由 daemon 日志流推送）。</summary>
    private void AddLog(EventType type, string device, string action, string result)
    {
        lock (_lock)
        {
            // 直接插到列表头部（新→旧），配合 GetRecentLogs 逆序取数；
            // 尾部淘汰 O(1)，不再每次 RemoveAt(0) 整体前移。
            _logs.Insert(0, new LogEntry
            {
                Time = DateTime.Now,
                Type = type,
                Level = type == EventType.Error ? 0 : type == EventType.Warning ? 1 : 2,
                Device = device,
                Action = action,
                Result = result,
            });
            // 演示数据也遵守保留上限，避免无限增长
            while (_logs.Count > 200) _logs.RemoveAt(_logs.Count - 1);
        }
        StateChanged?.Invoke();
    }

    // ---------------------------------------------------------------- 种子数据

    private void SeedDevices()
    {
        var now = DateTime.Now;
        DeviceInfo D(string name, DeviceType type, DeviceState state, string vid, string pid, string desc) =>
            new()
            {
                Identity = new DeviceIdentity
                {
                    Id = $"{vid}:{pid}",
                    PhysicalId = $"{vid}:{pid}",
                    FriendlyName = name,
                    Type = type,
                    Vid = Convert.ToUInt16(vid, 16),
                    Pid = Convert.ToUInt16(pid, 16),
                    Description = desc,
                    Serial = "DEMO" + vid + pid,
                },
                State = state,
                LastSeen = now,
                StableCount = 2,
            };

        _devices.Add(D("罗技 USB 接收器", DeviceType.Usb, DeviceState.Connected, "046D", "C52B", "通用串行总线"));
        _devices.Add(D("Keychron K2 键盘", DeviceType.Usb, DeviceState.Connected, "3434", "0233", "HID 键盘"));
        _devices.Add(D("AirPods Pro", DeviceType.Bluetooth, DeviceState.Connected, "004C", "0102", "蓝牙音频"));
        _devices.Add(D("戴尔 U2723QE", DeviceType.Display, DeviceState.Connected, "10AC", "406C", "显示器"));
        _devices.Add(D("ThinkPad 扩展坞", DeviceType.Usb, DeviceState.Disconnected, "17EF", "3082", "USB 集线器"));
        _devices.Add(D("罗技 M720 鼠标", DeviceType.Bluetooth, DeviceState.Disconnected, "046D", "B015", "蓝牙鼠标"));
        _devices.Add(D("USB 打印机", DeviceType.Pnp, DeviceState.Disabled, "04F9", "02D3", "打印队列"));
    }

    private void SeedRules()
    {
        _rules.Add(new RuleConfig
        {
            Id = "rule-demo-1",
            Name = "接上键盘开工作区",
            Description = L10n.Translate("键盘连接时启动常用办公软件"),
            Enabled = true,
            Priority = 10,
            Conditions = new ConditionGroup
            {
                Logic = LogicOp.And,
                Children =
                {
                    new ConditionNode { DeviceId = "3434:0233", State = ConditionState.Connected },
                    new ConditionNode { DeviceId = "10AC:406C", State = ConditionState.Connected },
                },
            },
            Applications =
            {
                new ApplicationConfig
                {
                    Id = "app-1", Name = "Everything", Path = @"C:\Tools\Everything.exe",
                    InstancePolicy = InstancePolicy.Activate, StartupDelayMs = 1000,
                },
                new ApplicationConfig
                {
                    Id = "app-2", Name = "Terminal", Path = @"C:\Windows\System32\wt.exe",
                    InstancePolicy = InstancePolicy.NewInstance, StartupDelayMs = 2000,
                },
            },
            Disconnect = new DisconnectPolicy
            {
                Action = DisconnectAction.KeepRunning, GracePeriodMs = 5000,
            },
        });

        _rules.Add(new RuleConfig
        {
            Id = "rule-demo-2",
            Name = "拔掉显示器关闭游戏",
            Description = L10n.Translate("外接显示器断开时关闭全屏游戏"),
            Enabled = true,
            Priority = 5,
            Conditions = new ConditionGroup
            {
                Logic = LogicOp.And,
                Children =
                {
                    new ConditionNode { DeviceId = "10AC:406C", State = ConditionState.Disconnected },
                },
            },
            Applications =
            {
                new ApplicationConfig
                {
                    Id = "app-3", Name = "Steam 游戏", Path = @"D:\Games\game.exe",
                    InstancePolicy = InstancePolicy.SingleInstance, StartupDelayMs = 0,
                },
            },
            Disconnect = new DisconnectPolicy
            {
                Action = DisconnectAction.CloseApplication, GracePeriodMs = 8000, ForceTerminate = true,
            },
        });

        _rules.Add(new RuleConfig
        {
            Id = "rule-demo-3",
            Name = "耳机连接触发专注模式",
            Description = L10n.Translate("蓝牙耳机连接后静音提醒（示例，未启用）"),
            Enabled = false,
            Priority = 0,
            Conditions = new ConditionGroup
            {
                Logic = LogicOp.Or,
                Children =
                {
                    new ConditionNode { DeviceId = "004C:0102", State = ConditionState.Connected },
                },
            },
        });
    }

    private void SeedScenes()
    {
        // 演示场景：包含当前已启用的两条规则（场景语义 = 启用集合）
        _scenes.Add(new SceneConfig
        {
            Id = "scene_demo_work",
            Name = "工作模式",
            RuleIds = { "rule-demo-1", "rule-demo-2" },
        });
    }

    private void SeedLogs()
    {
        LogEntry L(DateTime t, EventType type, string device, string rule, string action, string result) =>
            new() { Time = t, Type = type, Device = device, Rule = rule, Action = action, Result = result };

        var now = DateTime.Now;
        _logs.Add(L(now.AddMinutes(-2), EventType.DeviceArrival, "Keychron K2 键盘", "", "设备接入", "已连接"));
        _logs.Add(L(now.AddMinutes(-2), EventType.RuleTriggered, "", "接上键盘开工作区", "规则触发", "条件满足"));
        _logs.Add(L(now.AddMinutes(-2), EventType.AppLaunched, "", "接上键盘开工作区", "启动 Everything", "成功"));
        _logs.Add(L(now.AddMinutes(-2), EventType.AppLaunched, "", "接上键盘开工作区", "启动 Terminal", "成功"));
        _logs.Add(L(now.AddMinutes(-9), EventType.DeviceRemove, "罗技 M720 鼠标", "", "设备移除", "已断开"));
        _logs.Add(L(now.AddMinutes(-14), EventType.Warning, "", "", "蓝牙扫描超时", "已重试"));
        _logs.Add(L(now.AddMinutes(-31), EventType.DisplayChanged, "戴尔 U2723QE", "", "显示器布局变更", "已处理"));
        _logs.Add(L(now.AddMinutes(-47), EventType.AppClosed, "", "拔掉显示器关闭游戏", "进程退出", "正常"));
    }
}
