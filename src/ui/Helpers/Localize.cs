using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Helpers;

/// <summary>
/// 本地化 ToolTip 附加属性。
/// XAML 写法（页面根节点需 xmlns:loc="using:PlugOrbit.Helpers"）：
///   loc:Localize.Tip="Tip.Device.Scan|重新扫描"
/// 竖线前是 Resources.resw 的资源键（随界面语言取中英文）；竖线后的历史兜底文案已忽略，
/// 资源缺失时一律回退 en-US，绝不回退中文。代码里动态创建的控件用 <see cref="Apply"/>。
/// </summary>
public sealed class Localize : DependencyObject
{
    public static readonly DependencyProperty TipProperty =
        DependencyProperty.RegisterAttached("Tip", typeof(string), typeof(Localize),
            new PropertyMetadata(null, OnTipChanged));

    public static void SetTip(DependencyObject d, string value) => d.SetValue(TipProperty, value);

    public static string GetTip(DependencyObject d) => (string)d.GetValue(TipProperty);

    private static void OnTipChanged(DependencyObject d, DependencyPropertyChangedEventArgs e)
    {
        if (e.NewValue is not string raw || raw.Length == 0) return;
        SetToolTip(d, Resolve(raw));
    }

    /// <summary>给代码创建的控件设置本地化 ToolTip（key 查 resw，缺失时回退 en-US）。</summary>
    public static void Apply(DependencyObject d, string key, string fallback)
    {
        SetToolTip(d, L10n.T(key));
    }

    private static string Resolve(string raw)
    {
        var bar = raw.IndexOf('|');
        var key = bar >= 0 ? raw[..bar] : raw;
        return L10n.T(key);
    }

    private static void SetToolTip(DependencyObject d, string tip)
    {
        if (string.IsNullOrEmpty(tip) || d is not UIElement) return;
        ToolTipService.SetToolTip(d, tip);
    }
}
