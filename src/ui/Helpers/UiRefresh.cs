using Microsoft.UI.Dispatching;

namespace PlugOrbit.Helpers;

/// <summary>
/// 页面刷新的统一入口：把「取数」和「写控件」彻底分开。
///
/// <para>
/// 为什么需要它（实测崩过一次）：
/// 页面原来的写法是
/// <code>DispatcherQueue.TryEnqueue(() =&gt; { var rules = _service.GetRules(); ... 写控件 ... });</code>
/// 也就是在 <b>UI 线程的派发回调里做同步 IPC</b>。daemon 不回应时这条链上有两种死法：
/// </para>
/// <list type="number">
///   <item>没有超时（旧代码）：UI 线程永久停在 ReadFrame 上 → 界面「卡死」，
///        进程还在但 Responding=False、CPU 增量为 0。</item>
///   <item>有超时（Request 加了 5 秒上限后）：UI 线程 5 秒后收到 TimeoutException。
///        这个异常从派发回调里逸出，没人接，WinRT 把它包成 stowed exception
///        （事件日志 <c>0xc000027b</c> + <c>combase.dll 800705b4</c>）→ <b>进程直接被杀</b>。
///        也就是说「给卡死加超时」若不配合异常处理，等于把死锁升级成崩溃。</item>
/// </list>
///
/// <para>
/// 现在的契约：<see cref="Post{T}"/> 在后台线程完成取数（可以慢慢等、可以超时），
/// 只有拿到结果后才回 UI 线程；UI 线程上只发生控件赋值这种不会阻塞的事。
/// 任何一侧抛异常都只记录、不上抛 —— 页面刷新失败绝不允许带走整个进程。
/// </para>
/// </summary>
public static class UiRefresh
{
    /// <summary>
    /// 后台取数 → UI 写控件。
    /// </summary>
    /// <param name="dispatcher">页面的 DispatcherQueue（构造函数里捕获，避免回调里晚取）。</param>
    /// <param name="fetch">后台线程执行的取数委托；允许抛异常。</param>
    /// <param name="apply">UI 线程执行的结果应用委托；允许抛异常。</param>
    /// <param name="onError">可选错误回调，同样在 UI 线程执行（用于把原因写到状态栏）。</param>
    public static void Post<T>(
        DispatcherQueue dispatcher,
        Func<T> fetch,
        Action<T> apply,
        Action<Exception>? onError = null)
    {
        if (dispatcher is null) return;

        _ = System.Threading.Tasks.Task.Run(() =>
        {
            T value;
            try
            {
                value = fetch();
            }
            catch (Exception ex)
            {
                // 取数失败（超时/断连）：回 UI 线程报告原因，绝不上抛
                TryEnqueue(dispatcher, () => Guard(() => onError?.Invoke(ex), "onError"));
                return;
            }

            TryEnqueue(dispatcher, () =>
            {
                Guard(() => apply(value), "apply");
            });
        });
    }

    /// <summary>无返回值的版本（只需要「刷新一下」语义的场景）。</summary>
    public static void Post(
        DispatcherQueue dispatcher,
        Action fetch,
        Action apply,
        Action<Exception>? onError = null)
    {
        Post<object?>(dispatcher, () => { fetch(); return null; }, _ => apply(), onError);
    }

    /// <summary>
    /// 投递到 UI 线程并吞掉回调内的异常。
    ///
    /// 这是本类存在的最硬的理由：<b>从 <c>DispatcherQueue</c> 回调里逸出的异常会杀进程</b>，
    /// 不是记日志、不是跳对话框，而是 stowed exception + 进程终止。
    /// 因此凡是派发进 UI 线程的代码，边界上必须有一道 catch。
    /// </summary>
    public static void TryEnqueue(DispatcherQueue dispatcher, Action work)
    {
        bool queued;
        try
        {
            queued = dispatcher.TryEnqueue(() => Guard(work, "dispatch"));
        }
        catch
        {
            // 队列本身关闭（应用退出中）
            queued = false;
        }
        if (!queued)
        {
            // 入队失败通常意味着窗口正在销毁，此时刷新没有意义
            return;
        }
    }

    /// <summary>执行并吞异常；失败写诊断日志（页面刷新问题不该静默无痕）。</summary>
    private static void Guard(Action work, string where)
    {
        try
        {
            work();
        }
        catch (Exception ex)
        {
            Diag.Log($"UiRefresh[{where}] 失败: {ex.GetType().Name}: {ex.Message}");
        }
    }
}
