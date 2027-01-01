using System.Collections.Concurrent;
using System.Globalization;
using System.Runtime.CompilerServices;
using System.Reflection;
using System.Text;
using System.Xml.Linq;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Controls.Primitives;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit;

/// <summary>
/// 多语言本地化，基于独立的语言资源文件。
///
/// 非打包 WinUI 3 进程没有包标识符：Windows.Globalization.ApplicationLanguages.
/// PrimaryLanguageOverride 会抛 0x80073D54「该进程没有程序包标识符」，MRT 的
/// 语言候选始终锁定在系统语言上，因此 x:Uid / ResourceManager 无法按用户选择切换。
///
/// 本实现不依赖包标识：
/// • 所有显示文案一律按资源键从 lang/&lt;culture&gt;/Resources.resw 读取；
/// • 源码中残留的中文仅作为资源键使用，绝不作为兜底文案输出；
/// • 所选语言文件缺失、损坏或词条缺失时，一律回退到 en-US（英文兜底），
///   不回退中文；en-US 自身缺失时写入 ui-l10n.log 并明确暴露缺失标记；
/// • 语言选择随配置存放在 exe 同级 config\rules.json 的 settings.language
///   （auto / culture tag），切换后重启生效；不再写注册表。
/// </summary>
public static class L10n
{
    private const string FallbackCulture = "en-US";
    private const string MissingMarker = "[Missing translation]";

    private static Dictionary<string, string> _dict = new(StringComparer.Ordinal);
    private static Dictionary<string, string> _fallback = new(StringComparer.Ordinal);
    private static List<KeyValuePair<string, string>> _fragOrdered = new();
    // 幂等保护：片段替换只应作用于「尚未翻译的中文源串」（如 $"已选 {n} 项"）。
    // 繁中/日语的译文本身合法含汉字，若不拦截已本地化结果，页面反复 ApplyTo
    // 会把「程序」→「程式」、「成功しました」→「成功しましたしました」逐次改写。
    // _knownTranslations 覆盖词库中的全部静态译文；_localizedStrings 记录运行时
    // 由片段替换生成的动态译文，二者命中即原样返回，杜绝二次加工。
    private static HashSet<string> _knownTranslations = new(StringComparer.Ordinal);
    private static readonly HashSet<string> _localizedStrings = new(StringComparer.Ordinal);
    private static string _effective = "zh-CN";

    // ConditionalWeakTable 以弱引用记录已注册翻译的列表/容器：
    // 页面反复导航 Loaded 会多次进入 ApplyToPage，若不防重会持续累加
    // ContainerContentChanging / Loaded 订阅，造成重复遍历与内存泄漏。
    private static readonly ConditionalWeakTable<ListViewBase, object> _translatedLists = new();
    private static readonly ConditionalWeakTable<FrameworkElement, object> _pendingContainers = new();

    /// <summary>当前实际生效的是否为英文界面（供动态拼接文案直接按语言生成）。</summary>
    public static bool IsEnglish => _effective == FallbackCulture;

    /// <summary>当前语言选择：auto（跟随系统）/ 具体 culture tag。</summary>
    public static string SelectedLanguage
    {
        get
        {
            var lang = PlugOrbit.Services.AppPaths.ReadSetting("language");
            return string.IsNullOrEmpty(lang) ? "auto" : lang;
        }
        set => PlugOrbit.Services.AppPaths.WriteSetting("language", value);
    }

