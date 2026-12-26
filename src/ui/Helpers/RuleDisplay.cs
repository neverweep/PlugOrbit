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
        // 逻辑连接词用中文（与 EnumText.Logic 一致），取反组标注「取反」
        var join = group.Logic == Models.LogicOp.And ? " 且 " : " 或 ";
        var text = string.Join(join, parts);
        return group.Logic == Models.LogicOp.Not ? "取反（" + text + "）" : text;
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
            var head = $"条件组：{EnumText.Logic(n.Group.Logic)}（{n.Group.Children.Count} 项）";
            return n.Group.Children.Count == 0 ? head + "（空组，永不成立）" : head;
        }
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

    /// <summary>设备类型专有条件的单行摘要（有专有设置时取代普通状态文本）。</summary>
    public static string SpecificDescribe(Models.ConditionNode n)
    {
        static string Sym(Models.MatchMode m) => m switch
        {
            Models.MatchMode.Exact => "=",
            Models.MatchMode.Wildcard => "通配 ",
            Models.MatchMode.Regex => "正则 ",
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
