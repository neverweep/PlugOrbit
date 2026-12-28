using PlugOrbit.Helpers;
using PlugOrbit.Models;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit.Helpers;

/// <summary>
/// 试运行结果的可视化：规则页「试运行全部」与编辑器「试运行草稿」共用。
/// 报告逐条件解释命中情况、每个程序的计划动作与延迟，明确提示不会真的启动程序。
/// </summary>
public static class DryRunView
{
    private static Brush SuccessBrush =>
        Application.Current?.Resources.TryGetValue("HlSuccessBrush", out var b) == true && b is Brush br
            ? br : new SolidColorBrush(Colors.LightGreen);

    private static Brush MutedBrush =>
        Application.Current?.Resources.TryGetValue("HlCaptionBrush", out var b) == true && b is Brush br
            ? br : new SolidColorBrush(Colors.Gray);

    public static async Task ShowAsync(XamlRoot root, IReadOnlyList<DryRunRule> plans, string title)
    {
        var dialog = new ContentDialog
        {
            XamlRoot = root,
            Title = title,
            Content = new ScrollViewer
            {
                Content = BuildContent(plans),
                MaxHeight = 520,
                HorizontalScrollMode = ScrollMode.Disabled,
            },
            CloseButtonText = L10n.Translate("关闭"),
            DefaultButton = ContentDialogButton.Close,
        };
        await dialog.ShowDialogAsync();
    }

    /// <summary>构建可嵌入的报告面板（测试钩子可用它检查文本节点）。</summary>
    public static StackPanel BuildContent(IReadOnlyList<DryRunRule> plans)
    {
        var root = new StackPanel { Spacing = 12 };
        root.Children.Add(new TextBlock
        {
            Text = L10n.Translate("试运行只求值设备条件与程序状态，不会启动或关闭任何程序。"),
            FontSize = 12,
            Opacity = 0.7,
            TextWrapping = TextWrapping.Wrap,
        });

        if (plans.Count == 0)
        {
            root.Children.Add(new TextBlock { Text = L10n.Translate("没有可试运行的规则。"), Opacity = 0.7 });
            return root;
        }

        foreach (var plan in plans) root.Children.Add(BuildRule(plan));
        return root;
    }

    private static Border BuildRule(DryRunRule plan)
    {
        var panel = new StackPanel { Spacing = 6 };
        panel.Children.Add(new TextBlock
        {
            Text = L10n.Translate(
                $"{plan.Name}　{(plan.Matched ? "条件满足" : "条件不满足")}" +
                   (plan.Enabled ? "" : "（规则已禁用）")),
            FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
        });
        panel.Children.Add(new TextBlock
        {
            Text = L10n.Translate($"预计延迟 {plan.DelayMs} 毫秒　·　断开策略：{plan.DisconnectSummary}"),
            FontSize = 12,
            Opacity = 0.7,
            TextWrapping = TextWrapping.Wrap,
        });
        if (!string.IsNullOrWhiteSpace(plan.ExecutionSummary))
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate("执行策略：" + plan.ExecutionSummary),
                FontSize = 12,
                Opacity = 0.7,
                TextWrapping = TextWrapping.Wrap,
            });
        }

        panel.Children.Add(new TextBlock { Text = L10n.Translate("条件解释"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
        AppendCondition(panel, plan.Conditions, 0);

        // 排除条件：有配置时单独展示求值结果（任一命中即否决整条规则）
        if (plan.Exclusions.Children.Count > 0)
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate(
                    plan.Exclusions.Met
                    ? "排除条件（任一命中即否决）—— 命中，本规则被否决："
                    : "排除条件（任一命中即否决）—— 未命中，不拦截触发："),
                FontSize = 12,
                FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            });
            AppendCondition(panel, plan.Exclusions, 0);
        }

        panel.Children.Add(new TextBlock { Text = L10n.Translate("计划动作"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
        if (plan.Actions.Count == 0)
        {
            panel.Children.Add(Indent(new TextBlock { Text = L10n.Translate("（未绑定程序）"), FontSize = 12, Opacity = 0.7 }, 1));
        }
        foreach (var action in plan.Actions)
        {
            var text = $"{action.AppName}　→　{action.ActionText}" +
                       (action.DelayMs > 0 ? $"（{action.DelayMs} 毫秒后）" : "") +
                       $"\n　　{action.Reason}";
            panel.Children.Add(Indent(new TextBlock
            {
                Text = text,
                FontSize = 12,
                TextWrapping = TextWrapping.Wrap,
                Foreground = action.Action == 0 ? SuccessBrush : MutedBrush,
            }, 1));
        }

        // 服务动作摘要（只读展示，试运行不会真正控制服务）
        if (plan.Services.Count > 0)
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate("服务动作"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            });
            foreach (var line in plan.Services)
            {
                panel.Children.Add(Indent(new TextBlock
                {
                    Text = line, FontSize = 12, TextWrapping = TextWrapping.Wrap, Opacity = 0.85,
                }, 1));
            }
        }

        // 动作链步骤摘要（daemon DryRun 生成；试运行不会真正执行）
        if (plan.ActionStepSummary.Count > 0)
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate("动作链步骤"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            });
            foreach (var line in plan.ActionStepSummary)
            {
                panel.Children.Add(Indent(new TextBlock
                {
                    Text = line, FontSize = 12, TextWrapping = TextWrapping.Wrap, Opacity = 0.85,
                }, 1));
            }
        }

        var border = new Border
        {
            Child = panel,
            CornerRadius = new CornerRadius(6),
            Padding = new Thickness(12),
            BorderThickness = new Thickness(1),
        };
        if (Application.Current?.Resources.TryGetValue("HlSubtleBackgroundBrush", out var bg) == true && bg is Brush brush)
            border.Background = brush;
        if (Application.Current?.Resources.TryGetValue("HlDividerBrush", out var bd) == true && bd is Brush bdBrush)
            border.BorderBrush = bdBrush;
        return border;
    }

    /// <summary>把条件树逐节点追加到面板（试运行与诊断共用）。</summary>
    public static void AppendCondition(StackPanel panel, DryRunCondition node, int depth)
    {
        var mark = node.Met ? "✓" : "✗";
        var text = node.IsGroup
            ? $"{mark} {node.Logic}（{node.Children.Count} 项）"
            : $"{mark} {node.Detail}";
        panel.Children.Add(Indent(new TextBlock
        {
            Text = text,
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = node.Met ? SuccessBrush : MutedBrush,
        }, depth));
        foreach (var child in node.Children) AppendCondition(panel, child, depth + 1);
    }

    private static UIElement Indent(UIElement element, int depth) =>
        new Border { Child = element, Margin = new Thickness(depth * 14, 2, 0, 2) };
}