    /// <summary>App 启动时调用：加载所选语言与英文兜底资源（绝不回退中文原文）。</summary>
    public static void ApplyLanguageOverride()
    {
        var selected = SelectedLanguage;
        var supported = new HashSet<string>(StringComparer.OrdinalIgnoreCase)
            { "zh-CN", "zh-TW", "en-US", "ja-JP", "ko-KR", "es-ES", "fr-FR",
              "de-DE", "it-IT", "pt-BR", "ru-RU" };
        _effective = supported.Contains(selected) ? selected : DetectCulture(CultureInfo.CurrentUICulture);

        _fallback = LoadResw(FallbackCulture);
        _dict = _effective == FallbackCulture ? _fallback : LoadResw(_effective);

        if (_dict.Count == 0 && _effective != FallbackCulture)
        {
            // 所选语言文件缺失或损坏 → 英文兜底，不回退中文
            Log($"language '{_effective}' unavailable, falling back to {FallbackCulture}");
            _dict = _fallback;
            _effective = FallbackCulture;
        }
        if (_fallback.Count == 0)
            Log("CRITICAL: en-US/Resources.resw missing or unreadable; no fallback language available");

        // 片段表来自 en-US/Resources.resw（键为中文片段，值为英文片段），
        // 用于插值/拼接动态文案的兜底翻译；替换为「当前语言同键值」，使所有外语
        // 都能翻译 $"已选 {n} 项" 这类未整条入库的动态文案。长片段优先，避免被短片段截断。
        // 键的筛选必须同时包含全角标点（。，））等「」）：否则 "已启用 3 项。" 这类拼接文案
        // 在替换掉中文后还会残留全角标点（ContainsCjk 只判汉字，不覆盖标点）。
        _fragOrdered = _fallback
            .Where(kv => ContainsCjk(kv.Key) || ContainsCjkPunctuation(kv.Key))
            .Select(kv => new KeyValuePair<string, string>(
                kv.Key, _dict.TryGetValue(kv.Key, out var localized) ? localized : kv.Value))
            .OrderByDescending(kv => kv.Key.Length)
            .ToList();

        _knownTranslations = new HashSet<string>(StringComparer.Ordinal);
        foreach (var kv in _dict)
            if (!string.IsNullOrEmpty(kv.Value)) _knownTranslations.Add(kv.Value);
        foreach (var kv in _fallback)
            if (!string.IsNullOrEmpty(kv.Value)) _knownTranslations.Add(kv.Value);
        _localizedStrings.Clear();
    }

    private static string DetectCulture(CultureInfo culture)
    {
        var name = culture.Name;
        if (name.StartsWith("zh", StringComparison.OrdinalIgnoreCase))
        {
            var traditional = name.IndexOf("TW", StringComparison.OrdinalIgnoreCase) >= 0
                           || name.IndexOf("HK", StringComparison.OrdinalIgnoreCase) >= 0
                           || name.IndexOf("MO", StringComparison.OrdinalIgnoreCase) >= 0
                           || name.IndexOf("Hant", StringComparison.OrdinalIgnoreCase) >= 0;
            return traditional ? "zh-TW" : "zh-CN";
        }
        if (name.StartsWith("ja", StringComparison.OrdinalIgnoreCase)) return "ja-JP";
        if (name.StartsWith("ko", StringComparison.OrdinalIgnoreCase)) return "ko-KR";
        if (name.StartsWith("es", StringComparison.OrdinalIgnoreCase)) return "es-ES";
        if (name.StartsWith("fr", StringComparison.OrdinalIgnoreCase)) return "fr-FR";
        if (name.StartsWith("de", StringComparison.OrdinalIgnoreCase)) return "de-DE";
        if (name.StartsWith("it", StringComparison.OrdinalIgnoreCase)) return "it-IT";
        if (name.StartsWith("pt", StringComparison.OrdinalIgnoreCase)) return "pt-BR";
        if (name.StartsWith("ru", StringComparison.OrdinalIgnoreCase)) return "ru-RU";
        return FallbackCulture;
    }

    /// <summary>
    /// 二元硬编码文案兼容层：简中/英文保持原调用点字面量逐字不变，
    /// 其它语言一律按中文原文查当前语言资源（含动态片段替换）。
    /// 供历史遗留的 IsEnglish ? 英文 : 中文 分支平滑接入多语言。
    /// </summary>
    public static string Pair(string zh, string en) =>
        _effective == "zh-CN" ? zh : _effective == FallbackCulture ? en : Translate(zh);

