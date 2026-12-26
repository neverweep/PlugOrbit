using System.ComponentModel;
using System.Diagnostics;
using System.Runtime.InteropServices;
using System.Security.Principal;

namespace PlugOrbit.Services;

/// <summary>
/// 「以管理员身份运行自身」：计划任务免 UAC 方案。
///
/// 原理：manifest 保持 asInvoker（不常驻提权）。开启开关时以 runas 重启一次
/// （仅这一次 UAC），提权后的实例注册一个 RunLevel=Highest、无触发器的计划任务；
/// 之后所有启动路径（手动双击 / 开机自启动 / 启动时的自动提升）都通过
/// 计划任务 API 运行该任务 —— 同一用户会话内运行自己的交互令牌任务不需要
/// UAC 确认，从而实现「以管理员运行，但不再弹 UAC」。
///
/// 开关状态不写配置文件：计划任务的存在本身就是状态（配置天然自洽，
/// 不会出现「配置说提权但任务被删」的漂移）。任务记录的 exe 路径与当前
/// 程序路径不一致时视为失效（旧目录残留），按未开启处理，重新开启会覆盖注册。
///
/// 重启交接：新实例启动时旧实例可能尚未退出（单实例互斥体未释放），
/// 通过 %LOCALAPPDATA%\PlugOrbit\ui.takeover 标记文件握手 —— 旧实例写标记后
/// 立即退出，新实例见到 15 秒内的新鲜标记时改为「等待互斥体」而不是
/// 「激活旧实例后退出」，避免交接失败导致应用整个关闭。
/// </summary>
public static class Elevation
{
    /// <summary>计划任务名（免 UAC 的提权启动入口）。</summary>
    private const string TaskName = "PlugOrbit.AdminLaunch";

    /// <summary>提权后的首个实例注册/更新计划任务时带的命令行参数。</summary>
    private const string RegisterTaskArg = "--plugorbit-register-task";

