using PlugOrbit.Helpers;

namespace PlugOrbit;

/// <summary>规则显示辅助：条件/断开策略摘要（供规则页与编辑器共用）。</summary>
public static class RuleDisplay
{
    /// <summary>
    /// 设备 Id → 显示名解析器（由 LauncherServiceProvider 在接入数据源时注册）。
    /// 返回 null 表示解析失败，调用方回退到裸 Id。
    /// 为什么需要它：条件树和规则列表展示的是 DeviceId（如 USB\VID_…），
    /// 用户根本无法对应到具体设备 —— 必须渲染成友好名称。
    /// </summary>
    public static Func<string, string?>? DeviceNameResolver { get; set; }

    /// <summary>设备 Id 条件的展示名：group: 前缀渲染为分组，其余走解析器回退裸 Id。</summary>
    private static string DeviceDisplayText(string deviceId)
    {
        if (deviceId.StartsWith("group:", StringComparison.Ordinal))
            return "分组：" + deviceId[6..];
        var name = DeviceNameResolver?.Invoke(deviceId);
        return string.IsNullOrWhiteSpace(name) ? deviceId : name!;
    }

    /// <summary>条件组的单行摘要，嵌套组用方括号包裹（对齐老 UI 的展示习惯）。</summary>
    public static string ConditionSummary(Models.ConditionGroup group)
    {
        var parts = group.Children.Select(n => n.IsGroup
            ? "[" + ConditionSummary(n.Group) + "]"
            : NodeText(n));
        // 逻辑连接词与取反标注随界面语言；中文与 EnumText.Logic 保持一致
        bool en = L10n.IsEnglish;
        var join = group.Logic == Models.LogicOp.And ? (en ? " and " : " 且 ")
                                                    : (en ? " or " : " 或 ");
        var text = string.Join(join, parts);
        return group.Logic == Models.LogicOp.Not
            ? (en ? "Not (" + text + ")" : "取反（" + text + "）")
            : text;
    }

    private static string NodeText(Models.ConditionNode n) => ConditionText(n);

    /// <summary>
    /// 单个条件叶子的展示文本：设备 Id 形态与属性匹配形态分别渲染。
    /// </summary>
    public static string ConditionText(Models.ConditionNode n)
    {
        // 明确标出「条件组」，与设备页的「设备组」（group:名称）区分开
        if (n.IsGroup)
        {
            var head = L10n.IsEnglish
                ? $"Condition group: {EnumText.Logic(n.Group.Logic)} ({n.Group.Children.Count} item(s))"
                : $"条件组：{EnumText.Logic(n.Group.Logic)}（{n.Group.Children.Count} 项）";
            return n.Group.Children.Count == 0
                ? head + (L10n.IsEnglish ? " (empty, never met)" : "（空组，永不成立）")
                : head;
        }
        // 事件源叶子（进程 / 窗口 / 定时）：独立于设备快照的第三形态条件
        if (n.IsSource) return SourceText(n.Source);
        var parts = new List<string>();
        if (!string.IsNullOrWhiteSpace(n.DeviceId))
        {
            parts.Add(DeviceDisplayText(n.DeviceId));
        }
        else
        {
            // 属性匹配形态：一级/二级分类 + 名称/属性模式
            var head = n.Type != Models.DeviceType.Unknown
                ? DeviceDisplay.TypeText(n.Type)
                : n.Category != Models.DeviceCategory.Unknown
                    ? DeviceDisplay.CategoryText(n.Category)
                    : "任意设备";
            parts.Add(head);
            var nameDesc = n.Name.Describe("名称");
            if (nameDesc.Length > 0) parts.Add(nameDesc);
            var propDesc = PropertyDescribe(n);
            if (propDesc.Length > 0) parts.Add(propDesc);
        }
        var specific = SpecificDescribe(n);
        return string.Join(" · ", parts) + " · " +
               (specific.Length > 0 ? specific : EnumText.Condition(n.State));
    }