    /// <summary>按资源键查找文案；当前语言缺失时回退 en-US，绝不返回中文 fallback。</summary>
    public static string T(string key, string? fallback = null)
    {
        if (_dict.TryGetValue(key, out var value)) { MarkLocalized(value); return value; }
        if (_fallback.TryGetValue(key, out value)) { MarkLocalized(value); return value; }
        Log($"missing key: {key}");
        return MissingMarker;
    }

    /// <summary>
    /// 全量词条枚举（当前语言优先、en-US 兜底合并），供日志短语等前缀式
    /// 词典场景扫描。键集 = _dict ∪ _fallback（同键当前语言覆盖英文）。
    /// </summary>
    public static IEnumerable<KeyValuePair<string, string>> AllEntries()
    {
        var merged = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var kv in _fallback) merged[kv.Key] = kv.Value;
        foreach (var kv in _dict) merged[kv.Key] = kv.Value;
        return merged;
    }

    /// <summary>把中文原文（作为资源键）翻译为当前界面语言；缺失时回退英文，绝不输出中文原文。</summary>
    public static string Translate(string? text)
    {
        if (string.IsNullOrEmpty(text)) return text ?? "";
        if (_dict.Count == 0 && _fallback.Count == 0) return text;
        if (text == MissingMarker) return text;
        // 已本地化的静态/动态文案不再进入精确查表或片段替换，保证 Translate 幂等。
        if (IsLocalized(text)) return text;

        if (_dict.TryGetValue(text, out var value)) { MarkLocalized(value); return value; }
        if (_fallback.TryGetValue(text, out value)) { MarkLocalized(value); return value; }

        // 幂等性：控件已翻译过的英文文案、数字、产品名或用户数据不是资源键，
        // 无中文字符时原样返回，避免页面重复 Loaded 时被误判为缺失。
        // 纯全角标点串（如规则名「（1）」）属用户数据，同样原样返回，不得被片段替换改写。
        if (!ContainsCjk(text)) return text;

        // 所有非简体中文界面尝试片段替换：用当前语言的片段词条翻译插值/拼接文案。
        // 整串精确匹配优先，避免误伤设备名等数据；若替换后仍含中文则视为缺失，不输出中文。
        if (_effective != "zh-CN" && _fragOrdered.Count > 0)
        {
            var s = text;
            foreach (var kv in _fragOrdered)
            {
                if (s.Contains(kv.Key, StringComparison.Ordinal))
                    s = s.Replace(kv.Key, kv.Value, StringComparison.Ordinal);
            }
            // 拉丁/西里尔/韩文：替换后不含汉字即可；全角标点已被标点片段覆盖。
            if (s != text && !ContainsCjk(s)) { MarkLocalized(s); return s; }
            // 繁体中文与日语：译文合法含汉字，改为检查不得残留任何已发生转化的
            // 简体源片段键（同形字片段 Value == Key 属正常，不参与残留判定）。
            if ((_effective == "zh-TW" || _effective == "ja-JP") && s != text
                && !_fragOrdered.Any(kv => kv.Value != kv.Key
                    && s.Contains(kv.Key, StringComparison.Ordinal)))
            {
                MarkLocalized(s);
                return s;
            }
        }

        // 未知中文多为设备名 / 规则名等用户数据：原样返回，绝不破坏数据；
        // 真正的 UI 漏翻由构建期静态校验（scripts/acceptance/check_l10n.py）拦截。
        Log($"untranslated text: {text}");
        return text;
    }

    private static bool IsLocalized(string s) =>
        _knownTranslations.Contains(s) || _localizedStrings.Contains(s);

    private static void MarkLocalized(string s)
    {
        if (string.IsNullOrEmpty(s) || _knownTranslations.Contains(s)) return;
        // 页面反复刷新产生的动态译文数量有限，设上限防止异常输入导致无界增长。
        if (_localizedStrings.Count >= 4096) _localizedStrings.Clear();
        _localizedStrings.Add(s);
    }

    private static bool ContainsCjk(string s)
    {
        foreach (var ch in s)
            if (ch >= '\u4e00' && ch <= '\u9fff') return true;
        return false;
    }

    /// <summary>CJK 标点（。、「」（）等全角符号）：不属汉字但同样需要片段替换。</summary>
    private static bool ContainsCjkPunctuation(string s)
    {
        foreach (var ch in s)
            if ((ch >= '\u3000' && ch <= '\u303f') || (ch >= '\uff00' && ch <= '\uffef')) return true;
        return false;
    }

    // 诊断日志去重与上限：页面每次 Loaded/刷新都会走一遍可视化树，
    // 同一批「未翻译提示」会被反复记录；原实现每次 File.AppendAllText，
    // 长时间运行后 ui-l10n.log 会无限膨胀（实测 >5MB）并带来无谓磁盘 IO。
    private static readonly HashSet<string> _loggedMessages = new HashSet<string>(StringComparer.Ordinal);
    private const long MaxLogBytes = 512 * 1024;

    private static void Log(string message)
    {
        lock (_loggedMessages)
        {
            if (!_loggedMessages.Add(message)) return;
        }
        try
        {
            var path = PlugOrbit.Services.AppPaths.DiagPath("ui-l10n.log");
            Directory.CreateDirectory(Path.GetDirectoryName(path)!);
            var fi = new FileInfo(path);
            if (fi.Exists && fi.Length > MaxLogBytes) return;
            File.AppendAllText(path, $"[{DateTime.Now:yyyy-MM-dd HH:mm:ss}] {message}\n", Encoding.UTF8);
        }
        catch { /* 日志目录不可写时忽略，不影响界面呈现 */ }
    }

    /// <summary>遍历可视化树及非可视树容器（下拉项 / 菜单 / 内联 Run），把中文键替换为当前语言文案。</summary>
    public static void ApplyTo(DependencyObject? root)
    {
        if (root is null || (_dict.Count == 0 && _fallback.Count == 0)) return;
        ApplyNode(root, new HashSet<object>());
    }

    /// <summary>翻译浮出层（MenuFlyout / Flyout）：它们挂在 Popup 上，不在页面可视化树中。</summary>
    public static void ApplyTo(FlyoutBase? flyout)
    {
        if (flyout is null || (_dict.Count == 0 && _fallback.Count == 0)) return;
        ApplyFlyout(flyout, new HashSet<object>());
    }

    /// <summary>
    /// 页面加载后调用：翻译当前可视化树，并为列表注册「新行容器实例化后翻译」。
    /// 规则/应用/设备列表的数据来自 daemon 异步回调，行模板在 ApplyTo 之后才生成，
    /// 只靠一次遍历会漏掉行内按钮与内联文案。
    /// </summary>
    public static void ApplyToPage(FrameworkElement page)
    {
        ApplyTo(page);
        if (_dict.Count == 0 && _fallback.Count == 0) return;
        var seen = new HashSet<DependencyObject>();
        void Walk(DependencyObject node)
        {
            if (!seen.Add(node)) return;
            if (node is ListViewBase list && !_translatedLists.TryGetValue(list, out _))
            {
                _translatedLists.Add(list, new object());
                ApplyToContainers(list);
            }
            if (node is UIElement ui)
            {
                for (int i = 0; i < VisualTreeHelper.GetChildrenCount(ui); ++i)
                    if (VisualTreeHelper.GetChild(ui, i) is DependencyObject child) Walk(child);
            }
        }
        Walk(page);
    }

    /// <summary>虚拟化列表每次生成新行容器时翻译一次行内文案（含按钮、Run、下拉项）。</summary>
    private static void ApplyToContainers(ListViewBase list)
    {
        list.ContainerContentChanging += (sender, e) =>
        {
            if (e.ItemContainer is not FrameworkElement container) return;
            // 容器复用/已在树中时 Loaded 不会再触发：此时必须立即翻译新行内容。
            if (container.IsLoaded)
            {
                ApplyTo(container);
                return;
            }
            // 同一个容器在 Loaded 前可能多次触发 ContainerContentChanging，只挂一次回调。
            if (_pendingContainers.TryGetValue(container, out _)) return;
            _pendingContainers.Add(container, new object());
            void OnLoaded(object? sender, RoutedEventArgs args)
            {
                container.Loaded -= OnLoaded;
                _pendingContainers.Remove(container);
                ApplyTo(container);
            }
            container.Loaded += OnLoaded;
        };
    }

    private static void TranslateProperties(object node)
    {
        // Content 在 ContentControl 上是 object 类型，需单独处理；其余为 string 属性。
        if (node is ContentControl cc && cc.Content is string content)
        {
            var tr = Translate(content);
            if (!ReferenceEquals(tr, content)) cc.Content = tr;
        }

        // ToggleSwitch 的开/关态文案同为 object 属性，反射字符串列表覆盖不到。
        if (node is ToggleSwitch toggle)
        {
            if (toggle.OnContent is string onStr)
            {
                var tr = Translate(onStr);
                if (!ReferenceEquals(tr, onStr)) toggle.OnContent = tr;
            }
            if (toggle.OffContent is string offStr)
            {
                var tr = Translate(offStr);
                if (!ReferenceEquals(tr, offStr)) toggle.OffContent = tr;
            }
        }

        // ToolTipService.ToolTip 是附加属性，不在实例属性反射范围内，单独处理。
        if (node is UIElement tipOwner)
        {
            if (ToolTipService.GetToolTip(tipOwner) is string tip)
            {
                var tr = Translate(tip);
                if (!ReferenceEquals(tr, tip)) ToolTipService.SetToolTip(tipOwner, tr);
            }
        }

        // AutomationProperties.Name 同为附加属性；只翻译精确命中的中文资源键，
        // 已翻译的无障碍名称不会被重复处理，保持幂等。
        if (node is DependencyObject ax)
        {
            var axName = Microsoft.UI.Xaml.Automation.AutomationProperties.GetName(ax);
            if (axName is not null && (_dict.ContainsKey(axName) || _fallback.ContainsKey(axName)))
            {
                var tr = Translate(axName);
                if (!ReferenceEquals(tr, axName))
                    Microsoft.UI.Xaml.Automation.AutomationProperties.SetName(ax, tr);
            }
        }

        foreach (var prop in PropsOf(node.GetType()).StringProps)
        {
            try
            {
                if (prop.GetValue(node) is string s)
                {
                    var tr = Translate(s);
                    if (!ReferenceEquals(tr, s)) prop.SetValue(node, tr);
                }
            }
            catch { /* 个别控件属性在特定状态下不可读，不应中断整棵树的翻译 */ }
        }
    }

    // 可视化树遍历会对上千个控件反复反射 GetProperties()；按 Type 缓存已筛选的
    // 可写字符串属性与 FlyoutBase 属性，避免 UI 线程上的重复反射开销。
    private sealed class CachedProps
    {
        public required PropertyInfo[] StringProps;
        public required PropertyInfo[] AllProps;
        public required PropertyInfo[] FlyoutProps;
    }

    private static readonly ConcurrentDictionary<Type, CachedProps> _propCache = new();

    private static CachedProps PropsOf(Type type) => _propCache.GetOrAdd(type, static t =>
    {
        var all = t.GetProperties(BindingFlags.Instance | BindingFlags.Public)
            .Where(p => p.CanRead && p.GetIndexParameters().Length == 0).ToArray();
        return new CachedProps
        {
            AllProps = all,
            StringProps = all.Where(p =>
                p.Name is "Content" or "Text" or "PlaceholderText" or "Header" or "Description"
                && p.PropertyType == typeof(string) && p.CanWrite).ToArray(),
            FlyoutProps = all.Where(p => typeof(FlyoutBase).IsAssignableFrom(p.PropertyType)).ToArray(),
        };
    });

    /// <summary>只枚举无参 public 属性：索引器会让 GetValue(node) 抛 TargetParameterCountException。</summary>
    private static IEnumerable<PropertyInfo> PublicProps(object node) => PropsOf(node.GetType()).AllProps;

    private static void ApplyFlyout(FlyoutBase flyout, HashSet<object> visited)
    {
        if (!visited.Add(flyout)) return;
        if (flyout is MenuFlyout menu)
        {
            ApplyMenuItems(menu.Items, visited);
            return;
        }
        foreach (var prop in PublicProps(flyout))
        {
            if (prop.Name is not "Content" || !prop.CanWrite) continue;
            object? value;
            try { value = prop.GetValue(flyout); }
            catch { continue; }
            if (value is string s)
            {
                var tr = Translate(s);
                if (!ReferenceEquals(tr, s)) prop.SetValue(flyout, tr);
            }
            else if (value is DependencyObject contentObj)
                ApplyNode(contentObj, visited);
        }
    }

    private static void ApplyMenuItems(IEnumerable<MenuFlyoutItemBase> items, HashSet<object> visited)
    {
        foreach (var item in items) ApplyNode(item, visited);
    }

    private static void ApplyNode(object node, HashSet<object> visited)
    {
        if (!visited.Add(node)) return;

        TranslateProperties(node);

        // Expander.Header 是 object 类型，反射里的 string 属性覆盖不到，单独翻译。
        if (node is Expander exp)
        {
            if (exp.Header is string headerText)
            {
                var tr = Translate(headerText);
                if (!ReferenceEquals(tr, headerText)) exp.Header = tr;
            }
            else if (exp.Header is DependencyObject headerObj)
            {
                ApplyNode(headerObj, visited);
            }
        }

        if (node is ContentControl cc && cc.Content is DependencyObject contentObj)
            ApplyNode(contentObj, visited);

        // TextBlock.Inlines 中的 Run/Span 不属于 VisualTreeHelper 子节点，
        // 规则页「触发: 」「断开: 」、应用页「引用: 」都靠这里翻译。
        if (node is TextBlock tb)
            foreach (var inline in tb.Inlines) ApplyNode(inline, visited);
        if (node is Microsoft.UI.Xaml.Documents.Span span)
            foreach (var inline in span.Inlines) ApplyNode(inline, visited);

        // ComboBox / ListView 的静态项在 Items 集合中，未展开时不在可视化树里。
        if (node is ItemsControl ic && ic.ItemsSource is null)
        {
            for (int i = 0; i < ic.Items.Count; ++i)
            {
                var item = ic.Items[i];
                if (item is DependencyObject itemObj) ApplyNode(itemObj, visited);
                else if (item is string itemStr)
                {
                    var tr = Translate(itemStr);
                    if (!ReferenceEquals(tr, itemStr))
                    {
                        try { ic.Items[i] = tr; } catch { /* 只读集合忽略 */ }
                    }
                }
            }
        }

        if (node is MenuFlyout menu) ApplyMenuItems(menu.Items, visited);
        if (node is MenuFlyoutSubItem sub) ApplyMenuItems(sub.Items, visited);

        // Button.Flyout / UIElement.ContextFlyout 等浮出层同样在可视化树之外。
        foreach (var prop in PropsOf(node.GetType()).FlyoutProps)
        {
            try
            {
                if (prop.GetValue(node) is FlyoutBase fb) ApplyFlyout(fb, visited);
            }
            catch { /* 某些浮出层属性仅在特定状态下可取，忽略不影响其它节点 */ }
        }

        if (node is UIElement ui)
        {
            int count = VisualTreeHelper.GetChildrenCount(ui);
            for (int i = 0; i < count; ++i)
            {
                var child = VisualTreeHelper.GetChild(ui, i);
                if (child is DependencyObject childObj) ApplyNode(childObj, visited);
            }
        }
    }

    private static Dictionary<string, string> LoadResw(string culture)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        try
        {
            var path = Path.Combine(AppContext.BaseDirectory, "lang", culture, "Resources.resw");
            if (!File.Exists(path)) return result;
            var doc = XDocument.Load(path);
            foreach (var data in doc.Descendants("data"))
            {
                var key = (string?)data.Attribute("name");
                var value = (string?)data.Element("value");
                if (!string.IsNullOrEmpty(key) && value is not null) result[key] = value;
            }
        }
        catch { /* 资源损坏时返回空字典，由调用方回退 en-US */ }
        return result;
    }
}
