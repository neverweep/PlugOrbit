using System.Text;

namespace PlugOrbit.Helpers;

/// <summary>
/// UI 侧诊断日志（写 <c>%LOCALAPPDATA%\PlugOrbit\ui-diag.log</c>）。
///
/// 为什么不复用 App.OnLaunched 里那个 Trace：那是局部函数，只在启动流程里有效；
/// 而这里要记录的是「运行期页面刷新失败」。这类失败原先完全静默 ——
/// 既没崩溃日志也没界面提示，只能靠人眼发现「数字不对」。
///
/// 两条硬约束：
/// <list type="number">
///   <item>绝不抛异常。日志代码把宿主搞挂是真实存在过的失败方式（见 App.xaml.cs 里的注释，
///         ui-crash.log 中已出现过因文件被占用抛 IOException 的记录）。</item>
///   <item>限制总量。页面刷新是高频路径，一条推送就能触发几次，
///         不节流会把磁盘写穿。这里按「同类消息 1 秒内只记 1 条」去重，并限制文件大小。</item>
/// </list>
/// </summary>
public static class Diag
{
    private static readonly object _lock = new();
    private static string? _path;
    private static long _lines;
    private static string _lastKey = "";
    private static long _lastAt;

    /// <summary>同一类消息的最小记录间隔（毫秒）。</summary>
    private const int DedupeMs = 1000;

    /// <summary>超过这个行数就整体截断重写，避免无限增长。</summary>
    private const long MaxLines = 2000;

    public static void Log(string message)
    {
        try
        {
            var now = Environment.TickCount64;

            // 节流：同一条消息 1 秒内只落一次盘。
            // 用消息前缀作为 key，避免「每次 tick 都写一行」把日志刷爆。
            var key = message.Length > 80 ? message[..80] : message;
            lock (_lock)
            {
                if (key == _lastKey && now - _lastAt < DedupeMs) return;
                _lastKey = key;
                _lastAt = now;
            }

            Append(message);
        }
        catch
        {
            // 诊断代码不得影响业务
        }
    }

    private static void Append(string message)
    {
        var path = _path ??= Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "PlugOrbit", "ui-diag.log");

        lock (_lock)
        {
            var dir = Path.GetDirectoryName(path);
            if (!string.IsNullOrEmpty(dir)) Directory.CreateDirectory(dir);

            // 先判断是否要轮转：只读一次行数，避免每行都 stat
            if (_lines == 0 && File.Exists(path))
            {
                _lines = CountLines(path);
            }

            if (_lines >= MaxLines)
            {
                // 简单轮转：保留后一半，丢弃前一半（不需要历史精确，只需要现场）
                var kept = new StringBuilder();
                var all = File.ReadAllLines(path);
                var from = all.Length / 2;
                for (var i = from; i < all.Length; i++) kept.AppendLine(all[i]);
                File.WriteAllText(path, kept.ToString());
                _lines = all.Length - from;
            }

            File.AppendAllText(path, $"[{DateTime.Now:HH:mm:ss.fff}] {message}\n");
            _lines++;
        }
    }

    private static long CountLines(string path)
    {
        long n = 0;
        using var reader = new StreamReader(path, Encoding.UTF8, false);
        while (reader.ReadLine() is not null) n++;
        return n;
    }
}