    /// <summary>事件源条件（进程 / 窗口 / 定时）的单行摘要，按当前界面语言生成。</summary>
    public static string SourceText(Models.EventSourceCondition s)
    {
        bool en = L10n.IsEnglish;
        switch (s.Type)
        {
            case Models.EventSourceType.Process:
                var p = s.Process.Describe(en ? "Process" : "进程", en);
                if (p.Length == 0) p = en ? "any process" : "任意进程";
                return s.ProcessEvent == Models.ProcessEventKind.NotRunning
                    ? (en ? p + " not running" : p + " 未运行")
                    : (en ? p + " running" : p + " 运行中");
            case Models.EventSourceType.Window:
                var w = new List<string> { en ? "Foreground window" : "前台窗口" };
                var title = s.WindowTitle.Describe(en ? "Title" : "标题", en);
                if (title.Length > 0) w.Add(title);
                var cls = s.WindowClass.Describe(en ? "Class" : "类名", en);
                if (cls.Length > 0) w.Add(cls);
                return string.Join(" · ", w);
            case Models.EventSourceType.Schedule:
                var days = new List<string>();
                string[] names = en
                    ? new[] { "Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun" }
                    : new[] { "周一", "周二", "周三", "周四", "周五", "周六", "周日" };
                for (int i = 0; i < 7; i++)
                    if ((s.ScheduleDaysMask & (1 << i)) != 0) days.Add(names[i]);
                var dayText = days.Count == 0 ? (en ? "no weekday" : "未选星期")
                    : days.Count == 7 ? (en ? "every day" : "每天")
                    : string.Join(en ? ", " : "、", days);
                return en ? $"Scheduled {s.ScheduleTimeText} · {dayText}"
                          : $"定时 {s.ScheduleTimeText} · {dayText}";
            case Models.EventSourceType.Power:
                return s.PowerCond switch
                {
                    Models.PowerConditionType.OnBattery => en ? "Power: on battery" : "电源：电池供电",
                    Models.PowerConditionType.BatteryBelow =>
                        en ? $"Power: battery below {s.BatteryPercent}%" : $"电源：电量低于 {s.BatteryPercent}%",
                    Models.PowerConditionType.Charging => en ? "Power: charging" : "电源：正在充电",
                    _ => en ? "Power: on AC" : "电源：交流供电",
                };
            case Models.EventSourceType.Session:
                return s.SessionCond switch
                {
                    Models.SessionConditionType.Unlocked => en ? "Session: unlocked" : "会话：解锁",
                    Models.SessionConditionType.LoggedOn => en ? "Session: logged on" : "会话：已登录",
                    Models.SessionConditionType.LoggedOff => en ? "Session: logged off" : "会话：未登录",
                    _ => en ? "Session: locked" : "会话：锁屏",
                };
            case Models.EventSourceType.Service:
            {
                var svc = string.IsNullOrEmpty(s.ServiceName) ? (en ? "(unspecified)" : "（未指定）") : s.ServiceName;
                return s.ServiceCond == Models.ServiceConditionType.Stopped
                    ? (en ? $"Service {svc}: stopped" : $"服务 {svc}：已停止")
                    : (en ? $"Service {svc}: running" : $"服务 {svc}：运行中");
            }
            default:
                return en ? "Event source" : "事件源";
        }
    }

    /// <summary>动作链的单行摘要（按步骤顺序拼接）。</summary>
    public static string ActionStepsSummary(Models.RuleConfig rule)
    {
        if (rule.ActionSteps is null || rule.ActionSteps.Count == 0) return "";
        var parts = new List<string>();
        foreach (var s in rule.ActionSteps)
        {
            if (!s.Enabled) continue;
            parts.Add(ActionStepText(s, rule));
        }
        return parts.Count == 0 ? "" : string.Join(" → ", parts);
    }

