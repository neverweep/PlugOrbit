using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Text.Json;
using PlugOrbit.Models;

namespace PlugOrbit.Services;

/// <summary>
/// 卸载清理：清除自启动、配置、日志与注册表设置，让用户可以直接删除程序目录。
///
/// 所有数据都位于 exe 同级（config\rules.json、logs\）或 Windows 为用户程序登记的
/// 少量系统位置（HKCU Run、HKCU\SOFTWARE\PlugOrbit、免 UAC 计划任务）。
/// 清理顺序经过设计：
///   1) 先让 daemon 以「不保存配置」的方式退出（system.quit save_config=false），
///      否则 daemon 退出流程的 ConfigManager::save 会把已删除的 rules.json 重新写回；
///   2) 再恢复被规则转移的 Windows 启动项（否则删除规则后用户的其它自启程序会一直禁用）；
///   3) 然后删除自启动、配置、日志、旧版 %LOCALAPPDATA% 诊断目录与注册表键。
/// 清理失败的项目只记录路径，由界面提示用户手动删除；本类不产生任何界面文案。
/// </summary>
public static class Uninstaller
{
    public sealed class Result
    {
        /// <summary>未能删除的路径或系统项（界面提示用户手动处理）。</summary>
        public List<string> ResidualPaths { get; } = new();

        /// <summary>未能恢复的已转移启动项名称。</summary>
        public List<string> UnrestoredStartupNames { get; } = new();
    }

    private const string RunKeyPath = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Run";
    private const string ApprovedRunPath =
        @"SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run";
    private const string ApprovedFolderPath =
        @"SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\StartupFolder";
    private const string AppRegistryKey = @"SOFTWARE\PlugOrbit";

    public static Result Run()
    {
        var result = new Result();

        // 防止卸载期间看门狗/daemon.exiting 自动退出界面打断清理；最终由调用方退出。
        LauncherServiceProvider.BeginUninstallShutdown();

        var configJson = TryReadConfigText();

        StopDaemon();

        RestoreTransferredStartupItems(configJson, result);
        RemoveAutostart(result);
        RemoveElevationTask(result);
        DeleteConfigFiles(result);
        DeleteLogs(configJson, result);
        TryDeleteDirectory(AppPaths.LegacyDataDir, result);
        TryDeleteRegistryTree();
        return result;
    }

    // ---------------------------------------------------------------- 配置文件读取

    private static string TryReadConfigText()
    {
        try
        {
            return File.Exists(AppPaths.ConfigPath) ? File.ReadAllText(AppPaths.ConfigPath) : "";
        }
        catch
        {
            return "";
        }
    }

    // ---------------------------------------------------------------- 停止 daemon

    private static void StopDaemon()
    {
        // 优先走 IPC 协商退出：save_config=false 时 daemon 不写回配置。
        // 必须先发请求（管道仍连接）再断开本地连接，否则请求会因管道已销毁而失败。
        if (LauncherServiceProvider.Ipc is { } ipc)
        {
            try { ipc.RequestQuit(saveConfig: false); } catch { }
            try { ipc.MarkDisconnected(); } catch { }
        }

        var daemonPath = Path.Combine(AppPaths.BaseDir, "PlugOrbit.Daemon.exe");
        var deadline = Environment.TickCount64 + 4000;
        while (Environment.TickCount64 < deadline)
        {
            var procs = FindDaemonProcesses(daemonPath);
            if (procs.Count == 0) return;
            Thread.Sleep(150);
        }

        // 仍未退出：硬终止（硬终止不触发 shutdownDaemon，也不会写回配置）。
        foreach (var p in FindDaemonProcesses(daemonPath))
        {
            try { p.Kill(entireProcessTree: false); } catch { }
            try { p.WaitForExit(2000); } catch { }
        }
        Thread.Sleep(300);
    }

