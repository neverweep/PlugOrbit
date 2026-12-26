using PlugOrbit.Models;

namespace PlugOrbit.Helpers;

/// <summary>
/// Windows 启动项命令解析（对齐老 UI RuleEditor.cpp 的导入逻辑）：
/// • 注册表 Run 值："C:\x\a.exe" -min / 无引号带空格路径 / %windir% 环境变量 → 拆出 exe 与参数；
/// • 启动文件夹 .lnk：通过 WScript.Shell 解析出真实目标与参数（零外部依赖）。
/// </summary>
public static class StartupItemResolver
{
    /// <summary>解析启动项原始命令。返回 (exePath, arguments)；exe 为空表示无法解析。</summary>
    public static (string Exe, string Args) Resolve(StartupItemInfo item)
    {
        if (string.IsNullOrWhiteSpace(item.Command)) return ("", "");

        // .lnk 快捷方式 → COM 解析目标（解析失败回退为 .lnk 原路径，仍可由 ShellExecute 启动）
        if (item.Command.EndsWith(".lnk", StringComparison.OrdinalIgnoreCase))
        {
            var (target, args) = ResolveShortcut(item.Command);
            return string.IsNullOrWhiteSpace(target) ? (item.Command, "") : (target, args);
        }

        // 注册表命令行 → 引号感知拆分
        return ParseStartupCommand(item.Command);
    }

    /// <summary>
    /// 引号感知拆分："C:\Program Files\x.exe" -q / C:\x.exe arg / C:\Program Files\x.exe --flag。
    /// 无引号带空格路径按「最长的已存在的文件」渐进匹配；环境变量（%windir% 等）先展开。
    /// 与 C++ 侧 utils::ParseStartupCommand 语义一致。
    /// </summary>
    public static (string Exe, string Args) ParseStartupCommand(string command)
    {
        command = command.Trim();
        if (command.Length == 0) return ("", "");

        // 展开环境变量（%windir%\system32\x.exe 之类）
        var expanded = Environment.ExpandEnvironmentVariables(command);

        if (expanded[0] == '"')
        {
            int close = expanded.IndexOf('"', 1);
            if (close > 0)
            {
                return (expanded[1..close], expanded[(close + 1)..].TrimStart());
            }
            // 引号不闭合：整体视为路径
            return (expanded.Trim('"'), "");
        }

        // 无引号：从左到右尝试每个空格切分点，第一个「确实存在」的文件即为 exe；
        // 这样 "C:\Program Files\App\a.exe --flag" 不会被错拆成 C:\Program。
        int space = expanded.IndexOf(' ');
        while (space > 0)
        {
            var candidate = expanded[..space];
            if (File.Exists(candidate))
            {
                return (candidate, expanded[(space + 1)..].TrimStart());
            }
            space = expanded.IndexOf(' ', space + 1);
        }

        // 整体是一个存在的文件（无参数）
        if (File.Exists(expanded)) return (expanded, "");

        // 无任何命中：退化为「第一个空格前是 exe」（注册表命令行的常见朴素形态）
        space = expanded.IndexOf(' ');
        return space < 0 ? (expanded, "") : (expanded[..space], expanded[(space + 1)..].TrimStart());
    }

    /// <summary>最近一次快捷方式解析失败的诊断信息（成功时为 null；供排查 COM 环境）。</summary>
    public static string? LastResolveError { get; private set; }

    /// <summary>
    /// 解析 .lnk 的目标路径与参数。走 WScript.Shell（IDispatch 后期绑定）——
    /// 比手工声明 IShellLinkW/IPersistFile vtable 稳健得多（后者在 .NET 10 下
    /// Load/GetPath 稳定返回空结果，见 2026-12-21 工作日志）。失败返回空串（不抛异常）。
    /// </summary>
    public static (string Target, string Args) ResolveShortcut(string lnkPath)
    {
        try
        {
            var shellType = Type.GetTypeFromProgID("WScript.Shell");
            if (shellType is null)
            {
                LastResolveError = "WScript.Shell ProgID 不可用";
                return ("", "");
            }
            dynamic shell = Activator.CreateInstance(shellType)!;
            dynamic shortcut = shell.CreateShortcut(lnkPath);
            string target = (string)shortcut.TargetPath;
            string args = (string)shortcut.Arguments;
            if (string.IsNullOrWhiteSpace(target))
            {
                LastResolveError = "快捷方式无目标路径";
                return ("", "");
            }
            LastResolveError = null;
            return (target, args);
        }
        catch (Exception ex)
        {
            // COM 不可用 / 非法快捷方式：退化为空（调用方回退 .lnk 原路径），记录原因供诊断
            LastResolveError = ex.Message;
            return ("", "");
        }
    }
}