    /// <summary>单个动作步骤的展示文本。</summary>
    public static string ActionStepText(Models.ActionStep s, Models.RuleConfig? rule = null)
    {
        switch (s.Kind)
        {
            case Models.ActionStepKind.Wait:
                return $"等待 {s.DelayMs} 毫秒";
            case Models.ActionStepKind.RunApplication:
                var app = rule?.Applications.FirstOrDefault(a => a.Id == s.TargetApplicationId);
                return "启动程序 " + (app is null ? (string.IsNullOrEmpty(s.TargetApplicationId) ? "（未选择）" : s.TargetApplicationId) : app.Name);
            case Models.ActionStepKind.KillApplication:
            {
                // 终止程序（v1.8.1）：与启动程序同源，显示程序名/Id + 关闭方式
                var kApp = rule?.Applications.FirstOrDefault(a => a.Id == s.TargetApplicationId);
                var kLabel = kApp is null
                    ? (string.IsNullOrEmpty(s.TargetApplicationId) ? "（未选择）" : s.TargetApplicationId)
                    : kApp.Name;
                var kVerb = L10n.IsEnglish ? "Kill application " : L10n.Translate("终止程序 ");
                var kSuffix = s.ForceKill
                    ? L10n.Translate("（宽限期后强杀）")
                    : L10n.Translate("（仅发送关闭消息）");
                return kVerb + kLabel + kSuffix;
            }
            case Models.ActionStepKind.RunService:
            {
                var name = string.IsNullOrEmpty(s.TargetServiceName) ? "（未选择）" : s.TargetServiceName;
                if (L10n.IsEnglish)
                {
                    var text = (s.ServiceStart ? "Start service " : "Stop service ") + name;
                    if (s.ServiceWaitForState)
                        text += $" (wait until {(s.ServiceTargetState == 1 ? "stopped" : "running")}"
                                + (s.ServiceWaitTimeoutMs > 0 ? $", timeout {s.ServiceWaitTimeoutMs} ms" : "") + ")";
                    return text;
                }
                var zh = (s.ServiceStart ? "启动服务 " : "停止服务 ") + name;
                if (s.ServiceWaitForState)
                    zh += "（等待达到 " + (s.ServiceTargetState == 1 ? "已停止" : "正在运行")
                          + (s.ServiceWaitTimeoutMs > 0 ? "，超时 " + s.ServiceWaitTimeoutMs + " ms" : "") + "）";
                return zh;
            }
            case Models.ActionStepKind.SetDefaultAudio:
                return L10n.IsEnglish ? "Set default audio device" : "切换默认音频设备";
            case Models.ActionStepKind.SetAudioVolume:
                return L10n.IsEnglish ? "Set system volume / mute" : "设置系统音量/静音";
            case Models.ActionStepKind.SetServiceStartType:
            {
                var type = s.ServiceStartType == 2 ? "自动" : s.ServiceStartType == 4 ? "已禁用" : "手动";
                var enType = s.ServiceStartType == 2 ? "Automatic" : s.ServiceStartType == 4 ? "Disabled" : "Manual";
                var tName = string.IsNullOrEmpty(s.TargetServiceName) ? "（未选择）" : s.TargetServiceName;
                return L10n.IsEnglish
                    ? $"Change start type of service {tName} to {enType}"
                    : $"修改服务 {tName} 启动类型为 {type}";
            }
            case Models.ActionStepKind.FileOperation:
            {
                var op = s.FileOp switch
                {
                    1 => L10n.Translate("复制目录（递归）"),
                    2 => L10n.Translate("移动文件 / 重命名"),
                    3 => L10n.Translate("创建目录（含父目录）"),
                    _ => L10n.Translate("复制文件"),
                };
                var src = string.IsNullOrEmpty(s.FileSource) ? L10n.Translate("（未选择）") : s.FileSource;
                var dst = string.IsNullOrEmpty(s.FileDestination) ? L10n.Translate("（未选择）") : s.FileDestination;
                var tail = s.FileOverwrite ? L10n.Translate("（允许覆盖）") : "";
                return s.FileOp == 3
                    ? op + " " + dst + tail
                    : op + " " + src + L10n.Translate(" → ") + dst + tail;
            }
            case Models.ActionStepKind.TriggerRule:
                return "触发规则 " + (string.IsNullOrEmpty(s.TargetRuleId) ? "（未选择）" : s.TargetRuleId);
            case Models.ActionStepKind.RunCommand:
            {
                var cmd = string.IsNullOrEmpty(s.CommandLine) ? "（空）" : s.CommandLine;
                // 脚本引擎步骤（审计 1.12）：摘要加上引擎标识，便于和 cmd 步骤区分
                var engine = s.UsePowerShell ? " [PowerShell]" : "";
                if (L10n.IsEnglish)
                {
                    var suffix = s.WaitCompletion
                        ? (s.TimeoutMs > 0 ? $" (wait, timeout {s.TimeoutMs} ms)" : " (wait)")
                        : "";
                    return "Run command " + cmd + suffix + engine;
                }
                return "执行命令 " + cmd + engine;
            }
            default:
                return "动作";
        }
    }

