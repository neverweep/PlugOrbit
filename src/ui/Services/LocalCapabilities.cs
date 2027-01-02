using System.Xml.Linq;
using PlugOrbit.Models;

namespace PlugOrbit.Services;

/// <summary>
/// 与 daemon 无关的本地能力：Windows 启动项扫描 / 恢复、进程检测、自启动注册表。
/// Demo 与 IPC 两种数据源共用（daemon 协议 v1 未定义这些消息，属 UI 本地能力）。
/// </summary>
public static class LocalCapabilities
{
    // ---------------------------------------------------------------- 启动项

    public static IReadOnlyList<StartupItemInfo> ScanStartupItems()
    {
        var items = new List<StartupItemInfo>();
        // 1) 注册表 Run 键（HKCU / HKLM）
        ScanRunKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Run", "HKCU\\...\\Run", 0, isHklm: false, items);
        ScanRunKey(@"SOFTWARE\Microsoft\Windows\CurrentVersion\Run", "HKLM\\...\\Run", 1, isHklm: true, items);
        // 2) 启动文件夹（当前用户 / 公共）
        ScanStartupFolder(Environment.GetFolderPath(Environment.SpecialFolder.Startup), "启动文件夹（当前用户）", 2, items);
        ScanStartupFolder(Environment.GetFolderPath(Environment.SpecialFolder.CommonStartup), "启动文件夹（公共）", 3, items);
        // 3) MSIX / Store 应用的 windows.startupTask（如 Twinkle Tray），
        //    它们不写 Run 键也不放启动文件夹，任务管理器「启动」页能看到，旧扫描会漏掉。
        ScanMsixStartupTasks(items);
        // 4) 任务计划程序（R8）：任务管理器「启动」页也会列出登录时触发的计划任务。
        //    用动态 COM（Schedule.Service，Windows 自带）只读枚举，零外部依赖。
        ScanScheduledTasks(items);
        return items;
    }

    private const string DisabledPrefix = "DISABLED_";  // 仅兼容清理历史遗留的改名项
    private const string RunKeyPath = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Run";
    private const string ApprovedRunPath = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run";
    private const string ApprovedFolderPath = @"SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\StartupFolder";

    /// <summary>
    /// Windows StartupApproved 二进制标记：12 字节，首字节 0x02=启用 / 0x03=禁用，
    /// 后 8 字节为禁用时刻 FILETIME。任务管理器「启动」页即读写此标记。
    /// 用此方式禁用不会重命名 Run 值或 .lnk 文件，完全保持启动项原样。
    /// </summary>
    private static byte[] ApprovalData(bool enabled)
    {
        var data = new byte[12];
        data[0] = enabled ? (byte)0x02 : (byte)0x03;
        if (!enabled)
        {
            long ft = DateTime.UtcNow.ToFileTimeUtc();
            for (int i = 0; i < 8; i++) data[4 + i] = (byte)(ft >> (8 * i));
        }
        return data;
    }

    private static bool IsApprovalDisabled(object? value) =>
        value is byte[] bytes && bytes.Length > 0 && (bytes[0] & 0x01) != 0;

    private static string ApprovalPath(int category) =>
        category is 0 or 1 ? ApprovedRunPath : ApprovedFolderPath;

    private static Microsoft.Win32.RegistryKey ApprovalRoot(int category, bool isHklm) =>
        isHklm ? Microsoft.Win32.Registry.LocalMachine : Microsoft.Win32.Registry.CurrentUser;

    private static string ApprovalValueName(string name, int category) =>
        category is 0 or 1 ? name : name + ".lnk";

