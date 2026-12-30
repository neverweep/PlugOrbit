using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Windows.Foundation;

namespace PlugOrbit.Helpers;

/// <summary>
/// 自动换行的横向面板（WinUI 无内置 WrapPanel）。
/// 用于规则编辑页「程序控制」复选框组：窗口变窄时自动折行，不再被横向 StackPanel 裁切。
/// 水平排布 + 自定义间距；子元素按 Measure 结果决定列宽，行高取该行最高元素。
/// </summary>
public sealed class WrapPanel : Panel
{
    /// <summary>子元素横向间距（像素）。</summary>
    public double HorizontalSpacing { get; set; }

    /// <summary>子元素纵向间距（像素）。</summary>
    public double VerticalSpacing { get; set; }

    protected override Size MeasureOverride(Size availableSize)
    {
        // 无限宽度时（如放在水平滚动容器里）按单行排布
        double maxWidth = double.IsInfinity(availableSize.Width) ? double.PositiveInfinity : availableSize.Width;
        double lineWidth = 0, lineHeight = 0, totalHeight = 0, widest = 0;
        bool anyLine = false;

        foreach (var child in Children)
        {
            if (child is not UIElement el || el.Visibility == Visibility.Collapsed) continue;
            el.Measure(new Size(maxWidth, double.PositiveInfinity));
            var desired = el.DesiredSize;

            if (anyLine && lineWidth > 0 && lineWidth + HorizontalSpacing + desired.Width > maxWidth)
            {
                widest = Math.Max(widest, lineWidth);
                totalHeight += lineHeight + VerticalSpacing;
                lineWidth = 0;
                lineHeight = 0;
                anyLine = false;
            }
            if (anyLine && lineWidth > 0) lineWidth += HorizontalSpacing;
            lineWidth += desired.Width;
            lineHeight = Math.Max(lineHeight, desired.Height);
            anyLine = true;
        }
        if (anyLine) totalHeight += lineHeight;

        // 返回实际内容宽度（多行取最宽行），而非可用全宽：
        // 之前恒返回全宽导致 HorizontalAlignment=Right / Left 失效（按钮无法贴右）。
        double contentWidth = Math.Max(widest, lineWidth);
        return new Size(double.IsInfinity(maxWidth) ? lineWidth : Math.Min(contentWidth, maxWidth), totalHeight);
    }

    protected override Size ArrangeOverride(Size finalSize)
    {
        double maxWidth = double.IsInfinity(finalSize.Width) ? double.PositiveInfinity : finalSize.Width;
        double x = 0, y = 0, lineHeight = 0;
        bool anyLine = false;

        foreach (var child in Children)
        {
            if (child is not UIElement el || el.Visibility == Visibility.Collapsed) continue;
            var desired = el.DesiredSize;
            if (anyLine && x > 0 && x + HorizontalSpacing + desired.Width > maxWidth)
            {
                y += lineHeight + VerticalSpacing;
                x = 0;
                lineHeight = 0;
                anyLine = false;
            }
            if (anyLine && x > 0) x += HorizontalSpacing;
            el.Arrange(new Rect(x, y, desired.Width, desired.Height));
            x += desired.Width;
            lineHeight = Math.Max(lineHeight, desired.Height);
            anyLine = true;
        }
        return finalSize;
    }
}