    /// <summary>设备类型专有条件的单行摘要（有专有设置时取代普通状态文本）。</summary>
    public static string SpecificDescribe(Models.ConditionNode n)
    {
        static string Sym(Models.MatchMode m) => m switch
        {
            Models.MatchMode.Exact => "=",
            Models.MatchMode.Wildcard => "通配 ",
            Models.MatchMode.Regex => "正则 ",
            Models.MatchMode.NotContains => "不含 ",
            _ => "含 ",
        };
        static string Op(Models.CountCompare op) => op switch
        {
            Models.CountCompare.Equal => "=",
            Models.CountCompare.GreaterOrEqual => ">=",
            Models.CountCompare.LessThan => "<",
            Models.CountCompare.LessOrEqual => "<=",
            _ => ">",
        };
        return n.Specific switch
        {
            Models.SpecificCondition.NetworkLink =>
                "有线网卡" + (n.LinkConnected != 0 ? "已连接" : "未连接"),
            Models.SpecificCondition.WifiSsid =>
                "无线网络 " + (n.WifiMode switch
                {
                    Models.WifiSsidCondition.ConnectedTo => "连接到 SSID " + Sym(n.Ssid.Mode) + n.Ssid.Pattern,
                    Models.WifiSsidCondition.DisconnectedFrom => "断开 SSID " + Sym(n.Ssid.Mode) + n.Ssid.Pattern,
                    Models.WifiSsidCondition.AnyConnected => "连接到任意 SSID",
                    Models.WifiSsidCondition.NoneConnected => "未连接任何 SSID",
                    _ => "",
                }),
            Models.SpecificCondition.DeviceCount =>
                "接入数量 " + Op(n.CountOp) + " " + n.CountValue,
            _ => "",
        };
    }

    /// <summary>属性匹配条件的属性段描述（容量用专用表达式展示）。</summary>
    private static string PropertyDescribe(Models.ConditionNode n)
    {
        if (string.IsNullOrEmpty(n.PropertyKey) || n.Property.IsEmpty) return "";
        return n.PropertyKey switch
        {
            "volume_label" => n.Property.Describe("卷标"),
            "drive_letter" => n.Property.Describe("盘符"),
            "capacity" => "容量 " + n.Property.Pattern,
            "ssid" => n.Property.Describe("SSID"),
            "ip" => n.Property.Describe("IP"),
            "model" => n.Property.Describe("型号"),
            "device_id" => n.Property.Describe("设备ID"),
            "mac" => n.Property.Describe("MAC"),
            "link" => n.Property.Describe("链路"),
            "adapter" => n.Property.Describe("网卡"),
            "mounted" => n.Property.Describe("已挂载"),
            "media" => n.Property.Describe("介质"),
            "bus_type" => n.Property.Describe("总线"),
            "vid" => n.Property.Describe("VID"),
            "pid" => n.Property.Describe("PID"),
            _ => n.Property.Describe(n.PropertyKey),
        };
    }

    /// <summary>断开策略的单行摘要。</summary>
    public static string DisconnectSummary(Models.DisconnectPolicy d) => L10n.Translate(d.Action switch
    {
        Models.DisconnectAction.KeepRunning => "保持运行",
        Models.DisconnectAction.CloseApplication => $"关闭程序（{d.GracePeriodMs / 1000.0:0.#} 秒宽限）",
        Models.DisconnectAction.NoAction => "断开不动作",
        Models.DisconnectAction.CustomAction => $"断开后执行自定义程序（延迟 {d.CustomDelayMs} 毫秒）",
        _ => "",
    });

    /// <summary>规则级断开摘要（v4 起停止策略归属到每个程序）：各程序策略相同则合并显示，不同则逐个列出。</summary>
    public static string DisconnectSummary(Models.RuleConfig rule)
    {
        if (rule.Applications.Count == 0) return "保持运行";
        var texts = rule.Applications
            .Select(a => (label: string.IsNullOrWhiteSpace(a.Name) ? a.Path : a.Name,
                          text: DisconnectSummary(a.Disconnect ?? new Models.DisconnectPolicy())))
            .ToList();
        if (texts.All(t => t.text == texts[0].text)) return texts[0].text;
        return string.Join("；", texts.Select(t => $"{t.label}：{t.text}"));
    }
}