    private static List<Process> FindDaemonProcesses(string daemonPath)
    {
        var list = new List<Process>();
        foreach (var p in Process.GetProcessesByName("PlugOrbit.Daemon"))
        {
            var keep = false;
            try
            {
                var path = QueryProcessPath(p);
                if (!string.IsNullOrEmpty(path) &&
                    string.Equals(Path.GetFullPath(path), Path.GetFullPath(daemonPath),
                        StringComparison.OrdinalIgnoreCase))
                {
                    keep = true;
                }
            }
            catch { }
            if (keep) list.Add(p);
            else p.Dispose();
        }
        return list;
    }

    private const uint ProcessQueryLimitedInformation = 0x1000;

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr OpenProcess(uint access, bool inherit, int pid);

    [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern bool QueryFullProcessImageNameW(IntPtr hProcess, uint flags,
        System.Text.StringBuilder exeName, ref uint size);

    [DllImport("kernel32.dll")]
    private static extern bool CloseHandle(IntPtr handle);

    /// <summary>读取进程可执行文件路径（跨权限也适用 PROCESS_QUERY_LIMITED_INFORMATION）。</summary>
    private static string QueryProcessPath(Process p)
    {
        IntPtr h = OpenProcess(ProcessQueryLimitedInformation, false, p.Id);
        if (h == IntPtr.Zero) return "";
        try
        {
            var sb = new System.Text.StringBuilder(1024);
            uint size = (uint)sb.Capacity;
            return QueryFullProcessImageNameW(h, 0, sb, ref size) ? sb.ToString() : "";
        }
        finally
        {
            CloseHandle(h);
        }
    }

    // ---------------------------------------------------------------- 恢复被转移的启动项

    private static void RestoreTransferredStartupItems(string configJson, Result result)
    {
        if (string.IsNullOrWhiteSpace(configJson)) return;
        try
        {
            using var doc = JsonDocument.Parse(configJson);
            if (!doc.RootElement.TryGetProperty("rules", out var rules) ||
                rules.ValueKind != JsonValueKind.Array) return;
            foreach (var rule in rules.EnumerateArray())
            {
                if (!rule.TryGetProperty("applications", out var apps) ||
                    apps.ValueKind != JsonValueKind.Array) continue;
                foreach (var a in apps.EnumerateArray())
                {
                    var name = Str(a, "source_startup_name");
                    var cat = Int(a, "source_startup_category", -1);
                    var isHklm = Bool(a, "source_startup_is_hklm");
                    var appName = Str(a, "name");
                    if (string.IsNullOrWhiteSpace(name) || cat is < 0 or > 3) continue;
                    if (cat == 4) continue;   // MSIX 启动项不归本程序禁用
                    // 只恢复处于禁用状态的原启动项，避免把用户手动启用的项再动一遍。
                    if (!IsStartupDisabled(cat, name, isHklm)) continue;
                    var app = new ApplicationConfig
                    {
                        Name = appName,
                        Path = Str(a, "path"),
                        SourceStartupName = name,
                        SourceStartupCategoryInt = cat,
                        SourceStartupIsHklm = isHklm,
                    };
                    var err = LocalCapabilities.RestoreStartupItem(app);
                    if (!string.IsNullOrEmpty(err))
                        result.UnrestoredStartupNames.Add(name);
                }
            }
        }
        catch { /* 配置损坏时跳过恢复，不影响其余清理 */ }
    }

    private static string Str(JsonElement e, string key) =>
        e.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.String
            ? (v.GetString() ?? "") : "";

    private static int Int(JsonElement e, string key, int fallback) =>
        e.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.Number
            ? v.GetInt32() : fallback;

    private static bool Bool(JsonElement e, string key) =>
        e.TryGetProperty(key, out var v) && v.ValueKind == JsonValueKind.True;

    private static bool IsStartupDisabled(int category, string name, bool isHklm)
    {
        try
        {
            var root = isHklm ? Microsoft.Win32.Registry.LocalMachine : Microsoft.Win32.Registry.CurrentUser;
            var path = category is 0 or 1 ? ApprovedRunPath : ApprovedFolderPath;
            var valueName = category is 0 or 1 ? name : name + ".lnk";
            using var key = root.OpenSubKey(path);
            if (key?.GetValue(valueName) is byte[] bytes && bytes.Length > 0)
                return (bytes[0] & 0x01) != 0;
            // 无审批标记 = 启用状态；只有旧版 DISABLED_ 改名遗留才算禁用。
            if (category is 0 or 1)
            {
                using var run = root.OpenSubKey(RunKeyPath);
                if (run?.GetValue("DISABLED_" + name) is not null && run.GetValue(name) is null)
                    return true;
            }
            return false;
        }
        catch
        {
            return false;
        }
    }

    // ---------------------------------------------------------------- 自启动 / 提权任务

    private static void RemoveAutostart(Result result)
    {
        // 只删指向当前 exe 的 Run\PlugOrbit（复用 ApplyAutoStart 的归属判断）。
        LocalCapabilities.ApplyAutoStart(new Settings());
        try
        {
            using var run = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(RunKeyPath, writable: true);
            if (run is not null)
            {
                // 旧版改名前的值名：仅当指向本目录或已失效时删除。
                if (run.GetValue("HardwareLauncher") is string legacy && !string.IsNullOrEmpty(legacy))
                {
                    var exe = ExeFromCommand(legacy);
                    var belongs = string.IsNullOrEmpty(exe) || !File.Exists(exe) ||
                                  IsUnderBaseDir(exe);
                    if (belongs) run.DeleteValue("HardwareLauncher", throwOnMissingValue: false);
                }
                // 任务管理器「启动」页留下的大拇指审批记录：仅当 Run\PlugOrbit 不存在或
                // 指向本安装目录时才删除，避免误删另一安装实例（如 portable/正式版）的记录。
                var current = run.GetValue("PlugOrbit") as string;
                var currentExe = ExeFromCommand(current ?? "");
                var ours = string.IsNullOrEmpty(current) ||
                           string.IsNullOrEmpty(currentExe) || IsUnderBaseDir(currentExe);
                if (ours)
                {
                    using var approved = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(
                        ApprovedRunPath, writable: true);
                    approved?.DeleteValue("PlugOrbit", throwOnMissingValue: false);
                }
            }
        }
        catch (Exception ex)
        {
            result.ResidualPaths.Add("HKCU\\" + RunKeyPath + "\\PlugOrbit (" + ex.Message + ")");
        }
    }

    private static string ExeFromCommand(string cmd)
    {
        var s = cmd.TrimStart();
        if (s.Length > 0 && s[0] == '"')
        {
            int end = s.IndexOf('"', 1);
            return end > 1 ? s.Substring(1, end - 1) : "";
        }
        int sp = s.IndexOf(' ');
        return sp < 0 ? s : s.Substring(0, sp);
    }

    private static bool IsUnderBaseDir(string path)
    {
        try
        {
            var dir = Path.GetFullPath(AppPaths.BaseDir).TrimEnd('\\') + "\\";
            return Path.GetFullPath(path).StartsWith(dir, StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return false;
        }
    }

    private static void RemoveElevationTask(Result result)
    {
        try
        {
            if (!Elevation.TaskExists()) return;
            if (!Elevation.DeleteElevationTask())
                result.ResidualPaths.Add("Task Scheduler: PlugOrbit.AdminLaunch");
        }
        catch
        {
            result.ResidualPaths.Add("Task Scheduler: PlugOrbit.AdminLaunch");
        }
    }

    // ---------------------------------------------------------------- 配置 / 日志 / 注册表

    private static void DeleteConfigFiles(Result result)
    {
        var dir = AppPaths.ConfigDir;
        if (!Directory.Exists(dir)) return;
        foreach (var file in SafeEnumerateFiles(dir))
        {
            var name = Path.GetFileName(file);
            // 保留回退模板 rules.default.json；其余运行期配置、备份、损坏副本全部删除。
            var ours = name.Equals("rules.json", StringComparison.OrdinalIgnoreCase) ||
                       name.StartsWith("rules.json.", StringComparison.OrdinalIgnoreCase) ||
                       name.Equals("settings.json", StringComparison.OrdinalIgnoreCase) ||
                       name.StartsWith("settings.json.", StringComparison.OrdinalIgnoreCase);
            if (ours) TryDeleteFile(file, result);
        }
        // 配置目录清空后移除目录本身（保留的模板不存在时）。
        TryDeleteEmptyDirectory(dir);
    }

    private static void DeleteLogs(string configJson, Result result)
    {
        // 1) exe 同级 logs\：daemon 运行日志 + UI 诊断日志 + 标记文件
        var logsDir = AppPaths.LogsDir;
        if (Directory.Exists(logsDir))
        {
            foreach (var file in SafeEnumerateFiles(logsDir))
            {
                var name = Path.GetFileName(file);
                var isLog = name.EndsWith(".log", StringComparison.OrdinalIgnoreCase);
                var isMarker = name is "daemon.stop-requested" or "ui.takeover";
                if (isLog || isMarker) TryDeleteFile(file, result);
            }
            TryDeleteEmptyDirectory(logsDir);
        }

        // 2) 用户自定义日志目录：只删本程序的 hardware-launcher-* 日志
        var custom = "";
        try
        {
            if (!string.IsNullOrWhiteSpace(configJson))
            {
                using var doc = JsonDocument.Parse(configJson);
                if (doc.RootElement.TryGetProperty("settings", out var s))
                    custom = Str(s, "log_directory").Trim();
            }
        }
        catch { }
        if (!string.IsNullOrWhiteSpace(custom) && Directory.Exists(custom) &&
            !string.Equals(Path.GetFullPath(custom).TrimEnd('\\'),
                Path.GetFullPath(logsDir).TrimEnd('\\'), StringComparison.OrdinalIgnoreCase))
        {
            foreach (var file in SafeEnumerateFiles(custom))
            {
                var name = Path.GetFileName(file);
                if (name.StartsWith("hardware-launcher-", StringComparison.OrdinalIgnoreCase) &&
                    name.EndsWith(".log", StringComparison.OrdinalIgnoreCase))
                {
                    TryDeleteFile(file, result);
                }
            }
        }
    }

    private static void TryDeleteRegistryTree()
    {
        try
        {
            Microsoft.Win32.Registry.CurrentUser.DeleteSubKeyTree(AppRegistryKey, throwOnMissingSubKey: false);
        }
        catch { /* 键不存在或权限不足时忽略；旧版语言键残留不影响运行 */ }
    }

    private static IEnumerable<string> SafeEnumerateFiles(string dir)
    {
        try { return Directory.GetFiles(dir); }
        catch { return Array.Empty<string>(); }
    }

    private static void TryDeleteFile(string path, Result result)
    {
        for (int attempt = 0; attempt < 5; attempt++)
        {
            try
            {
                if (File.Exists(path)) File.Delete(path);
                if (!File.Exists(path)) return;
            }
            catch { }
            Thread.Sleep(120);
        }
        if (File.Exists(path)) result.ResidualPaths.Add(path);
    }

    private static void TryDeleteEmptyDirectory(string dir)
    {
        try
        {
            if (Directory.Exists(dir) && Directory.GetFileSystemEntries(dir).Length == 0)
                Directory.Delete(dir, recursive: false);
        }
        catch { }
    }

    private static void TryDeleteDirectory(string dir, Result result)
    {
        if (string.IsNullOrWhiteSpace(dir) || !Directory.Exists(dir)) return;
        try
        {
            Directory.Delete(dir, recursive: true);
        }
        catch
        {
            // 逐文件重试后仍失败才记为残留
            foreach (var f in SafeEnumerateFiles(dir)) TryDeleteFile(f, result);
            try
            {
                if (Directory.Exists(dir)) Directory.Delete(dir, recursive: true);
            }
            catch
            {
                if (Directory.Exists(dir) && !result.ResidualPaths.Contains(dir))
                    result.ResidualPaths.Add(dir);
            }
        }
    }
}
