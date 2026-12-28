using System.Threading;
using System.Threading.Tasks;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;

namespace PlugOrbit.Helpers;

/// <summary>
/// ContentDialog 统一调度：WinUI 3 同一时刻只允许一个 ContentDialog 打开，
/// 并发 ShowAsync 会抛 COMException 0x80000019（"Only a single ContentDialog can be open"）。
///
/// 多个异步按钮回调（如清空日志确认、保存失败提示、试运行报告）可能在同一个
/// 按钮被连点或后台刷新报错时同时触发；异常从 async void 事件处理器逸出会
/// 直接把 UI 进程带走（见 2026-12-28 12:41 ui-crash.log）。
/// 这里用信号量串行化所有对话框，并在弹出失败时只写诊断日志、不再上抛。
/// </summary>
public static class DialogHost
{
    private static readonly SemaphoreSlim Gate = new(1, 1);

    /// <summary>串行展示对话框；XamlRoot 尚未就绪或弹出失败时返回 None，不抛异常。</summary>
    public static async Task<ContentDialogResult> ShowAsync(ContentDialog dialog)
    {
        if (dialog is null) return ContentDialogResult.None;
        if (dialog.XamlRoot is null) return ContentDialogResult.None;

        await Gate.WaitAsync();
        try
        {
            // 等待期间页面可能已卸载，XamlRoot 失效时直接放弃
            if (dialog.XamlRoot is null) return ContentDialogResult.None;
            return await dialog.ShowAsync();
        }
        catch (Exception ex)
        {
            Diag.Log($"DialogHost.ShowAsync 失败: {ex.GetType().Name}: {ex.Message}");
            return ContentDialogResult.None;
        }
        finally
        {
            Gate.Release();
        }
    }
}

/// <summary>便于现有调用点以扩展方法形式替换 <c>ShowAsync()</c>。</summary>
public static class ContentDialogExtensions
{
    public static Task<ContentDialogResult> ShowDialogAsync(this ContentDialog dialog) =>
        DialogHost.ShowAsync(dialog);
}