    private static string TakeoverMarkerPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "PlugOrbit", "ui.takeover");

    // ================================================================ 基础查询

    /// <summary>当前进程是否持有管理员令牌。</summary>
    public static bool IsRunningElevated
    {
        get
        {
            try
            {
                using var identity = WindowsIdentity.GetCurrent();
                return new WindowsPrincipal(identity).IsInRole(WindowsBuiltInRole.Administrator);
            }
            catch
            {
                return false;
            }
        }
    }

    /// <summary>
    /// 「以管理员运行」是否处于开启状态：当前已提权，或免 UAC 任务存在且
    /// 指向当前 exe（路径漂移的旧任务视为不存在，重新开启即覆盖注册）。
    /// </summary>
    public static bool IsAdminLaunchActive
    {
        get
        {
            if (IsRunningElevated) return true;
            try
            {
                return TaskExists() && TaskPathMatches();
            }
            catch
            {
                return false;
            }
        }
    }

    /// <summary>
    /// 是否应该在本实例启动时自动经计划任务提权重启：开关已开启（任务存在且指向
    /// 当前 exe）但本实例未提权。由调用方排除「重启交接来的实例」——若交接后仍未
    /// 提权（任务配置异常），不再重试，避免无限重启循环。
    /// </summary>
    public static bool ShouldAutoElevate()
    {
        try
        {
            return !IsRunningElevated && TaskExists() && TaskPathMatches();
        }
        catch
        {
            return false;
        }
    }

    // ================================================================ 计划任务操作（COM / Schedule.Service）

    private static object CreateTaskService()
    {
        var type = Type.GetTypeFromProgID("Schedule.Service")
            ?? throw new InvalidOperationException("任务计划 COM 不可用");
        dynamic svc = Activator.CreateInstance(type)!;
        svc.Connect();
        return svc;
    }

    private static dynamic RootFolder()
    {
        dynamic svc = CreateTaskService();
        return svc.GetFolder("\\");
    }

    /// <summary>免 UAC 提权任务是否存在（供设置页展示状态）。</summary>
    public static bool TaskExists()
    {
        try
        {
            _ = RootFolder().GetTask(TaskName);
            return true;
        }
        catch
        {
            return false;
        }
    }

    /// <summary>任务里登记的 exe 路径是否与当前程序一致（不区分大小写）。</summary>
    private static bool TaskPathMatches()
    {
        try
        {
            dynamic task = RootFolder().GetTask(TaskName);
            string path = (string)task.Definition.Actions[0].Path;
            return string.Equals(path, Environment.ProcessPath, StringComparison.OrdinalIgnoreCase);
        }
        catch
        {
            return false;
        }
    }

    /// <summary>
    /// 注册/覆盖免 UAC 提权任务。要求调用方已提权（设置页在提权实例里调用；
    /// 未提权实例不会走到这里）。无触发器：只在被 Run 调用时启动。
    /// </summary>
    public static void RegisterElevationTask()
    {
        if (string.IsNullOrEmpty(Environment.ProcessPath))
            throw new InvalidOperationException("无法确定程序路径");

        dynamic svc = CreateTaskService();
        dynamic def = svc.NewTask(0);
        def.Principal.RunLevel = 1;      // TASK_RUNLEVEL_HIGHEST
        def.Principal.LogonType = 3;     // TASK_LOGON_INTERACTIVE_TOKEN
        def.Settings.DisallowStartIfOnBatteries = false;
        def.Settings.StopIfGoingOnBatteries = false;
        def.Settings.ExecutionTimeLimit = "PT0S";   // 不限制运行时长
        dynamic action = def.Actions.Create(0);     // TASK_ACTION_EXEC
        action.Path = Environment.ProcessPath;
        svc.GetFolder("\\").RegisterTaskDefinition(TaskName, def, 6, null, null, 3);
        // flags 6 = TASK_CREATE_OR_UPDATE；logonType 3 = TASK_LOGON_INTERACTIVE_TOKEN
    }

    /// <summary>删除提权任务（关闭开关）。任务不存在或删除失败返回 false 由上层提示。</summary>
    public static bool DeleteElevationTask()
    {
        try
        {
            RootFolder().DeleteTask(TaskName, 0);
            return true;
        }
        catch
        {
            return TaskExists() ? false : true;   // 本来就不存在 = 成功
        }
    }

    /// <summary>通过计划任务启动自身（免 UAC 提权）。失败返回 false，调用方继续原实例。</summary>
    public static bool RunElevationTask()
    {
        try
        {
            dynamic task = RootFolder().GetTask(TaskName);
            task.Run(null);
            return true;
        }
        catch
        {
            return false;
        }
    }

    // ================================================================ 重启交接

    /// <summary>写「重启交接」标记：新实例见到它时等待旧实例退出，而不是把自己关掉。</summary>
    public static void BeginTakeover()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(TakeoverMarkerPath)!);
            File.WriteAllText(TakeoverMarkerPath, DateTimeOffset.Now.ToUnixTimeMilliseconds().ToString());
        }
        catch { /* 标记写失败只影响交接平滑度，不影响功能 */ }
    }

    /// <summary>
    /// 启动时读取并清除交接标记。仅当标记存在且 15 秒内写入时视为有效
    /// （过期标记说明上次交接没完成，忽略之，避免误等一个不存在的旧实例）。
    /// </summary>
    public static bool ConsumeTakeoverMarker()
    {
        try
        {
            if (!File.Exists(TakeoverMarkerPath)) return false;
            var text = File.ReadAllText(TakeoverMarkerPath).Trim();
            File.Delete(TakeoverMarkerPath);
            return long.TryParse(text, out long ts)
                && DateTimeOffset.Now.ToUnixTimeMilliseconds() - ts < 15_000;
        }
        catch
        {
            return false;
        }
    }

    /// <summary>以管理员身份重启一次（UAC 确认一次，随后注册免 UAC 任务）。UAC 取消抛 OperationCanceledException。</summary>
    public static void RestartElevatedOnce()
    {
        BeginTakeover();
        try
        {
            Process.Start(new ProcessStartInfo
            {
                FileName = Environment.ProcessPath!,
                Arguments = RegisterTaskArg,
                UseShellExecute = true,
                Verb = "runas",     // 触发 UAC
            });
        }
        catch (Win32Exception w) when (w.NativeErrorCode == 1223)
        {
            throw new OperationCanceledException("已取消管理员授权");
        }
    }

    /// <summary>回到标准权限重启（经 explorer 派生，子进程不带提权令牌）。</summary>
    public static void RestartUnelevated()
    {
        BeginTakeover();
        // explorer.exe 打开 exe 时走 ShellExecute，按 manifest asInvoker 以标准权限派生；
        // 这是「降权重启」的系统级惯用做法（提权进程无法直接给自己降权）。
        Process.Start(new ProcessStartInfo
        {
            FileName = "explorer.exe",
            Arguments = $"\"{Environment.ProcessPath}\"",
            UseShellExecute = true,
        });
    }

    /// <summary>提权实例启动时调用：命令行带注册参数则注册免 UAC 任务（此时代码已提权，无 UAC）。</summary>
    public static void RegisterIfRequested()
    {
        if (Environment.GetCommandLineArgs().Contains(RegisterTaskArg, StringComparer.Ordinal))
        {
            RegisterElevationTask();
        }
    }

    // ================================================================ daemon 提权同步

    /// <summary>
    /// UI 以管理员运行时，确保 daemon（负责实际启停服务的进程）也以管理员运行。
    /// daemon 可能是此前标准权限实例留下的：查它的令牌提权级别，不匹配就
    /// 重启它（新 daemon 由提权 UI 派生，天然继承管理员令牌，服务控制不再弹 UAC）。
    /// </summary>
    public static void EnsureDaemonElevated(Action<string>? log = null)
    {
        if (!IsRunningElevated) return;

        try
        {
            var daemons = Process.GetProcessesByName("PlugOrbit.Daemon");
            if (daemons.Length == 0) return;    // 没运行：看门狗/启动流程会拉起（继承提权）

            bool needRestart = false;
            foreach (var p in daemons)
            {
                using (p)
                {
                    if (!IsProcessElevated(p.Handle))
                    {
                        needRestart = true;
                        log?.Invoke($"daemon pid={p.Id} 为标准权限，重启以继承管理员令牌");
                        p.Kill(entireProcessTree: false);
                    }
                }
            }
            if (!needRestart) return;

            // 等 daemon 退出再拉起（daemon 有单实例互斥，不退干净会被它自己拒绝）
            var deadline = Environment.TickCount64 + 5000;
            while (Environment.TickCount64 < deadline
                   && Process.GetProcessesByName("PlugOrbit.Daemon").Length > 0)
            {
                Thread.Sleep(200);
            }
            DaemonLauncher.EnsureRunning();
        }
        catch (Exception ex)
        {
            log?.Invoke("daemon 提权同步失败：" + ex.Message);
        }
    }

    private const int TokenElevation = 20;          // TOKEN_INFORMATION_CLASS.TokenElevation
    private const uint TokenQuery = 0x0008;

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool OpenProcessToken(IntPtr process, uint desiredAccess, out IntPtr token);

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool GetTokenInformation(IntPtr token, int infoClass,
        out uint info, uint infoLength, out uint returnLength);

    [DllImport("kernel32.dll")]
    private static extern bool CloseHandle(IntPtr handle);

    /// <summary>查询进程令牌提权级别（TokenElevation：1 = 已提权）。查询失败按已提权处理，避免误杀。</summary>
    private static bool IsProcessElevated(IntPtr processHandle)
    {
        if (!OpenProcessToken(processHandle, TokenQuery, out IntPtr token)) return true;
        try
        {
            if (!GetTokenInformation(token, TokenElevation, out uint elevated, 4, out _)) return true;
            return elevated != 0;
        }
        finally
        {
            CloseHandle(token);
        }
    }
}
