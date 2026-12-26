using PlugOrbit.Models;
using Microsoft.UI;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;

namespace PlugOrbit.Helpers;

/// <summary>
/// 规则诊断报告：只读展示每条规则当前条件求值明细、引擎运行状态、
/// 一句话诊断（为什么触发 / 为什么没触发）与最近的相关日志。
/// 与「试运行」的分工：试运行预览「如果触发会启动什么」，诊断解释「现在为什么这样」。
/// </summary>
public static class RuleDiagnoseView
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
                MaxHeight = 560,
                HorizontalScrollMode = ScrollMode.Disabled,
            },
            CloseButtonText = L10n.Translate("关闭"),
            DefaultButton = ContentDialogButton.Close,
        };
        await dialog.ShowAsync();
    }

    /// <summary>构建可嵌入的诊断面板（测试钩子可直接检查文本节点）。</summary>
    public static StackPanel BuildContent(IReadOnlyList<DryRunRule> plans)
    {
        var root = new StackPanel { Spacing = 12 };
        root.Children.Add(new TextBlock
        {
            Text = L10n.Translate(
                "诊断只读反映当前设备状态与引擎运行情况，不会启动或关闭任何程序。" +
                   "「试运行」用于预览触发后的计划动作，本面板用于排查为什么触发或未触发。"),
            FontSize = 12,
            Opacity = 0.7,
            TextWrapping = TextWrapping.Wrap,
        });
        if (plans.Count == 0)
        {
            root.Children.Add(new TextBlock { Text = L10n.Translate("暂无可诊断的规则。"), Opacity = 0.7 });
            return root;
        }
        foreach (var plan in plans) root.Children.Add(BuildRule(plan));
        return root;
    }

    private static Border BuildRule(DryRunRule plan)
    {
        var panel = new StackPanel { Spacing = 6 };
        var rt = plan.Runtime;
        panel.Children.Add(new TextBlock
        {
            Text = L10n.Translate(
                $"{plan.Name}　[{rt?.StatusText ?? (plan.Enabled ? "未知" : "已禁用")}]" +
                   (plan.Enabled ? "" : "（规则已禁用）")),
            FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            TextWrapping = TextWrapping.Wrap,
        });
        panel.Children.Add(new TextBlock
        {
            Text = L10n.Translate(string.IsNullOrEmpty(plan.Diagnosis) ? "诊断：—" : "诊断：" + plan.Diagnosis),
            FontSize = 12,
            TextWrapping = TextWrapping.Wrap,
            Foreground = plan.Matched ? SuccessBrush : MutedBrush,
        });

        if (rt is not null)
        {
            var when = rt.LastExecutedMs > 0
                ? DateTimeOffset.FromUnixTimeMilliseconds((long)rt.LastExecutedMs)
                    .ToLocalTime().ToString("HH:mm:ss")
                : "从未执行";
            var last = rt.ExecuteCount > 0
                ? $"最近结果：{(rt.LastResultSuccess ? "成功" : "失败")}" +
                  (string.IsNullOrEmpty(rt.LastResultMessage) ? "" : "（" + rt.LastResultMessage + "）")
                : "最近结果：尚无执行记录";
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate($"执行次数：{rt.ExecuteCount}　·　最近执行：{when}　·　{last}"),
                FontSize = 12,
                Opacity = 0.75,
                TextWrapping = TextWrapping.Wrap,
            });
        }

        panel.Children.Add(new TextBlock
        {
            Text = L10n.Translate("当前条件求值"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
        });
        DryRunView.AppendCondition(panel, plan.Conditions, 0);
        if (plan.Exclusions.Children.Count > 0)
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate(
                    plan.Exclusions.Met
                    ? "排除条件 —— 命中，本规则被否决："
                    : "排除条件 —— 未命中，不拦截触发："),
                FontSize = 12,
                FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            });
            DryRunView.AppendCondition(panel, plan.Exclusions, 0);
        }

        if (plan.RecentLogs.Count > 0)
        {
            panel.Children.Add(new TextBlock
            {
                Text = L10n.Translate("最近相关日志"), FontSize = 12, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold,
            });
            foreach (var log in plan.RecentLogs)
            {
                var text = $"{log.Time:HH:mm:ss} [{log.Type}] " +
                           (string.IsNullOrEmpty(log.Action) ? "" : log.Action + " ") +
                           (string.IsNullOrEmpty(log.Result) ? "" : log.Result);
                panel.Children.Add(new Border
                {
                    Child = new TextBlock
                    {
                        Text = text, FontSize = 12, TextWrapping = TextWrapping.Wrap, Opacity = 0.85,
                    },
                    Margin = new Thickness(14, 2, 0, 2),
                });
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
}