    /// <summary>
    /// 禁用一条 Windows 启动项：写 Windows 标准 StartupApproved 禁用标记，
    /// 不改注册表值名、不改 .lnk 文件名与内容，可用 <see cref="RestoreStartupItem"/> 无损还原。
    /// 若存在旧版留下的 DISABLED_ 前缀改名项，会顺带还原为原名。
    /// </summary>
    public static string DisableStartupItem(StartupItemInfo item)
    {
        if (string.IsNullOrWhiteSpace(item.Name)) return "启动项名称为空，无法禁用";
        if (item.Category == 4)
            return "MSIX 应用自启动需到「设置 → 应用 → 启动」手动关闭（Win32 程序无法代管）";
        if (item.Category is < 0 or > 3) return "该类别暂不支持自动禁用";
        try
        {
            var normalizeErr = NormalizeLegacyDisabledName(item.Name, item.Category, item.IsHklm);
            if (!string.IsNullOrEmpty(normalizeErr)) return normalizeErr;

            using var key = ApprovalRoot(item.Category, item.IsHklm)
                .OpenSubKey(ApprovalPath(item.Category), writable: true);
            if (key is null)
            {
                return item.IsHklm
                    ? "无法打开 HKLM 启动项审批键，请以管理员身份运行后重试"
                    : "无法打开启动项审批键";
            }
            key.SetValue(ApprovalValueName(item.Name, item.Category), ApprovalData(enabled: false),
                Microsoft.Win32.RegistryValueKind.Binary);
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    /// <summary>
    /// 恢复一条从 Windows 启动项导入的程序：清除 StartupApproved 禁用标记（写回启用态），
    /// 并兼容旧版 DISABLED_ 前缀改名项的还原。
    /// </summary>
    public static string RestoreStartupItem(ApplicationConfig app)
    {
        if (app.SourceStartupCategoryInt == 4)
            return "MSIX 应用自启动请在「设置 → 应用 → 启动」中重新开启";
        if (app.SourceStartupCategoryInt is < 0 or > 3)
            return "该程序不是 Windows 启动项导入，暂不支持恢复自启动";
        if (string.IsNullOrWhiteSpace(app.SourceStartupName))
            return "缺少来源信息，无法恢复";

        try
        {
            int cat = app.SourceStartupCategoryInt;
            var normalizeErr = NormalizeLegacyDisabledName(app.SourceStartupName, cat, app.SourceStartupIsHklm);
            if (!string.IsNullOrEmpty(normalizeErr)) return normalizeErr;

            using (var key = ApprovalRoot(cat, app.SourceStartupIsHklm)
                       .OpenSubKey(ApprovalPath(cat), writable: true))
            {
                if (key is null)
                {
                    if (!app.SourceStartupIsHklm) return "无法打开启动项审批键";
                    return "无法打开 HKLM 启动项审批键，请以管理员身份运行后重试";
                }
                var valueName = ApprovalValueName(app.SourceStartupName, cat);
                if (key.GetValue(valueName) is not null)
                {
                    key.SetValue(valueName, ApprovalData(enabled: true),
                        Microsoft.Win32.RegistryValueKind.Binary);
                    return "";
                }
            }

            // 兼容极旧版本：无审批标记且原 Run 值缺失时按记录的路径写回
            if (cat is 0 or 1)
            {
                var baseKey = app.SourceStartupIsHklm
                    ? Microsoft.Win32.Registry.LocalMachine : Microsoft.Win32.Registry.CurrentUser;
                using var key = baseKey.OpenSubKey(RunKeyPath, writable: true);
                if (key is null) return "无法打开启动项注册表键（HKLM 需要管理员权限）";
                if (key.GetValue(app.SourceStartupName) is not null)
                    return "原启动项已处于启用状态";
                key.SetValue(app.SourceStartupName, app.Path);
                return "";
            }
            return "原启动项已处于启用状态";
        }
        catch (System.UnauthorizedAccessException)
        {
            return app.SourceStartupIsHklm
                ? "没有权限写入系统级启动项（HKLM）。请以管理员身份运行主界面后再恢复。"
                : "没有权限修改启动项，请检查文件或注册表权限。";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    /// <summary>把旧版 DISABLED_ 前缀改名项还原为原名（当前版本不再改名禁用）。</summary>
    private static string NormalizeLegacyDisabledName(string name, int category, bool isHklm)
    {
        if (category is 0 or 1)
        {
            var baseKey = isHklm ? Microsoft.Win32.Registry.LocalMachine : Microsoft.Win32.Registry.CurrentUser;
            using var key = baseKey.OpenSubKey(RunKeyPath, writable: true);
            if (key is null) return "";
            var disabledName = DisabledPrefix + name;
            if (key.GetValue(disabledName) is not { } data) return "";
            if (key.GetValue(name) is null)
                key.SetValue(name, data, key.GetValueKind(disabledName));
            key.DeleteValue(disabledName);
            return "";
        }
        if (category is 2 or 3)
        {
            var folder = StartupFolder(category);
            var disabled = Path.Combine(folder, DisabledPrefix + name + ".lnk");
            if (!File.Exists(disabled)) return "";
            var enabled = Path.Combine(folder, name + ".lnk");
            if (!File.Exists(enabled)) File.Move(disabled, enabled);
            else File.Delete(disabled);
        }
        return "";
    }

    private static string StartupFolder(int category) => category == 3
        ? Environment.GetFolderPath(Environment.SpecialFolder.CommonStartup)
        : Environment.GetFolderPath(Environment.SpecialFolder.Startup);

    private static Microsoft.Win32.RegistryKey? OpenApprovalKey(int category, bool isHklm, bool writable)
    {
        try
        {
            return ApprovalRoot(category, isHklm).OpenSubKey(ApprovalPath(category), writable);
        }
        catch { return null; }
    }

    private static void ScanRunKey(string subKey, string location, int category, bool isHklm, List<StartupItemInfo> items)
    {
        try
        {
            var baseKey = isHklm ? Microsoft.Win32.Registry.LocalMachine : Microsoft.Win32.Registry.CurrentUser;
            using var key = baseKey.OpenSubKey(subKey);
            if (key is null) return;
            using var approved = OpenApprovalKey(category, isHklm, writable: false);
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var rawName in key.GetValueNames())
            {
                var data = key.GetValue(rawName) as string;
                if (string.IsNullOrWhiteSpace(data)) continue;
                bool legacyDisabled = rawName.StartsWith(DisabledPrefix, StringComparison.OrdinalIgnoreCase);
                string name = legacyDisabled ? rawName[DisabledPrefix.Length..] : rawName;
                if (!seen.Add(name)) continue;
                bool enabled = !legacyDisabled && !(approved?.GetValue(rawName) is { } a && IsApprovalDisabled(a));
                items.Add(new StartupItemInfo
                {
                    Name = name, Command = data, Location = location,
                    IsHklm = isHklm, Category = category, Enabled = enabled,
                });
            }
        }
        catch
        {
            // HKLM 无权限等场景静默跳过，导入列表照常展示其余来源
        }
    }

    private static void ScanStartupFolder(string folder, string location, int category, List<StartupItemInfo> items)
    {
        try
        {
            if (!Directory.Exists(folder)) return;
            // 启动文件夹的审批标记统一位于 HKCU\...\StartupApproved\StartupFolder
            using var approved = OpenApprovalKey(2, isHklm: false, writable: false);
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var lnk in Directory.EnumerateFiles(folder, "*.lnk"))
            {
                var fileName = Path.GetFileName(lnk);
                bool legacyDisabled = fileName.StartsWith(DisabledPrefix, StringComparison.OrdinalIgnoreCase);
                string name = legacyDisabled
                    ? Path.GetFileNameWithoutExtension(fileName)[DisabledPrefix.Length..]
                    : Path.GetFileNameWithoutExtension(lnk);
                if (!seen.Add(name)) continue;
                bool enabled = !legacyDisabled && !(approved?.GetValue(fileName) is { } a && IsApprovalDisabled(a));
                items.Add(new StartupItemInfo
                {
                    Name = name,
                    Command = lnk,
                    Location = location,
                    Category = category,
                    Enabled = enabled,
                });
            }
        }
        catch
        {
            // 同上：单个来源失败不影响整体
        }
    }

    /// <summary>
    /// 扫描 MSIX / Store 打包应用声明的 windows.startupTask 扩展。
    /// 这类自启动由「设置 → 应用 → 启动」管理，不写 Run 键也不放启动文件夹，
    /// 典型例子就是 Twinkle Tray（38002AlexanderFrangos.TwinkleTray）。
    /// </summary>
    private static void ScanMsixStartupTasks(List<StartupItemInfo> items)
    {
        try
        {
            var pm = new Windows.Management.Deployment.PackageManager();
            var pkgs = pm.FindPackagesForUser(string.Empty);
            XNamespace desktop = "http://schemas.microsoft.com/appx/manifest/desktop/windows10";
            using var stateKey = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(
                @"SOFTWARE\Microsoft\Windows\CurrentVersion\StartupTask");
            foreach (var pkg in pkgs)
            {
                string installDir;
                try { installDir = pkg.InstalledLocation.Path; }
                catch { continue; }
                string manifest = Path.Combine(installDir, "AppxManifest.xml");
                if (!File.Exists(manifest)) continue;
                try
                {
                    var doc = XDocument.Load(manifest);
                    var root = doc.Root;
                    if (root is null) continue;
                    XNamespace ns = root.Name.NamespaceName;
                    var apps = root.Element(ns + "Applications");
                    if (apps is null) continue;
                    foreach (var app in apps.Elements(ns + "Application"))
                    {
                        string appExe = (string?)app.Attribute("Executable") ?? "";
                        var exts = app.Element(ns + "Extensions");
                        if (exts is null) continue;
                        foreach (var ext in exts.Elements(desktop + "Extension"))
                        {
                            if ((string?)ext.Attribute("Category") != "windows.startupTask") continue;
                            foreach (var task in ext.Elements(desktop + "StartupTask"))
                            {
                                string taskId = (string?)task.Attribute("TaskId") ?? "";
                                string label = (string?)task.Attribute("DisplayName")
                                               ?? pkg.DisplayName ?? "";
                                if (string.IsNullOrWhiteSpace(label)) continue;
                                string exeRel = (string?)ext.Attribute("Executable") ?? appExe;
                                string exe = exeRel.Length > 0 ? Path.Combine(installDir, exeRel) : "";
                                bool manifestEnabled = string.Equals(
                                    (string?)task.Attribute("Enabled"), "true", StringComparison.OrdinalIgnoreCase);
                                // State：1=启用、2=禁用、0/缺失=沿用 manifest 默认
                                var state = stateKey?.GetValue(pkg.Id.FamilyName + "_" + taskId);
                                bool enabled = state is int st ? st != 2 : manifestEnabled;
                                items.Add(new StartupItemInfo
                                {
                                    Name = label,
                                    Command = exe,
                                    Location = "MSIX 应用自启动（设置 → 应用 → 启动）",
                                    IsHklm = false,
                                    Category = 4,
                                    Enabled = enabled,
                                    RequiresManualDisable = true,
                                });
                            }
                        }
                    }
                }
                catch
                {
                    // 单个包 manifest 不可读不影响其余来源
                }
            }
        }
        catch
        {
            // PackageManager 不可用时静默跳过，Run 键与启动文件夹照常展示
        }
    }

    /// <summary>
    /// 任务计划程序启动项（R8）：只读枚举所有计划任务（登录触发/开机触发），
    /// 取名称、路径与启用状态（TASK_STATE_DISABLED=1）。动态 COM，零依赖；
    /// 权限不足时静默跳过（非管理员看不到部分系统任务），不影响其它来源。
    /// Category=5；RequiresManualDisable=true（禁用计划任务需要 Scheduler API 写权限，
    /// 本功能只扫描提示，不代管启停）。
    /// </summary>
    private static void ScanScheduledTasks(List<StartupItemInfo> items)
    {
        try
        {
            var type = Type.GetTypeFromProgID("Schedule.Service");
            if (type is null) return;
            dynamic svc = Activator.CreateInstance(type)!;
            svc.Connect();
            dynamic root = svc.GetFolder("\\");
            ScanTaskFolder(root, items, 0);
        }
        catch
        {
            // 任务计划服务不可用或权限不足：静默跳过
        }
    }

    private static void ScanTaskFolder(dynamic folder, List<StartupItemInfo> items, int depth)
    {
        if (depth > 8) return;
        try
        {
            dynamic tasks = folder.GetTasks(0);
            int count = tasks.Count;
            for (int i = 1; i <= count; i++)
            {
                try
                {
                    dynamic t = tasks.Item(i);
                    string name = (string)t.Name;
                    string path = (string)t.Path;
                    int state = (int)t.State;   // 1=Disabled, 2=Queued, 3=Ready, 4=Running
                    if (string.IsNullOrWhiteSpace(name)) continue;
                    items.Add(new StartupItemInfo
                    {
                        Name = name,
                        Command = path,
                        Location = "任务计划程序（" + (path.Contains('\\') ? path.TrimStart('\\').Split('\\').FirstOrDefault() ?? "" : "") + "）",
                        IsHklm = false,
                        Category = 5,
                        Enabled = state != 1,
                        RequiresManualDisable = true,
                    });
                }
                catch { /* 单个任务读取失败跳过 */ }
            }
        }
        catch { }
        try
        {
            dynamic subs = folder.GetFolders(0);
            int fcount = subs.Count;
            for (int i = 1; i <= fcount; i++)
            {
                try { ScanTaskFolder(subs.Item(i), items, depth + 1); }
                catch { }
            }
        }
        catch { }
    }

    // ---------------------------------------------------------------- 进程 / 自启动

    public static bool IsApplicationRunning(string path)
    {
        try
        {
            return System.Diagnostics.Process.GetProcesses().Any(p =>
            {
                try { return string.Equals(p.MainModule?.FileName, path, StringComparison.OrdinalIgnoreCase); }
                catch { return false; }   // 系统进程 / 权限不足访问不到 MainModule
            });
        }
        catch
        {
            return false;
        }
    }

    /// <summary>
    /// 从 Run 键命令行解析主 exe 路径（支持带引号与不带引号两种写法）。
    /// 解析失败返回空串。
    /// </summary>
    private static string ExePathFromCommand(string? command)
    {
        if (string.IsNullOrWhiteSpace(command)) return "";
        var cmd = command.TrimStart();
        if (cmd.Length > 0 && cmd[0] == '"')
        {
            int end = cmd.IndexOf('"', 1);
            return end > 1 ? cmd.Substring(1, end - 1) : "";
        }
        int sp = cmd.IndexOf(' ');
        return sp < 0 ? cmd : cmd.Substring(0, sp);
    }

    /// <summary>
    /// 自启动开关的真实实现：写/删 HKCU Run 注册表值。
    /// 只管理指向「当前 exe」的自启动项：若 Run\PlugOrbit 指向另一个仍存在的 exe
    /// （例如用户正式安装版），便携/测试实例保存设置时绝不能删除或改写它，
    /// 否则一次独立配置目录的保存就会让正式安装的开机自启消失。
    /// </summary>
    public static void ApplyAutoStart(Settings settings)
    {
        const string valueName = "PlugOrbit";
        try
        {
            using var key = Microsoft.Win32.Registry.CurrentUser.OpenSubKey(
                @"SOFTWARE\Microsoft\Windows\CurrentVersion\Run", writable: true);
            if (key is null) return;
            var myExe = Environment.ProcessPath ?? "";
            var myDir = Path.GetDirectoryName(myExe) ?? "";
            // 开机自启只拉起 daemon（托盘图标本身属于 daemon），不常驻隐藏的 UI 主进程。
            var daemonExe = string.IsNullOrEmpty(myDir) ? "" : Path.Combine(myDir, "PlugOrbit.Daemon.exe");
            var existing = key.GetValue(valueName) as string;
            var existingExe = ExePathFromCommand(existing);
            bool ours = string.Equals(existingExe, myExe, StringComparison.OrdinalIgnoreCase) ||
                        (!string.IsNullOrEmpty(daemonExe) &&
                         string.Equals(existingExe, daemonExe, StringComparison.OrdinalIgnoreCase));
            if (!string.IsNullOrEmpty(existingExe) && !ours && File.Exists(existingExe))
            {
                return;   // 归属于另一个安装，不碰
            }
            if (settings.StartWithWindows && !string.IsNullOrEmpty(daemonExe) && File.Exists(daemonExe))
            {
                // daemon 无窗口且自带托盘图标，无需 --minimized；开机后只有 daemon 一个进程。
                key.SetValue(valueName, $"\"{daemonExe}\"");
            }
            else if (existing is not null)
            {
                key.DeleteValue(valueName);
            }
        }
        catch
        {
            // 注册表不可写时不阻塞保存，下次保存再尝试
        }
    }
}
