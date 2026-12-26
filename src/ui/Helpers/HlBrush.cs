using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit.Helpers;

/// <summary>
/// 主题感知的画刷查找。
/// ==================================================================
/// Application.Current.Resources[key] 索引器按 App 级主题解析，不感知
/// MainWindow.ApplyTheme 在根元素上设置的主题，浅色模式下会拿到启动时
/// 钉死的深色刷子（白字配浅底不可读的成因之一）。
/// 这里改为从 ThemeDictionaries 按 scope.ActualTheme（元素解析后的实际
/// 主题）取值；取不到（如 HighContrast 变体缺失）时回退普通索引器查找。
/// </summary>
public static class HlBrush
{
    public static Brush Get(string key, FrameworkElement? scope)
    {
        var resources = Application.Current.Resources;
        // ActualTheme 只会是 Light/Dark（高对比度下也如此），
        // 缺 HC 变体时走回退分支，行为与旧索引器查找一致。
        var themeKey = scope?.ActualTheme == ElementTheme.Light ? "Light" : "Dark";
        if (resources.ThemeDictionaries.TryGetValue(themeKey, out var themed)
            && themed is ResourceDictionary dict
            && dict.TryGetValue(key, out var value)
            && value is Brush brush)
        {
            return brush;
        }
        return (Brush)resources[key];
    }
}
