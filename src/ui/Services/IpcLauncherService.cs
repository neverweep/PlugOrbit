using System.Collections.Concurrent;
using PlugOrbit.Models;

namespace PlugOrbit.Services;

/// <summary>
/// IPC 数据源：通过命名管道 \\.\pipe\PlugOrbit.Ipc 与 daemon 通信
/// （协议 v1：4 字节小端长度前缀 + UTF-8 JSON，对齐 src/ipc/IpcProtocol.h）。
/// 双连接：请求通道（同步锁定，请求-响应）+ 事件通道（常驻线程收推送）。
/// JSON 字段映射手工编写，与 C++ 侧 modeljson（src/config/ModelJson.cpp）逐字段对应。
/// </summary>
public sealed class IpcLauncherService : ILauncherService
{
    /// <summary>管道名：HL_IPC_PIPE 可用于隔离验收（与真机 daemon 并行不串线），默认 PlugOrbit.Ipc。</summary>
    public static string PipeName
    {
        get
        {
            var custom = Environment.GetEnvironmentVariable("HL_IPC_PIPE");
            if (string.IsNullOrWhiteSpace(custom)) return "PlugOrbit.Ipc";
            const string prefix = @"\\.\pipe\";
            if (custom.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                custom = custom[prefix.Length..];
            return custom;
        }
    }
    private const int ProtocolVersion = 1;

    private readonly object _reqLock = new();
    private System.IO.Pipes.NamedPipeClientStream? _reqPipeStream;
    private System.IO.Pipes.NamedPipeClientStream? _evtPipeStream;
    private Thread? _evtThread;

    /// <summary>
    /// 单次请求的等待上限。
    ///
    /// 没有这个上限时，Request() 会在 lock 内做无超时的阻塞读：
    /// 一旦 daemon 不回应这个管道实例（进程卡住、半开连接、广播争用），
    /// 线程就永久停在 ReadFrame 上，而 _reqLock 一直不释放 ——
    /// 此时任何其它线程（尤其 UI 线程）调用 Request 都会在 lock 上死等，
    /// 界面彻底冻结、CPU 归零。实测就是这样卡死的（Responding=False，CPU 增量为 0）。
    /// </summary>
    private const int RequestTimeoutMs = 5000;

    // 规则实时状态缓存（rule.get_list 的 runtime 段 + rule.state_changed 推送更新）
    private readonly ConcurrentDictionary<string, RuleStatus> _ruleStatus = new();

    // 推送到达的日志（daemon log.created 推送追加，GetRecentLogs 合并返回）
    private readonly ConcurrentQueue<LogEntry> _liveLogs = new();

    // ---------------------------------------------------------------- 本地快照
    //
    // 为什么需要快照：
    // 原先 GetDevices() 每次都发一条 device.get_list，而 daemon 每来一帧设备推送
    // 都会触发 StateChanged（HandlePush 的 default 分支），每个页面又各自订阅 StateChanged
    // 并在 UI 线程上同步调用 GetDevices()/GetDeviceMetas()/GetRules()/GetRecentLogs()。
    // 结果是「一条推送 = 多个页面 × 数条同步 IPC」，全部压在 UI 线程上做阻塞读，
    // 页面一多就会出现「未响应」，而且列表不停整体重建。
    //
    // 现在改为：daemon 的设备推送本身就带完整设备 JSON（IpcDataHandlers.cpp 里
    // ev.payload = modeljson::deviceToJson(d)），直接落入本地快照；
    // 读取接口只读快照，不再发请求。全量拉取只在启动/重连时做一次。
    private readonly object _snapLock = new();
    private Dictionary<string, DeviceInfo> _deviceSnapshot = new();
    private List<DeviceMeta> _metaSnapshot = new();
    private volatile bool _deviceSnapshotValid;
    private volatile bool _metaSnapshotValid;
    private long _deviceSnapshotVersion;
    private long _metaSnapshotVersion;

    /// <summary>
    /// 设备 Id → 友好名称的 O(1) 解析缓存（按快照版本号失效）。
    /// 规则编辑器条件树每次重建都会解析全部设备 Id；旧实现每次线性扫描
    /// GetDevices() + GetDeviceMetas() 两个列表（各自还要 ToList 拷贝），
    /// 是 O(n) × 条件数 的热点。快照版本不变时直接查字典即可。
    /// </summary>
    private readonly object _nameCacheLock = new();
    private long _nameCacheVersion = -1;
    // Windows 设备路径大小写不敏感（USB\VID_…、DISPLAY\\.\… 在不同快照间可能大小写不同），
    // 用 OrdinalIgnoreCase 保证规则里的 DeviceId 与在线设备稳定匹配。
    private Dictionary<string, string> _nameCache = new(StringComparer.OrdinalIgnoreCase);
    // 会话内「曾见过」的友好名：设备拔出后编辑旧规则仍能显示友好名，实际 Id 由 ToolTip 提供。
    private readonly Dictionary<string, string> _seenFriendlyNames = new(StringComparer.OrdinalIgnoreCase);

    /// <summary>别名 > FriendlyName > Description 的显示名解析（结果不含裸 Id 回退）。</summary>
    public string? ResolveDeviceName(string deviceId)
    {
        long version;
        lock (_snapLock) version = _deviceSnapshotVersion * 1000003L + _metaSnapshotVersion;

        if (Volatile.Read(ref _nameCacheVersion) != version)
        {
            lock (_nameCacheLock)
            {
                if (_nameCacheVersion != version)
                {
                    var map = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                    foreach (var d in GetDevices())
                    {
                        var name = d.Identity.FriendlyName is { Length: > 0 } f ? f : d.Identity.Description;
                        if (string.IsNullOrEmpty(name)) continue;
                        map[d.Identity.Id] = name;
                        // 只记录 FriendlyName（Description 通常是裸路径，不作为别名缓存）
                        if (d.Identity.FriendlyName is { Length: > 0 } fn)
                            _seenFriendlyNames[d.Identity.Id] = fn;
                    }
                    foreach (var m in GetDeviceMetas())
                        if (!string.IsNullOrWhiteSpace(m.Alias)) map[m.DeviceId] = m.Alias;
                    _nameCache = map;
                    Volatile.Write(ref _nameCacheVersion, version);
                }
            }
        }
        lock (_nameCacheLock)
        {
            if (_nameCache.TryGetValue(deviceId, out var resolved)) return resolved;
            return _seenFriendlyNames.TryGetValue(deviceId, out var seen) ? seen : null;
        }
    }

    /// <summary>设置缓存（保存后更新，避免每次读设置都发一次阻塞 IPC）。</summary>
    private Settings? _settingsCache;

    /// <summary>日志历史段缓存：日志是只增流，新条目由推送即时补充，无需每次回源。</summary>
    private List<LogEntry>? _logCache;
    private long _logCacheAt;
    private int _logCacheCount = -1;
    private const int LogCacheTtlMs = 2000;
    // 合并结果（推送新增 + 历史段）也缓存：仅当推送数量或请求条数变化时重建，
    // 避免每次刷新都锁内重建整个大列表。
    private List<LogEntry>? _logMerged;
    private int _logMergedCount = -1;
    private long _logMergedVersion = -1;
    private long _liveLogVersion;

    /// <summary>规则列表缓存（快照式读取）：写操作/导入后主动失效，避免每次刷新都发 IPC。</summary>
    private readonly object _ruleCacheLock = new();
    private List<RuleConfig>? _ruleCache;
    private long _ruleCacheAt;
    private const int RuleCacheTtlMs = 1500;

    /// <summary>程序运行状态缓存（application.get_list 批量取数，短 TTL + 失效）。</summary>
    private readonly object _procStateLock = new();
    private Dictionary<string, bool> _procRunning = new(StringComparer.OrdinalIgnoreCase);
    private int _managedCount;
    private long _procStateAt;
    private const int ProcStateTtlMs = 2000;

    /// <summary>合并通知：短时间去重，避免一帧推送引发多轮完整刷新。</summary>
    private readonly object _notifyLock = new();
    private int _notifyPending;
    private const int NotifyCoalesceMs = 120;

    /// <summary>单条设备快照变化（新增/更新/连接状态切换）：设备页据此原位更新单行。</summary>
    public event Action<DeviceInfo>? DeviceChanged;

    /// <summary>设备集合需要全量重读（重新扫描 / 重连 / 忽略或元数据变化）。</summary>
    public event Action? DevicesReset;

    /// <summary>场景清单发生变化（daemon 推送 scenes.changed 或本端增删改场景）。</summary>
    public event Action? ScenesChanged;

    /// <summary>daemon 主动退出通知（托盘「退出程序」）：UI 收到后整体退出。</summary>
    public event Action? DaemonExiting;

    /// <summary>把单条设备变更投递到 UI 线程（合并窗口内多帧仍逐条保序送达）。</summary>
    private void RaiseDeviceChanged(DeviceInfo d)
    {
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { DeviceChanged?.Invoke(d); }
            catch { /* 订阅者异常不拖垮监听线程 */ }
        });
    }

    /// <summary>通知设备集合需全量重读（同样封送 UI 线程）。</summary>
    private void RaiseDevicesReset()
    {
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { DevicesReset?.Invoke(); }
            catch { /* 订阅者异常不拖垮调用方 */ }
        });
    }

    private void RaiseScenesChanged()
    {
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { ScenesChanged?.Invoke(); }
            catch { /* 订阅者异常不拖垮调用方 */ }
        });
    }


    // 连接代次：每次重连自增；断开/重连后置位，等待 ResyncIfNeeded 拉全量快照。
    private int _connectionEpoch;
    private volatile bool _resyncNeeded;

    /// <summary>最近一次协议/连接错误；UI 可据此显示可见提示，不静默降级。</summary>
    public string LastError { get; private set; } = "";

    public int ConnectionEpoch => _connectionEpoch;

    public bool DaemonConnected =>
        _evtPipeStream is { IsConnected: true } && _reqPipeStream is { IsConnected: true };

    /// <summary>
    /// 存活探测：向 daemon 发一条 system.ping 并等待应答。
    ///
    /// 为什么需要它：daemon「冻结而非死亡」时，两条管道在本地看都是
    /// IsConnected=true，DaemonConnected 恒为 true，看门狗的恢复逻辑
    /// （判 DaemonConnected）永远不会触发 —— 界面就一直停在过期快照上
    /// （实测：设备列表全空、试运行 5000ms 超时）。ping 超时即视为失联，
    /// 主动销毁两条管道，让看门狗走重建路径。
    /// </summary>
    public bool Ping()
    {
        if (!DaemonConnected) return false;
        try
        {
            var resp = Request("system.ping", Payload(o => o["echo"] = "watchdog"));
            return resp.GetProperty("payload").GetProperty("echo").GetString() == "watchdog";
        }
        catch
        {
            // 超时/断开/协议错误：管道已不可信，销毁以触发重建
            MarkDisconnected();
            return false;
        }
    }

    /// <summary>销毁两条管道：IsConnected 变 false，看门狗据此重建连接。</summary>
    public void MarkDisconnected()
    {
        // 先递增代次再销毁管道，让旧 EventLoop 退出时能识别「主动断开」，
        // 避免把主动重连误报成 daemon 断线并污染新连接的 LastError / _resyncNeeded。
        Interlocked.Increment(ref _connectionEpoch);
        try { _reqPipeStream?.Dispose(); } catch { /* 尽力而为 */ }
        try { _evtPipeStream?.Dispose(); } catch { /* 尽力而为 */ }
        _reqPipeStream = null;
        _evtPipeStream = null;
        _resyncNeeded = true;
    }

    public bool MonitoringPaused { get; private set; }

    public event Action? StateChanged;

    // ---------------------------------------------------------------- 通知节流

    /// <summary>
    /// 请求一次状态通知，但在 NotifyCoalesceMs 窗口内的重复请求会被合并成一次。
    ///
    /// 直接 StateChanged?.Invoke() 的问题：daemon 一次插拔可能在几十毫秒内连发
    /// device.disconnected + device.updated + device.connected，每个都同步触发
    /// 所有页面的刷新，而刷新本身又在 UI 线程上做同步 IPC —— 于是「一次插拔」
    /// 变成十几次全量刷新，界面直接卡住。
    /// </summary>
    private void RequestNotify()
    {
        lock (_notifyLock)
        {
            if (_notifyPending > 0) return;       // 已有一次在途，合并
            _notifyPending = 1;
        }

        _ = Task.Run(async () =>
        {
            try { await Task.Delay(NotifyCoalesceMs).ConfigureAwait(false); }
            catch { /* 取消/关闭忽略 */ }
            lock (_notifyLock) { _notifyPending = 0; }
            // 订阅者是页面（直接读写控件），必须把回调投回 UI 线程执行
            LauncherServiceProvider.RunOnUi(() =>
            {
                try { StateChanged?.Invoke(); }
                catch { /* 页面回调异常不拖垮后台 */ }
            });
        });
    }

    /// <summary>立即通知（连接建立/断开等一次性事件，不应延迟）。</summary>
    private void NotifyNow()
    {
        // 调用方可能是后台线程（门面 / 看门狗 / 事件监听），统一封送到 UI 线程；
        // 已在 UI 线程时 TryEnqueue 也是安全的（排队执行，不递归）。
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { StateChanged?.Invoke(); }
            catch { /* 页面回调异常不拖垮调用方 */ }
        });
    }

    // ---------------------------------------------------------------- 连接管理

    /// <summary>探测 daemon 是否可达并完成连接。失败返回 false（不抛异常）。</summary>
    public bool TryConnect()
    {
        try
        {
            ConnectBoth();
            return true;
        }
        catch
        {
            return false;
        }
    }

    private void ConnectBoth()
    {
        // 必须先递增代次再销毁旧管道：旧事件线程可能在 Dispose 的瞬间退出，
        // 若代次未变，它会把「主动重连」误判为 daemon 断线，污染新连接状态。
        Interlocked.Increment(ref _connectionEpoch);
        _reqPipeStream?.Dispose();
        _evtPipeStream?.Dispose();
        _reqPipeStream = OpenPipe(forRequests: true);
        _evtPipeStream = OpenPipe(forRequests: false);
        LastError = "";
        _resyncNeeded = true;

        // 事件监听线程：daemon -> UI 推送（带上当前代次，退出时据此判断是否仍属当前连接）
        var evtPipe = _evtPipeStream;
        var epoch = Volatile.Read(ref _connectionEpoch);
        _evtThread = new Thread(() => EventLoop(evtPipe, epoch))
        {
            IsBackground = true,
            Name = "HL-IpcEvents",
        };
        _evtThread.Start();

        // 开机拉起事件流即刷新（ConnectBoth 可能由看门狗线程调用 → 封送 UI 线程）
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { StateChanged?.Invoke(); } catch { }
        });
    }

    private static System.IO.Pipes.NamedPipeClientStream OpenPipe(bool forRequests)
    {
        var pipe = new System.IO.Pipes.NamedPipeClientStream(
            ".", PipeName, System.IO.Pipes.PipeDirection.InOut,
            System.IO.Pipes.PipeOptions.None);
        // daemon 未启动时 500ms 内失败，调用方决定回退演示源
        pipe.Connect(2000);
        return pipe;
    }

    // ---------------------------------------------------------------- 可超时的读取

    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool PeekNamedPipe(
        Microsoft.Win32.SafeHandles.SafePipeHandle hPipe,
        byte[]? lpBuffer, uint nBufferSize, out uint lpBytesRead,
        out uint lpTotalBytesAvail, IntPtr lpBytesLeftThisMessage);

    /// <summary>
    /// 等到管道上有可读数据；超时返回 false。
    ///
    /// NamedPipeClientStream 不支持设置同步读超时（ReadTimeout 会抛 InvalidOperationException），
    /// 所以无法靠属性控制阻塞时长。这里用 PeekNamedPipe 轮询绕开：
    /// 没有数据就短暂让出 CPU 再查，超过期限就放弃，
    /// 从而让 Request() 一定能返回、一定释放 _reqLock。
    /// </summary>
    private static bool WaitForData(System.IO.Pipes.NamedPipeClientStream pipe, int timeoutMs)
    {
        var deadline = Environment.TickCount64 + timeoutMs;
        while (true)
        {
            if (PeekNamedPipe(pipe.SafePipeHandle, null, 0, out _, out var avail, IntPtr.Zero))
            {
                if (avail > 0) return true;
            }
            else
            {
                // 句柄失效/管道已断：当作无数据返回，由调用方按断开处理
                return false;
            }

            if (Environment.TickCount64 >= deadline) return false;
            Thread.Sleep(2);   // 2ms 粒度：足够灵敏，又不会把核跑满
        }
    }

    // ---------------------------------------------------------------- 帧协议

    private static byte[] EncodeFrame(string json)
    {
        var body = System.Text.Encoding.UTF8.GetBytes(json);
        var frame = new byte[body.Length + 4];
        System.Buffers.Binary.BinaryPrimitives.WriteUInt32LittleEndian(
            frame.AsSpan(0, 4), (uint)body.Length);
        body.CopyTo(frame, 4);
        return frame;
    }

    /// <summary>读取一帧；管道断开返回 null。</summary>
    private static string? ReadFrame(System.IO.Pipes.NamedPipeClientStream pipe)
    {
        var header = new byte[4];
        if (!ReadExactly(pipe, header)) return null;
        var len = System.Buffers.Binary.BinaryPrimitives.ReadUInt32LittleEndian(header);
        if (len == 0) return "{}";
        if (len > 4 * 1024 * 1024) return null;   // 超过协议上限视为协议错误
        var body = new byte[len];
        if (!ReadExactly(pipe, body)) return null;
        return System.Text.Encoding.UTF8.GetString(body);
    }

    private static bool ReadExactly(System.IO.Pipes.NamedPipeClientStream pipe, byte[] buffer)
    {
        int off = 0;
        while (off < buffer.Length)
        {
            int got = pipe.Read(buffer, off, buffer.Length - off);
            if (got <= 0) return false;
            off += got;
        }
        return true;
    }

    // ---------------------------------------------------------------- 事件循环

    private void EventLoop(System.IO.Pipes.NamedPipeClientStream pipe, int epoch)
    {
        // 服务为进程生命周期单例，管道关闭（daemon 退出）即自然结束监听线程。
        while (true)
        {
            string? frame;
            try { frame = ReadFrame(pipe); }
            catch { break; }
            if (frame is null) break;
            HandlePush(frame);
        }
        // 旧代线程因主动重连 / MarkDisconnected / Adopt 而退出：不得污染新连接状态
        // （否则界面会误报「未连接」，看门狗也会据此反复重建）。
        if (Volatile.Read(ref _connectionEpoch) != epoch) return;
        // 事件通道断开：daemon 大概率已退出，通知页面刷新（页面会显示未连接）
        LastError = "与后台服务的连接已断开，等待重连。";
        _resyncNeeded = true;
        LauncherServiceProvider.RunOnUi(() =>
        {
            try { StateChanged?.Invoke(); } catch { /* 页面回调异常不拖垮监听线程 */ }
        });
    }

    private void HandlePush(string frame)
    {
        try
        {
            using var doc = System.Text.Json.JsonDocument.Parse(frame);
            var root = doc.RootElement;
            var type = root.GetProperty("type").GetString();
            switch (type)
            {
                case "rule.state_changed":
                    var ruleId = root.GetProperty("payload").GetProperty("rule_id").GetString() ?? "";
                    var status = (RuleStatus)root.GetProperty("payload").GetProperty("status").GetInt32();
                    _ruleStatus[ruleId] = status;
                    RequestNotify();
                    break;
                case "rules.changed":
                    // daemon 侧改动了规则配置/启用状态（如托盘切换场景），失效缓存并刷新页面
                    InvalidateRuleCache();
                    RequestNotify();
                    break;
                case "scenes.changed":
                    // daemon 侧改动了场景清单（新建/删除，或规则被删导致场景成员变化）
                    RaiseScenesChanged();
                    break;
                case "log.created":
                    _liveLogs.Enqueue(ParseLogEntry(root.GetProperty("payload")));
                    while (_liveLogs.Count > 500) _liveLogs.TryDequeue(out _);
                    _liveLogVersion++;   // 合并列表缓存失效，下次读取时重建一次
                    RequestNotify();
                    break;
                case "daemon.status_changed":
                    var p = root.GetProperty("payload");
                    if (p.TryGetProperty("monitoring_paused", out var mp))
                        MonitoringPaused = mp.GetBoolean();
                    RequestNotify();
                    break;
                case "daemon.exiting":
                    // 托盘「退出程序」：daemon 即将停止，通知 UI 主动退出且不再拉起。
                    // 先走服务门面统一收尾（停看门狗 + 触发 App 退出），再抛实例事件。
                    LauncherServiceProvider.NotifyDaemonExiting();
                    LauncherServiceProvider.RunOnUi(() =>
                    {
                        try { DaemonExiting?.Invoke(); } catch { /* 订阅者异常不影响退出 */ }
                    });
                    break;
                case "device.connected":
                case "device.disconnected":
                case "device.updated":
                    // 推送自带完整设备 JSON —— 直接写进快照，
                    // 并逐条投递给设备页做单行原位更新，不再触发全表刷新。
                    if (UpsertDeviceSnapshot(root.GetProperty("payload"), out var changed))
                        RaiseDeviceChanged(changed!);
                    break;
                default:
                    // 其余推送（process.updated / application.*）不改变设备列表，
                    // 但仍需通知界面（应用页要更新）。
                    RequestNotify();
                    break;
            }
        }
        catch
        {
            // 推送帧解析失败不致命
        }
    }

    // ---------------------------------------------------------------- 重连后全量同步

    /// <summary>
    /// 断线/重连后拉一次完整快照，避免只靠增量推送导致状态与 daemon 不一致。
    /// 返回 true 表示本次确实完成了同步。
    ///
    /// 这个方法是给**后台**（看门狗定时器）调用的：它会连续发 5 个请求，
    /// 每次都要求锁。如果让 UI 线程也走这条长链路，界面就会被这些请求拖住。
    /// 因此页面刷新一律读本地快照，只有这里才允许做「多请求」的全量同步。
    /// </summary>
    public bool ResyncIfNeeded()
    {
        if (!_resyncNeeded || !DaemonConnected) return false;
        _resyncNeeded = false;
        try
        {
            _ruleStatus.Clear();
            while (_liveLogs.TryDequeue(out _)) { }
            _liveLogVersion++;
            lock (_snapLock)
            {
                _logCache = null;
                _logMerged = null;
                _logMergedCount = -1;
                _logMergedVersion = -1;
            }
            InvalidateRuleCache();
            InvalidateDeviceSnapshot();
            lock (_snapLock) { _metaSnapshotValid = false; _metaSnapshotVersion++; }
            _settingsCache = null;
            lock (_procStateLock) { _procStateAt = 0; }
            _ = GetDevices();
            _ = GetRules();
            _ = GetDeviceMetas();
            _ = GetSettings();
            _ = GetRecentLogs(50);
            LastError = "";
            RequestNotify();     // 后台线程不得直接触碰 UI 回调
            return true;
        }
        catch (Exception ex)
        {
            LastError = "重新同步后台服务状态失败：" + ex.Message;
            _resyncNeeded = true;
            RequestNotify();
            return false;
        }
    }

    // ---------------------------------------------------------------- 请求-响应

    /// <summary>发送请求并等待同 message_id 的响应。响应流中的推送帧即时转发。</summary>
    private System.Text.Json.JsonElement Request(string type, System.Text.Json.Nodes.JsonNode? payload,
        int timeoutMs = RequestTimeoutMs)
    {
        // 取锁也要限时：若另一个线程正卡在一个不回的请求里，
        // 无期限地等 lock 会让本线程（可能是 UI 线程）永久冻结。
        // 拿不到锁就直接失败，让调用方走缓存/错误提示，绝不挂死界面。
        if (!System.Threading.Monitor.TryEnter(_reqLock, timeoutMs))
            throw new TimeoutException("等待 IPC 通道繁忙超时（另一请求未返回）");

        var lockHeld = true;
        try
        {
            // 可重新赋值：重连分支会把管道实例换成新建的那个
            System.IO.Pipes.NamedPipeClientStream? pipe = _reqPipeStream;
            if (pipe is null || !pipe.IsConnected) throw new IOException("daemon 管道未连接");
            var messageId = $"{Environment.ProcessId}-{Guid.NewGuid():N}";

            var root = new System.Text.Json.Nodes.JsonObject
            {
                ["protocol_version"] = ProtocolVersion,
                ["message_id"] = messageId,
                ["type"] = type,
                ["payload"] = payload ?? new System.Text.Json.Nodes.JsonObject(),
            };

            for (int attempt = 0; attempt < 2; attempt++)
            {
                try
                {
                    pipe.Write(EncodeFrame(root.ToJsonString()));
                    pipe.Flush();
                    // 读循环：跳过推送帧，直到拿到匹配 message_id 的响应
                    for (; ; )
                    {
                        // 带超时读取：daemon 不在 timeoutMs 内回应就放弃，
                        // 否则这里会无限阻塞并一直握着 _reqLock。
                        if (!WaitForData(pipe, timeoutMs))
                        {
                            throw new TimeoutException($"daemon 未在 {timeoutMs}ms 内响应 {type}");
                        }

                        var frame = ReadFrame(pipe) ?? throw new IOException("管道已断开");
                        using var doc = System.Text.Json.JsonDocument.Parse(frame);
                        var resp = doc.RootElement;
                        var respType = resp.GetProperty("type").GetString();
                        var respId = resp.GetProperty("message_id").GetString();
                        if (resp.TryGetProperty("protocol_version", out var pv) &&
                            pv.GetInt32() != ProtocolVersion)
                        {
                            LastError = $"daemon 协议版本不兼容（期望 {ProtocolVersion}，实际 {pv.GetInt32()}）。";
                            throw new InvalidOperationException(LastError);
                        }
                        if (respId != messageId)
                        {
                            HandlePush(frame);   // 响应通道上的推送帧
                            continue;
                        }
                        if (respType is "error.invalid_message" or "error.unknown_type" or "error.internal")
                        {
                            var detail = resp.GetProperty("payload").TryGetProperty("detail", out var d)
                                ? d.GetString() : "未知错误";
                            LastError = $"daemon 返回错误: {detail}";
                            throw new InvalidOperationException(LastError);
                        }
                        // 返回克隆（doc 即将释放）
                        return resp.Clone();
                    }
                }
                catch (IOException) when (attempt == 0)
                {
                    // 第一次失败：重连一次再试（daemon 重启场景）。
                    // 注意：ConnectBoth 会释放并重建两条管道、还会新起一个事件线程，
                    // 只能在锁外做 —— 否则重建过程与其它请求交错，
                    // 可能出现「刚换掉的旧管道还被另一线程用着」的竞态。
                    // 因此这里先把锁交出去，重连后再重新取锁继续这次请求。
                    System.Threading.Monitor.Exit(_reqLock);
                    lockHeld = false;
                    ConnectBoth();
                    if (!System.Threading.Monitor.TryEnter(_reqLock, RequestTimeoutMs))
                        throw new TimeoutException("重连后等待 IPC 通道超时");
                    lockHeld = true;
                    // 重连后管道实例已换新，必须用新的那个
                    pipe = _reqPipeStream;
                    if (pipe is null || !pipe.IsConnected) throw new IOException("重连后管道仍不可用");
                }
                catch (ObjectDisposedException) when (attempt == 0)
                {
                    // 管道被 Ping()/其它线程销毁：走同样的重连重试路径
                    System.Threading.Monitor.Exit(_reqLock);
                    lockHeld = false;
                    ConnectBoth();
                    if (!System.Threading.Monitor.TryEnter(_reqLock, RequestTimeoutMs))
                        throw new TimeoutException("重连后等待 IPC 通道超时");
                    lockHeld = true;
                    pipe = _reqPipeStream;
                    if (pipe is null || !pipe.IsConnected) throw new IOException("重连后管道仍不可用");
                }
            }
            throw new IOException("IPC 请求失败（已重试）");
        }
        finally
        {
            if (lockHeld) System.Threading.Monitor.Exit(_reqLock);
        }
    }

    private static System.Text.Json.Nodes.JsonNode? Payload(Action<System.Text.Json.Nodes.JsonObject> build)
    {
        var obj = new System.Text.Json.Nodes.JsonObject();
        build(obj);
        return obj;
    }

    // ---------------------------------------------------------------- JSON 映射（字段与 C++ modeljson 一一对应）

    private static DateTime FromUnixMs(double ms) =>
        ms <= 0 ? DateTime.MinValue : DateTimeOffset.FromUnixTimeMilliseconds((long)ms).LocalDateTime;

    private static DeviceInfo ParseDevice(System.Text.Json.JsonElement j)
    {
        var identity = j;
        var info = new DeviceInfo
        {
            Identity = new DeviceIdentity
            {
                Id = identity.GetProperty("id").GetString() ?? "",
                PhysicalId = identity.GetProperty("physical_id").GetString() ?? "",
                InstanceId = identity.GetProperty("instance_id").GetString() ?? "",
                HardwareId = identity.GetProperty("hardware_id").GetString() ?? "",
                InterfacePath = identity.GetProperty("interface_path").GetString() ?? "",
                FriendlyName = identity.GetProperty("friendly_name").GetString() ?? "",
                Serial = identity.GetProperty("serial").GetString() ?? "",
                Vid = (ushort)identity.GetProperty("vid").GetInt32(),
                Pid = (ushort)identity.GetProperty("pid").GetInt32(),
                Type = (DeviceType)identity.GetProperty("type").GetInt32(),
                Description = identity.GetProperty("description").GetString() ?? "",
            },
            State = (DeviceState)j.GetProperty("state").GetInt32(),
            Ignored = j.GetProperty("ignored").GetBoolean(),
            LastSeen = FromUnixMs(j.GetProperty("last_seen_ms").GetDouble()),
            StableCount = j.GetProperty("stable_count").GetInt32(),
        };
        // v2：类别属性快照（volume_label / ssid / drive_letter / capacity_bytes 等）
        if (j.TryGetProperty("attributes", out var attrs) &&
            attrs.ValueKind == System.Text.Json.JsonValueKind.Object)
        {
            foreach (var kv in attrs.EnumerateObject())
                info.Attributes[kv.Name] = kv.Value.GetString() ?? "";
        }
        return info;
    }

    private static DeviceMeta ParseDeviceMeta(System.Text.Json.JsonElement j) => new()
    {
        DeviceId = j.GetProperty("device_id").GetString() ?? "",
        Alias = j.GetProperty("alias").GetString() ?? "",
        Group = j.GetProperty("group").GetString() ?? "",
        // 启动策略随规则条件保存（ParseConditions 读 startup_policy），不是设备元数据。
    };

    private static DryRunCondition ParseDryRunCondition(System.Text.Json.JsonElement j)
    {
        var c = new DryRunCondition
        {
            Met = j.GetProperty("met").GetBoolean(),
            IsGroup = j.GetProperty("is_group").GetBoolean(),
            Logic = j.GetProperty("logic").GetString() ?? "",
            Target = j.GetProperty("target").GetString() ?? "",
            // 事件源条件不带 state 字段；缺省按 Connected 处理，避免整页解析失败
            State = ParseConditionState(j.TryGetProperty("state", out var st) ? st.GetString() : null),
            Detail = j.GetProperty("detail").GetString() ?? "",
        };
        foreach (var child in j.GetProperty("children").EnumerateArray())
            c.Children.Add(ParseDryRunCondition(child));
        return c;
    }

    private static DryRunAction ParseDryRunAction(System.Text.Json.JsonElement j) => new()
    {
        AppName = j.GetProperty("app_name").GetString() ?? "",
        Path = j.GetProperty("path").GetString() ?? "",
        DelayMs = j.GetProperty("delay_ms").GetInt32(),
        Action = j.GetProperty("action").GetInt32(),
        ActionText = j.GetProperty("action_text").GetString() ?? "",
        Reason = j.GetProperty("reason").GetString() ?? "",
    };

    private static DryRunRule ParseDryRunRule(System.Text.Json.JsonElement j)
    {
        var r = new DryRunRule
        {
            Id = j.GetProperty("id").GetString() ?? "",
            Name = j.GetProperty("name").GetString() ?? "",
            Enabled = j.GetProperty("enabled").GetBoolean(),
            Matched = j.GetProperty("matched").GetBoolean(),
            DelayMs = j.GetProperty("delay_ms").GetInt32(),
            DisconnectSummary = j.GetProperty("disconnect_summary").GetString() ?? "",
            ExecutionSummary = j.TryGetProperty("execution_summary", out var es) ? es.GetString() ?? "" : "",
            Conditions = ParseDryRunCondition(j.GetProperty("conditions")),
        };
        // v2：排除条件求值结果（空组 detail 为「空条件组」，面板显示为无排除）
        if (j.TryGetProperty("exclusions", out var exc) &&
            exc.ValueKind == System.Text.Json.JsonValueKind.Object)
        {
            r.Exclusions = ParseDryRunCondition(exc);
        }
        foreach (var a in j.GetProperty("actions").EnumerateArray())
            r.Actions.Add(ParseDryRunAction(a));
        // v3：服务动作摘要（旧 daemon 无此字段 → 空列表）
        if (j.TryGetProperty("services", out var svcs) &&
            svcs.ValueKind == System.Text.Json.JsonValueKind.Array)
        {
            foreach (var s in svcs.EnumerateArray())
                r.Services.Add(s.GetString() ?? "");
        }
        // v3：动作链步骤摘要（DryRun 生成；旧 daemon 无此字段 → 空列表）
        if (j.TryGetProperty("action_steps", out var steps) &&
            steps.ValueKind == System.Text.Json.JsonValueKind.Array)
        {
            foreach (var s in steps.EnumerateArray())
                r.ActionStepSummary.Add(s.GetString() ?? "");
        }
        // rule.diagnose 附加字段（试运行不带，缺字段时保持默认）
        if (j.TryGetProperty("runtime", out var rt) &&
            rt.ValueKind == System.Text.Json.JsonValueKind.Object)
        {
            r.Runtime = new RuleRuntime
            {
                Status = rt.TryGetProperty("status", out var st) ? st.GetInt32() : 0,
                StatusText = rt.TryGetProperty("status_text", out var stt) ? stt.GetString() ?? "" : "",
                LastResultSuccess = rt.TryGetProperty("last_result_success", out var srs) && srs.GetBoolean(),
                LastResultMessage = rt.TryGetProperty("last_result_message", out var srm) ? srm.GetString() ?? "" : "",
                LastExecutedMs = rt.TryGetProperty("last_executed_ms", out var lem) ? lem.GetDouble() : 0,
                ExecuteCount = rt.TryGetProperty("execute_count", out var ec) ? ec.GetInt32() : 0,
            };
        }
        if (j.TryGetProperty("recent_logs", out var rlogs) &&
            rlogs.ValueKind == System.Text.Json.JsonValueKind.Array)
        {
            foreach (var lg in rlogs.EnumerateArray()) r.RecentLogs.Add(ParseLogEntry(lg));
        }
        if (j.TryGetProperty("diagnosis", out var diag))
            r.Diagnosis = diag.GetString() ?? "";
        return r;
    }

    private static LogEntry ParseLogEntry(System.Text.Json.JsonElement j) => new()
    {
        Time = FromUnixMs(j.GetProperty("time_ms").GetDouble()),
        Type = (EventType)j.GetProperty("type").GetInt32(),
        Level = j.GetProperty("level").GetInt32(),
        Device = j.GetProperty("device").GetString() ?? "",
        Rule = j.GetProperty("rule").GetString() ?? "",
        Action = j.GetProperty("action").GetString() ?? "",
        Result = j.GetProperty("result").GetString() ?? "",
    };

    private static ConditionGroup ParseConditions(System.Text.Json.JsonElement j)
    {
        var g = new ConditionGroup
        {
            Logic = ParseLogic(j.GetProperty("logic").GetString()),
        };
        foreach (var item in j.GetProperty("conditions").EnumerateArray())
        {
            bool enabled = item.TryGetProperty("enabled", out var en) && en.ValueKind == System.Text.Json.JsonValueKind.False
                ? false : true;   // 老配置省略 enabled 时默认启用
            if (item.TryGetProperty("group", out var sub))
            {
                g.Children.Add(new ConditionNode { IsGroup = true, Enabled = enabled, Group = ParseConditions(sub) });
            }
            else
            {
                var n = new ConditionNode
                {
                    IsGroup = false,
                    Enabled = enabled,
                    DeviceId = item.TryGetProperty("device", out var dev) ? dev.GetString() ?? "" : "",
                    // 事件源条件（source 对象）不带 state 字段，缺字段时默认 Connected
                    State = ParseConditionState(item.TryGetProperty("state", out var stStr) ? stStr.GetString() : null),
                    // 启动策略随条件保存（设备/设备组条件各自携带；缺省/越界为 3 未设置）
                    StartupPolicy = item.TryGetProperty("startup_policy", out var sp) &&
                                    sp.TryGetInt32(out var policy) && policy >= 0 && policy <= 3
                        ? policy : 3,
                };
                // v2：属性匹配形态（category/type 非 0 即为属性匹配）
                // v3：事件源形态（source.type 非 0）与设备/属性形态互斥：
                // 若 JSON 带 source 对象则按事件源解析，不再读 category/type 等设备字段。
                bool hasSource = item.TryGetProperty("source", out var srcObj) &&
                                 srcObj.ValueKind == System.Text.Json.JsonValueKind.Object;
                if (hasSource)
                {
                    n.Source = ParseEventSource(srcObj);
                }
                else
                {
                    if (item.TryGetProperty("category", out var cat)) n.Category = (DeviceCategory)cat.GetInt32();
                    if (item.TryGetProperty("type", out var t)) n.Type = (DeviceType)t.GetInt32();
                    if (item.TryGetProperty("name", out var name) && name.ValueKind == System.Text.Json.JsonValueKind.Object)
                    {
                        n.Name = ParseMatchPattern(name);
                    }
                    if (item.TryGetProperty("property_key", out var pk))
                    {
                        n.PropertyKey = pk.GetString() ?? "";
                        if (item.TryGetProperty("property", out var prop) &&
                            prop.ValueKind == System.Text.Json.JsonValueKind.Object)
                        {
                            n.Property = ParseMatchPattern(prop);
                        }
                    }
                    // 设备类型专有设置（老配置缺省 None；越界值回退 None）
                    if (item.TryGetProperty("specific_kind", out var sk) && sk.TryGetInt32(out var skv) &&
                        skv >= 1 && skv <= 3)
                    {
                        n.Specific = (SpecificCondition)skv;
                        if (n.Specific == SpecificCondition.NetworkLink)
                            n.LinkConnected = (item.TryGetProperty("link_connected", out var lc) &&
                                               lc.ValueKind == System.Text.Json.JsonValueKind.False) ? 0 : 1;
                        else if (n.Specific == SpecificCondition.WifiSsid)
                        {
                            n.WifiMode = item.TryGetProperty("wifi_mode", out var wm) &&
                                         wm.TryGetInt32(out var wmv) && wmv >= 0 && wmv <= 3
                                ? (WifiSsidCondition)wmv : WifiSsidCondition.ConnectedTo;
                            if (item.TryGetProperty("ssid", out var ssid) &&
                                ssid.ValueKind == System.Text.Json.JsonValueKind.Object)
                                n.Ssid = ParseMatchPattern(ssid);
                        }
                        else if (n.Specific == SpecificCondition.DeviceCount)
                        {
                            n.CountOp = item.TryGetProperty("count_op", out var co) &&
                                        co.TryGetInt32(out var cov) && cov >= 0 && cov <= 4
                                ? (CountCompare)cov : CountCompare.GreaterThan;
                            n.CountValue = item.TryGetProperty("count_value", out var cv) &&
                                           cv.TryGetInt32(out var cvv) && cvv >= 0 && cvv <= 64
                                ? cvv : 1;
                        }
                    }
                }
                g.Children.Add(n);
            }
        }
        return g;
    }

    private static MatchPattern ParseMatchPattern(System.Text.Json.JsonElement j) => new()
    {
        Mode = ParseMatchMode(j.GetProperty("mode").GetString()),
        Pattern = j.TryGetProperty("pattern", out var p) ? p.GetString() ?? "" : "",
    };

    // ---- v3：事件源条件（进程 / 窗口 / 定时）----

    private static EventSourceCondition ParseEventSource(System.Text.Json.JsonElement j)
    {
        var s = new EventSourceCondition();
        var type = j.TryGetProperty("type", out var tv) ? tv.GetString() : "";
        s.Type = type switch
        {
            "process" => EventSourceType.Process,
            "window" => EventSourceType.Window,
            "schedule" => EventSourceType.Schedule,
            "power" => EventSourceType.Power,
            "session" => EventSourceType.Session,
            "service" => EventSourceType.Service,
            _ => EventSourceType.None,
        };
        if (s.Type == EventSourceType.Process)
        {
            if (j.TryGetProperty("process", out var p) && p.ValueKind == System.Text.Json.JsonValueKind.Object)
                s.Process = ParseMatchPattern(p);
            s.ProcessEvent = j.TryGetProperty("process_event", out var pe) &&
                             pe.GetString() == "not_running"
                ? ProcessEventKind.NotRunning : ProcessEventKind.Running;
        }
        else if (s.Type == EventSourceType.Window)
        {
            if (j.TryGetProperty("window_title", out var wt) && wt.ValueKind == System.Text.Json.JsonValueKind.Object)
                s.WindowTitle = ParseMatchPattern(wt);
            if (j.TryGetProperty("window_class", out var wc) && wc.ValueKind == System.Text.Json.JsonValueKind.Object)
                s.WindowClass = ParseMatchPattern(wc);
            s.WindowEvent = WindowEventKind.Foreground;
        }
        else if (s.Type == EventSourceType.Schedule)
        {
            s.ScheduleMinute = NonnegInt(j, "schedule_minute", 8 * 60);
            s.ScheduleDaysMask = NonnegInt(j, "schedule_days_mask", 0x7F) & 0x7F;
        }
        else if (s.Type == EventSourceType.Power)
        {
            var pc = j.TryGetProperty("power_condition", out var pcv) ? pcv.GetString() : "";
            s.PowerCond = pc switch
            {
                "on_battery" => PowerConditionType.OnBattery,
                "battery_below" => PowerConditionType.BatteryBelow,
                "charging" => PowerConditionType.Charging,
                _ => PowerConditionType.OnAcPower,
            };
            s.BatteryPercent = Math.Clamp(NonnegInt(j, "battery_percent", 20), 0, 100);
        }
        else if (s.Type == EventSourceType.Session)
        {
            var sc = j.TryGetProperty("session_condition", out var scv) ? scv.GetString() : "";
            s.SessionCond = sc switch
            {
                "unlocked" => SessionConditionType.Unlocked,
                "logged_on" => SessionConditionType.LoggedOn,
                "logged_off" => SessionConditionType.LoggedOff,
                _ => SessionConditionType.Locked,
            };
        }
        else if (s.Type == EventSourceType.Service)
        {
            s.ServiceName = j.TryGetProperty("service_name", out var sn) ? sn.GetString() ?? "" : "";
            var svc = j.TryGetProperty("service_condition", out var svcv) ? svcv.GetString() : "";
            s.ServiceCond = svc == "stopped" ? ServiceConditionType.Stopped : ServiceConditionType.Running;
        }
        return s;
    }

    private static System.Text.Json.Nodes.JsonObject EventSourceToJson(EventSourceCondition s)
    {
        var o = new System.Text.Json.Nodes.JsonObject
        {
            ["type"] = s.Type switch
            {
                EventSourceType.Process => "process",
                EventSourceType.Window => "window",
                EventSourceType.Schedule => "schedule",
                EventSourceType.Power => "power",
                EventSourceType.Session => "session",
                EventSourceType.Service => "service",
                _ => "none",
            },
        };
        switch (s.Type)
        {
        case EventSourceType.Process:
            o["process"] = new System.Text.Json.Nodes.JsonObject
            {
                ["mode"] = MatchModeToString(s.Process.Mode),
                ["pattern"] = s.Process.Pattern,
            };
            o["process_event"] = s.ProcessEvent == ProcessEventKind.NotRunning ? "not_running" : "running";
            break;
        case EventSourceType.Window:
            if (!string.IsNullOrEmpty(s.WindowTitle.Pattern))
                o["window_title"] = new System.Text.Json.Nodes.JsonObject
                {
                    ["mode"] = MatchModeToString(s.WindowTitle.Mode),
                    ["pattern"] = s.WindowTitle.Pattern,
                };
            if (!string.IsNullOrEmpty(s.WindowClass.Pattern))
                o["window_class"] = new System.Text.Json.Nodes.JsonObject
                {
                    ["mode"] = MatchModeToString(s.WindowClass.Mode),
                    ["pattern"] = s.WindowClass.Pattern,
                };
            o["window_event"] = "foreground";
            break;
        case EventSourceType.Schedule:
            o["schedule_minute"] = Math.Clamp(s.ScheduleMinute, 0, 24 * 60 - 1);
            o["schedule_days_mask"] = s.ScheduleDaysMask & 0x7F;
            break;
        case EventSourceType.Power:
            o["power_condition"] = s.PowerCond switch
            {
                PowerConditionType.OnBattery => "on_battery",
                PowerConditionType.BatteryBelow => "battery_below",
                PowerConditionType.Charging => "charging",
                _ => "on_ac_power",
            };
            o["battery_percent"] = Math.Clamp(s.BatteryPercent, 0, 100);
            break;
        case EventSourceType.Session:
            o["session_condition"] = s.SessionCond switch
            {
                SessionConditionType.Unlocked => "unlocked",
                SessionConditionType.LoggedOn => "logged_on",
                SessionConditionType.LoggedOff => "logged_off",
                _ => "locked",
            };
            break;
        case EventSourceType.Service:
            o["service_name"] = s.ServiceName ?? "";
            o["service_condition"] = s.ServiceCond == ServiceConditionType.Stopped ? "stopped" : "running";
            break;
        }
        return o;
    }

    // ---- v3：动作链步骤 ----

    private static ActionStep ParseActionStep(System.Text.Json.JsonElement j)
    {
        string kindStr = j.TryGetProperty("kind", out var kv) ? kv.GetString() ?? "" : "wait";
        var step = new ActionStep
        {
            Kind = kindStr switch
            {
                "run_application" => ActionStepKind.RunApplication,
                "run_service" => ActionStepKind.RunService,
                "trigger_rule" => ActionStepKind.TriggerRule,
                "run_command" => ActionStepKind.RunCommand,
                "set_default_audio" => ActionStepKind.SetDefaultAudio,
                "set_audio_volume" => ActionStepKind.SetAudioVolume,
                "set_service_start_type" => ActionStepKind.SetServiceStartType,
                "file_operation" => ActionStepKind.FileOperation,
                "kill_application" => ActionStepKind.KillApplication,
                _ => ActionStepKind.Wait,
            },
            Enabled = !j.TryGetProperty("enabled", out var en) || en.ValueKind != System.Text.Json.JsonValueKind.False,
            DelayMs = NonnegInt(j, "delay_ms", 0),
            TargetRuleId = j.TryGetProperty("target_rule_id", out var tr) ? tr.GetString() ?? "" : "",
            TargetApplicationId = j.TryGetProperty("target_application_id", out var ta) ? ta.GetString() ?? "" : "",
            TargetServiceName = j.TryGetProperty("target_service_name", out var ts) ? ts.GetString() ?? "" : "",
            ServiceStart = !j.TryGetProperty("service_start", out var ss) || ss.ValueKind != System.Text.Json.JsonValueKind.False,
            ServiceWaitForState = j.TryGetProperty("service_wait_for_state", out var sw) && sw.ValueKind == System.Text.Json.JsonValueKind.True,
            ServiceTargetState = j.TryGetProperty("service_target_state", out var st) && st.ValueKind == System.Text.Json.JsonValueKind.Number && st.GetInt32() == 1 ? 1 : 4,
            ServiceWaitTimeoutMs = Math.Clamp(NonnegInt(j, "service_wait_timeout_ms", 30000), 0, 600000),
            ServiceStartType = j.TryGetProperty("service_start_type", out var sst) && sst.ValueKind == System.Text.Json.JsonValueKind.Number ? sst.GetInt32() : 3,
            CommandLine = j.TryGetProperty("command_line", out var cl) ? cl.GetString() ?? "" : "",
            WorkingDirectory = j.TryGetProperty("working_directory", out var wd) ? wd.GetString() ?? "" : "",
            WaitCompletion = j.TryGetProperty("wait_completion", out var wc) && wc.ValueKind == System.Text.Json.JsonValueKind.True,
            TimeoutMs = NonnegInt(j, "timeout_ms", 30000),
            CaptureOutput = j.TryGetProperty("capture_output", out var co) && co.ValueKind == System.Text.Json.JsonValueKind.True,
            UsePowerShell = j.TryGetProperty("use_powershell", out var up) && up.ValueKind == System.Text.Json.JsonValueKind.True,
            AudioEndpointId = j.TryGetProperty("audio_endpoint_id", out var ae) ? ae.GetString() ?? "" : "",
            AudioRender = !j.TryGetProperty("audio_render", out var ar) || ar.ValueKind != System.Text.Json.JsonValueKind.False,
            AudioMute = j.TryGetProperty("audio_mute", out var am) && am.ValueKind == System.Text.Json.JsonValueKind.True,
            AudioVolumePercent = j.TryGetProperty("audio_volume_percent", out var av) && av.ValueKind == System.Text.Json.JsonValueKind.Number ? av.GetInt32() : -1,
            FileOp = Math.Clamp(NonnegInt(j, "file_op", 0), 0, 3),
            FileSource = j.TryGetProperty("file_source", out var fs) ? fs.GetString() ?? "" : "",
            FileDestination = j.TryGetProperty("file_destination", out var fd) ? fd.GetString() ?? "" : "",
            FileOverwrite = j.TryGetProperty("file_overwrite", out var fo) && fo.ValueKind == System.Text.Json.JsonValueKind.True,
            FileCreateDirs = !j.TryGetProperty("file_create_dirs", out var fcd) || fcd.ValueKind != System.Text.Json.JsonValueKind.False,
            KillGraceMs = Math.Clamp(NonnegInt(j, "kill_grace_ms", 2000), 0, 600000),
            ForceKill = !j.TryGetProperty("force_kill", out var fk) || fk.ValueKind != System.Text.Json.JsonValueKind.False,
            AskUser = j.TryGetProperty("ask_user", out var au) && au.ValueKind == System.Text.Json.JsonValueKind.True,
        };
        return step;
    }

    private static System.Text.Json.Nodes.JsonObject ActionStepToJson(ActionStep s) => new()
    {
        ["kind"] = s.Kind switch
        {
            ActionStepKind.RunApplication => "run_application",
            ActionStepKind.RunService => "run_service",
            ActionStepKind.TriggerRule => "trigger_rule",
            ActionStepKind.RunCommand => "run_command",
            ActionStepKind.SetDefaultAudio => "set_default_audio",
            ActionStepKind.SetAudioVolume => "set_audio_volume",
            ActionStepKind.SetServiceStartType => "set_service_start_type",
            ActionStepKind.FileOperation => "file_operation",
            ActionStepKind.KillApplication => "kill_application",
            _ => "wait",
        },
        ["enabled"] = s.Enabled,
        ["delay_ms"] = Math.Clamp(s.DelayMs, 0, 600000),
        ["target_rule_id"] = s.TargetRuleId,
        ["target_application_id"] = s.TargetApplicationId,
        ["target_service_name"] = s.TargetServiceName,
        ["service_start"] = s.ServiceStart,
        ["service_wait_for_state"] = s.ServiceWaitForState,
        ["service_target_state"] = s.ServiceTargetState == 1 ? 1 : 4,
        ["service_wait_timeout_ms"] = Math.Clamp(s.ServiceWaitTimeoutMs, 0, 600000),
        ["service_start_type"] = s.ServiceStartType,
        ["command_line"] = s.CommandLine,
        ["working_directory"] = s.WorkingDirectory,
        ["wait_completion"] = s.WaitCompletion,
        ["timeout_ms"] = Math.Clamp(s.TimeoutMs, 0, 600000),
        ["capture_output"] = s.CaptureOutput,
        ["use_powershell"] = s.UsePowerShell,
        ["audio_endpoint_id"] = s.AudioEndpointId,
        ["audio_render"] = s.AudioRender,
        ["audio_mute"] = s.AudioMute,
        ["audio_volume_percent"] = s.AudioVolumePercent,
        ["file_op"] = Math.Clamp(s.FileOp, 0, 3),
        ["file_source"] = s.FileSource,
        ["file_destination"] = s.FileDestination,
        ["file_overwrite"] = s.FileOverwrite,
        ["file_create_dirs"] = s.FileCreateDirs,
        ["kill_grace_ms"] = Math.Clamp(s.KillGraceMs, 0, 600000),
        ["force_kill"] = s.ForceKill,
        ["ask_user"] = s.AskUser,
    };

    private static MatchMode ParseMatchMode(string? s) => s switch
    {
        "exact" => MatchMode.Exact,
        "wildcard" => MatchMode.Wildcard,
        "regex" => MatchMode.Regex,
        "not_contains" or "not-contains" => MatchMode.NotContains,
        _ => MatchMode.Contains,
    };

    private static string MatchModeToString(MatchMode m) => m switch
    {
        MatchMode.Exact => "exact",
        MatchMode.Wildcard => "wildcard",
        MatchMode.Regex => "regex",
        MatchMode.NotContains => "not_contains",
        _ => "contains",
    };

    /// <summary>条件节点 -> JSON（属性匹配形态与设备 Id 形态自动区分）。</summary>
    private static System.Text.Json.Nodes.JsonObject ConditionNodeToJson(ConditionNode n)
    {
        var node = new System.Text.Json.Nodes.JsonObject();
        node["enabled"] = n.Enabled;
        node["state"] = ConditionStateToString(n.State);
        // v3：事件源形态（source.type 非 None）优先于设备/属性形态
        if (n.Source.Type != EventSourceType.None)
        {
            node["source"] = EventSourceToJson(n.Source);
            return node;
        }
        if (!string.IsNullOrEmpty(n.DeviceId))
        {
            node["device"] = n.DeviceId;
            // 启动策略随条件保存（未设置 3 时不写出，与 daemon 侧一致）
            if (n.StartupPolicy >= 0 && n.StartupPolicy <= 2) node["startup_policy"] = n.StartupPolicy;
        }
        else
        {
            node["category"] = (int)n.Category;
            node["type"] = (int)n.Type;
            node["name"] = new System.Text.Json.Nodes.JsonObject
            {
                ["mode"] = MatchModeToString(n.Name.Mode),
                ["pattern"] = n.Name.Pattern,
            };
            if (!string.IsNullOrEmpty(n.PropertyKey))
            {
                node["property_key"] = n.PropertyKey;
                node["property"] = new System.Text.Json.Nodes.JsonObject
                {
                    ["mode"] = MatchModeToString(n.Property.Mode),
                    ["pattern"] = n.Property.Pattern,
                };
            }
            if (n.Specific != SpecificCondition.None)
            {
                node["specific_kind"] = (int)n.Specific;
                switch (n.Specific)
                {
                case SpecificCondition.NetworkLink:
                    node["link_connected"] = n.LinkConnected != 0;
                    break;
                case SpecificCondition.WifiSsid:
                    node["wifi_mode"] = (int)n.WifiMode;
                    if (!string.IsNullOrEmpty(n.Ssid.Pattern))
                    {
                        node["ssid"] = new System.Text.Json.Nodes.JsonObject
                        {
                            ["mode"] = MatchModeToString(n.Ssid.Mode),
                            ["pattern"] = n.Ssid.Pattern,
                        };
                    }
                    break;
                case SpecificCondition.DeviceCount:
                    node["count_op"] = (int)n.CountOp;
                    node["count_value"] = Math.Clamp(n.CountValue, 0, 64);
                    break;
                }
            }
        }
        return node;
    }

    private static LogicOp ParseLogic(string? s) => s switch
    {
        "OR" => LogicOp.Or,
        "NOT" => LogicOp.Not,
        _ => LogicOp.And,
    };

    private static string LogicToString(LogicOp op) => op switch
    {
        LogicOp.Or => "OR",
        LogicOp.Not => "NOT",
        _ => "AND",
    };

    private static ConditionState ParseConditionState(string? s) => s switch
    {
        "disconnected" => ConditionState.Disconnected,
        "all_connected" => ConditionState.AllConnected,
        "any_connected" => ConditionState.AnyConnected,
        "all_disconnected" => ConditionState.AllDisconnected,
        "disabled" => ConditionState.Disabled,
        _ => ConditionState.Connected,
    };

    private static string ConditionStateToString(ConditionState s) => s switch
    {
        ConditionState.Disconnected => "disconnected",
        ConditionState.AllConnected => "all_connected",
        ConditionState.AnyConnected => "any_connected",
        ConditionState.AllDisconnected => "all_disconnected",
        ConditionState.Disabled => "disabled",
        _ => "connected",
    };

    private static InstancePolicy ParsePolicy(string? s) => s switch
    {
        "activate" => InstancePolicy.Activate,
        "new_instance" => InstancePolicy.NewInstance,
        "single_instance" => InstancePolicy.SingleInstance,
        "ask" => InstancePolicy.Ask,
        _ => InstancePolicy.Skip,
    };

    private static string PolicyToString(InstancePolicy p) => p switch
    {
        InstancePolicy.Activate => "activate",
        InstancePolicy.NewInstance => "new_instance",
        InstancePolicy.SingleInstance => "single_instance",
        InstancePolicy.Ask => "ask",
        _ => "skip",
    };

    private static DisconnectAction ParseDisconnect(string? s) => s switch
    {
        "close_application" => DisconnectAction.CloseApplication,
        "no_action" => DisconnectAction.NoAction,
        "custom_action" => DisconnectAction.CustomAction,
        _ => DisconnectAction.KeepRunning,
    };

    private static string DisconnectToString(DisconnectAction a) => a switch
    {
        DisconnectAction.CloseApplication => "close_application",
        DisconnectAction.NoAction => "no_action",
        DisconnectAction.CustomAction => "custom_action",
        _ => "keep_running",
    };

    private static ServiceActionKind ParseServiceAction(string? s) => s switch
    {
        "start" => ServiceActionKind.Start,
        "stop" => ServiceActionKind.Stop,
        _ => ServiceActionKind.None,
    };

    private static string ServiceActionToString(ServiceActionKind k) => k switch
    {
        ServiceActionKind.Start => "start",
        ServiceActionKind.Stop => "stop",
        _ => "none",
    };

    private static ApplicationConfig ParseApplication(System.Text.Json.JsonElement a)
    {
        return new ApplicationConfig
        {
            Id = a.GetProperty("id").GetString() ?? "",
            Enabled = a.TryGetProperty("enabled", out var aEn) ? aEn.GetBoolean() : true,
            AskUser = a.TryGetProperty("ask_user", out var aAsk) && aAsk.GetBoolean(),
            Name = a.GetProperty("name").GetString() ?? "",
            Path = a.GetProperty("path").GetString() ?? "",
            WorkingDirectory = a.GetProperty("working_directory").GetString() ?? "",
            Arguments = a.GetProperty("arguments").GetString() ?? "",
            InstancePolicy = ParsePolicy(a.GetProperty("instance_policy").GetString()),
            StartupDelayMs = a.GetProperty("startup_delay_ms").GetInt32(),
            Minimize = a.GetProperty("minimize").GetBoolean(),
            Hidden = a.GetProperty("hidden").GetBoolean(),
            WaitForProcess = a.GetProperty("wait_for_process").GetBoolean(),
            RunAsAdmin = a.GetProperty("run_as_admin").GetBoolean(),
            SourceStartupName = a.GetProperty("source_startup_name").GetString() ?? "",
            SourceStartupLocation = a.GetProperty("source_startup_location").GetString() ?? "",
            SourceStartupCategoryInt = a.GetProperty("source_startup_category").GetInt32(),
            SourceStartupIsHklm = a.GetProperty("source_startup_is_hklm").GetBoolean(),
            Disconnect = a.TryGetProperty("disconnect", out var ad) &&
                         ad.ValueKind == System.Text.Json.JsonValueKind.Object
                ? ParseDisconnectPolicy(ad) : new DisconnectPolicy(),
        };
    }

    private static ServiceActionConfig ParseService(System.Text.Json.JsonElement s)
    {
        return new ServiceActionConfig
        {
            Name = s.GetProperty("name").GetString() ?? "",
            Enabled = s.TryGetProperty("enabled", out var sEn) ? sEn.GetBoolean() : true,
            AskUser = s.TryGetProperty("ask_user", out var sAsk) && sAsk.GetBoolean(),
            DisplayName = s.GetProperty("display_name").GetString() ?? "",
            ConnectAction = ParseServiceAction(s.GetProperty("connect_action").GetString()),
            DisconnectAction = ParseServiceAction(s.GetProperty("disconnect_action").GetString()),
        };
    }

    private static void ParseChain(System.Text.Json.JsonElement j, ChainConfig chain)
    {
        chain.Parallel = j.TryGetProperty("parallel", out var par) ? par.GetBoolean() : true;
        if (!j.TryGetProperty("items", out var items) ||
            items.ValueKind != System.Text.Json.JsonValueKind.Array) return;
        foreach (var it in items.EnumerateArray())
        {
            var kindStr = it.TryGetProperty("kind", out var k) ? k.GetString() : "action";
            var item = new ChainItem
            {
                Kind = kindStr switch
                {
                    "application" => ChainItemKind.Application,
                    "service" => ChainItemKind.Service,
                    _ => ChainItemKind.Action,
                },
                Enabled = it.TryGetProperty("enabled", out var en) ? en.GetBoolean() : true,
                Stage = it.TryGetProperty("stage", out var stg) ? Math.Max(0, stg.GetInt32()) : 0,
                AskUser = it.TryGetProperty("ask_user", out var ask) && ask.GetBoolean(),
                // v1.8.2：程序链项操作（缺省 launch，向后兼容旧配置）
                AppOp = string.Equals(it.TryGetProperty("app_op", out var op) ? op.GetString() : null,
                    "terminate", StringComparison.OrdinalIgnoreCase)
                    ? AppOperation.Terminate : AppOperation.Launch,
            };
            if (item.Kind == ChainItemKind.Application && it.TryGetProperty("app", out var app))
                item.App = ParseApplication(app);
            else if (item.Kind == ChainItemKind.Service && it.TryGetProperty("service", out var svc))
                item.Service = ParseService(svc);
            else if (it.TryGetProperty("action", out var act))
                item.Action = ParseActionStep(act);
            chain.Items.Add(item);
        }
    }

    private RuleConfig ParseRule(System.Text.Json.JsonElement j)
    {
        var r = new RuleConfig
        {
            Id = j.GetProperty("id").GetString() ?? "",
            Name = j.GetProperty("name").GetString() ?? "",
            Description = j.GetProperty("description").GetString() ?? "",
            Enabled = j.GetProperty("enabled").GetBoolean(),
            Priority = j.GetProperty("priority").GetInt32(),
            NotifyOnExecution = j.TryGetProperty("notify_on_execution", out var noe) && noe.ValueKind == System.Text.Json.JsonValueKind.True,
            Conditions = ParseConditions(j.GetProperty("conditions")),
        };
        if (j.TryGetProperty("exclusions", out var exc) && exc.ValueKind == System.Text.Json.JsonValueKind.Object)
            r.Exclusions = ParseConditions(exc);
        r.Execution = ParseExecutionPolicy(j);
        if (j.TryGetProperty("start_chain", out var sc) && sc.ValueKind == System.Text.Json.JsonValueKind.Object)
            ParseChain(sc, r.StartChain);
        if (j.TryGetProperty("stop_chain", out var tc) && tc.ValueKind == System.Text.Json.JsonValueKind.Object)
            ParseChain(tc, r.StopChain);

        // runtime 段（daemon 附加的引擎状态；rule.get_list 与 rule.diagnose 同结构）
        if (j.TryGetProperty("runtime", out var rt) &&
            rt.ValueKind == System.Text.Json.JsonValueKind.Object)
        {
            r.Runtime = new RuleRuntime
            {
                Status = rt.TryGetProperty("status", out var st) && st.ValueKind == System.Text.Json.JsonValueKind.Number ? st.GetInt32() : 0,
                StatusText = rt.TryGetProperty("status_text", out var stt) ? stt.GetString() ?? "" : "",
                LastResultSuccess = rt.TryGetProperty("last_result_success", out var srs) && srs.ValueKind == System.Text.Json.JsonValueKind.True,
                LastResultMessage = rt.TryGetProperty("last_result_message", out var srm) ? srm.GetString() ?? "" : "",
                LastExecutedMs = rt.TryGetProperty("last_executed_ms", out var lem) && lem.ValueKind == System.Text.Json.JsonValueKind.Number ? lem.GetDouble() : 0,
                ExecuteCount = rt.TryGetProperty("execute_count", out var ec) && ec.ValueKind == System.Text.Json.JsonValueKind.Number ? ec.GetInt32() : 0,
            };
            _ruleStatus[r.Id] = (RuleStatus)r.Runtime.Status;
        }
        return r;
    }

    private static int NonnegInt(System.Text.Json.JsonElement j, string key, int def) =>
        j.TryGetProperty(key, out var v) && v.ValueKind == System.Text.Json.JsonValueKind.Number && v.TryGetInt32(out int n)
            ? Math.Max(0, n) : def;

    private static ExecutionPolicy ParseExecutionPolicy(System.Text.Json.JsonElement rule)
    {
        var ex = rule.TryGetProperty("execution", out var v) &&
                 v.ValueKind == System.Text.Json.JsonValueKind.Object
            ? v : default;
        bool has = ex.ValueKind == System.Text.Json.JsonValueKind.Object;
        return new ExecutionPolicy
        {
            TriggerDelayMs = has ? NonnegInt(ex, "trigger_delay_ms", 0) : 0,
            CooldownMs = has ? NonnegInt(ex, "cooldown_ms", 0) : 0,
            ReconnectGraceMs = has ? NonnegInt(ex, "reconnect_grace_ms", 0) : 0,
            MaxTriggers = has ? NonnegInt(ex, "max_triggers", 0) : 0,
            RearmIntervalMs = has ? NonnegInt(ex, "rearm_interval_ms", 0) : 0,
            TimeWindowEnabled = has && ex.TryGetProperty("time_window_enabled", out var twe) && twe.GetBoolean(),
            TimeWindowStart = has && ex.TryGetProperty("time_window_start", out var tws)
                ? tws.GetString() ?? "09:00" : "09:00",
            TimeWindowEnd = has && ex.TryGetProperty("time_window_end", out var twe2)
                ? twe2.GetString() ?? "18:00" : "18:00",
            DaysMask = has ? NonnegInt(ex, "time_window_days", 0x7F) & 0x7F : 0x7F,
        };
    }

    private static DisconnectPolicy ParseDisconnectPolicy(System.Text.Json.JsonElement d) => new()
    {
        Action = ParseDisconnect(d.GetProperty("action").GetString()),
        GracePeriodMs = d.GetProperty("grace_period_ms").GetInt32(),
        ForceTerminate = d.GetProperty("force_terminate").GetBoolean(),
        CustomApplicationId = d.GetProperty("custom_application_id").GetString() ?? "",
        CustomDelayMs = d.GetProperty("custom_delay_ms").GetInt32(),
    };

    private static System.Text.Json.Nodes.JsonNode ApplicationToJson(ApplicationConfig a)
    {
        return new System.Text.Json.Nodes.JsonObject
        {
            ["id"] = a.Id,
            ["enabled"] = a.Enabled,
            ["ask_user"] = a.AskUser,
            ["name"] = a.Name,
            ["path"] = a.Path,
            ["working_directory"] = a.WorkingDirectory,
            ["arguments"] = a.Arguments,
            ["instance_policy"] = PolicyToString(a.InstancePolicy),
            ["startup_delay_ms"] = a.StartupDelayMs,
            ["minimize"] = a.Minimize,
            ["hidden"] = a.Hidden,
            ["wait_for_process"] = a.WaitForProcess,
            ["run_as_admin"] = a.RunAsAdmin,
            ["source_startup_name"] = a.SourceStartupName,
            ["source_startup_location"] = a.SourceStartupLocation,
            ["source_startup_category"] = a.SourceStartupCategoryInt,
            ["source_startup_is_hklm"] = a.SourceStartupIsHklm,
            ["disconnect"] = new System.Text.Json.Nodes.JsonObject
            {
                ["action"] = DisconnectToString(a.Disconnect.Action),
                ["grace_period_ms"] = a.Disconnect.GracePeriodMs,
                ["force_terminate"] = a.Disconnect.ForceTerminate,
                ["custom_application_id"] = a.Disconnect.CustomApplicationId,
                ["custom_delay_ms"] = a.Disconnect.CustomDelayMs,
            },
        };
    }

    private static System.Text.Json.Nodes.JsonNode ServiceToJson(ServiceActionConfig s)
    {
        return new System.Text.Json.Nodes.JsonObject
        {
            ["name"] = s.Name,
            ["enabled"] = s.Enabled,
            ["ask_user"] = s.AskUser,
            ["display_name"] = s.DisplayName,
            ["connect_action"] = ServiceActionToString(s.ConnectAction),
            ["disconnect_action"] = ServiceActionToString(s.DisconnectAction),
        };
    }

    private static System.Text.Json.Nodes.JsonNode ChainToJson(ChainConfig chain)
    {
        var items = new System.Text.Json.Nodes.JsonArray();
        foreach (var it in chain.Items)
        {
            var obj = new System.Text.Json.Nodes.JsonObject
            {
                ["kind"] = it.Kind switch
                {
                    ChainItemKind.Application => "application",
                    ChainItemKind.Service => "service",
                    _ => "action",
                },
                ["enabled"] = it.Enabled,
                ["stage"] = Math.Max(0, it.Stage),
                ["ask_user"] = it.AskUser,
            };
            if (it.Kind == ChainItemKind.Application)
            {
                obj["app"] = ApplicationToJson(it.App);
                // v1.8.2：程序链项操作；缺省 launch 不写键（与 daemon 序列化契约一致）
                if (it.AppOp == AppOperation.Terminate) obj["app_op"] = "terminate";
            }
            else if (it.Kind == ChainItemKind.Service) obj["service"] = ServiceToJson(it.Service);
            else obj["action"] = ActionStepToJson(it.Action);
            items.Add(obj);
        }
        return new System.Text.Json.Nodes.JsonObject
        {
            ["parallel"] = chain.Parallel,
            ["items"] = items,
        };
    }

    private static System.Text.Json.Nodes.JsonNode RuleToJson(RuleConfig r)
    {
        return new System.Text.Json.Nodes.JsonObject
        {
            ["id"] = r.Id,
            ["name"] = r.Name,
            ["description"] = r.Description,
            ["enabled"] = r.Enabled,
            ["priority"] = r.Priority,
            ["notify_on_execution"] = r.NotifyOnExecution,
            ["conditions"] = GroupToJson(r.Conditions),
            ["exclusions"] = GroupToJson(r.Exclusions),
            ["start_chain"] = ChainToJson(r.StartChain),
            ["stop_chain"] = ChainToJson(r.StopChain),
            ["execution"] = new System.Text.Json.Nodes.JsonObject
            {
                ["trigger_delay_ms"] = r.Execution.TriggerDelayMs,
                ["cooldown_ms"] = r.Execution.CooldownMs,
                ["reconnect_grace_ms"] = r.Execution.ReconnectGraceMs,
                ["max_triggers"] = r.Execution.MaxTriggers,
                ["rearm_interval_ms"] = r.Execution.RearmIntervalMs,
                ["time_window_enabled"] = r.Execution.TimeWindowEnabled,
                ["time_window_start"] = r.Execution.TimeWindowStart,
                ["time_window_end"] = r.Execution.TimeWindowEnd,
                ["time_window_days"] = r.Execution.DaysMask,
            },
            // v4：停止策略已下沉到每个程序（applications[].disconnect），规则级不再写出
        };
    }

    private static System.Text.Json.Nodes.JsonNode GroupToJson(ConditionGroup g)
    {
        var arr = new System.Text.Json.Nodes.JsonArray();
        foreach (var n in g.Children)
        {
            if (n.IsGroup) arr.Add(new System.Text.Json.Nodes.JsonObject
            {
                ["enabled"] = n.Enabled,
                ["group"] = GroupToJson(n.Group),
            });
            else arr.Add(ConditionNodeToJson(n));
        }
        return new System.Text.Json.Nodes.JsonObject
        {
            ["logic"] = LogicToString(g.Logic),
            ["conditions"] = arr,
        };
    }

    private static Settings ParseSettings(System.Text.Json.JsonElement s)
    {
        var st = new Settings
        {
            StartWithWindows = s.GetProperty("start_with_windows").GetBoolean(),
            MinimizeToTrayOnStart = s.GetProperty("minimize_to_tray").GetBoolean(),
            MinimizeToTrayOnClose = s.GetProperty("close_to_tray").GetBoolean(),
            Theme = s.GetProperty("theme").GetString() ?? "system",
            Language = s.TryGetProperty("language", out var lg) ? (lg.GetString() ?? "auto") : "auto",
            EnableLogging = s.GetProperty("enable_logging").GetBoolean(),
            LogLevel = s.GetProperty("log_level").GetInt32(),
            LogRetentionDays = s.GetProperty("log_retention_days").GetInt32(),
            LogMaxFileSizeKb = s.TryGetProperty("log_max_file_size_kb", out var mfs) ? mfs.GetInt32() : 1024,
            LogDirectory = s.GetProperty("log_directory").GetString() ?? "",
            UsbDebounceMs = s.GetProperty("usb_debounce_ms").GetInt32(),
            BluetoothDebounceMs = s.GetProperty("bluetooth_debounce_ms").GetInt32(),
            DisplayDebounceMs = s.GetProperty("display_debounce_ms").GetInt32(),
            PnpDebounceMs = s.GetProperty("pnp_debounce_ms").GetInt32(),
            NetworkDebounceMs = s.TryGetProperty("network_debounce_ms", out var nd) ? nd.GetInt32() : 1000,
            StateStableCount = s.GetProperty("state_stable_count").GetInt32(),
            DuplicateSuppressMs = s.GetProperty("duplicate_suppress_ms").GetInt32(),
            // 旧 daemon 无此键：保持默认 true（与 daemon 侧默认一致）
            FilterCastDevices = !s.TryGetProperty("filter_cast_devices", out var fcd) || fcd.GetBoolean(),
            // MCP（v1.7.0）：旧 daemon 无这些键时用默认值
            McpEnabled = s.TryGetProperty("mcp_enabled", out var mcpE) && mcpE.GetBoolean(),
            McpPort = s.TryGetProperty("mcp_port", out var mcpP) ? mcpP.GetInt32() : 9377,
            McpToken = s.TryGetProperty("mcp_token", out var mcpT) ? (mcpT.GetString() ?? "") : "",
            NotificationsEnabled = s.TryGetProperty("notifications_enabled", out var ne) && ne.ValueKind == System.Text.Json.JsonValueKind.True,
            NotifyOnSuccess = !s.TryGetProperty("notify_on_success", out var ns) || ns.ValueKind != System.Text.Json.JsonValueKind.False,
            NotifyOnFailure = !s.TryGetProperty("notify_on_failure", out var nf) || nf.ValueKind != System.Text.Json.JsonValueKind.False,
        };
        if (s.TryGetProperty("hidden_device_types", out var hdt) &&
            hdt.ValueKind == System.Text.Json.JsonValueKind.Array)
        {
            foreach (var t in hdt.EnumerateArray())
            {
                var name = t.GetString();
                if (!string.IsNullOrEmpty(name)) st.HiddenDeviceTypes.Add(name);
            }
        }
        return st;
    }

    private static System.Text.Json.Nodes.JsonObject SettingsToJson(Settings s)
    {
        var json = new System.Text.Json.Nodes.JsonObject
        {
            ["start_with_windows"] = s.StartWithWindows,
            ["minimize_to_tray"] = s.MinimizeToTrayOnStart,
            ["close_to_tray"] = s.MinimizeToTrayOnClose,
            ["theme"] = s.Theme,
            ["language"] = s.Language,
            ["enable_logging"] = s.EnableLogging,
            ["log_level"] = s.LogLevel,
            ["log_retention_days"] = s.LogRetentionDays,
            ["log_max_file_size_kb"] = s.LogMaxFileSizeKb,
            ["log_directory"] = s.LogDirectory,
            ["usb_debounce_ms"] = s.UsbDebounceMs,
            ["bluetooth_debounce_ms"] = s.BluetoothDebounceMs,
            ["display_debounce_ms"] = s.DisplayDebounceMs,
            ["pnp_debounce_ms"] = s.PnpDebounceMs,
            ["network_debounce_ms"] = s.NetworkDebounceMs,
            ["state_stable_count"] = s.StateStableCount,
            ["duplicate_suppress_ms"] = s.DuplicateSuppressMs,
            ["filter_cast_devices"] = s.FilterCastDevices,
            ["mcp_enabled"] = s.McpEnabled,
            ["mcp_port"] = s.McpPort,
            ["mcp_token"] = s.McpToken,
            ["notifications_enabled"] = s.NotificationsEnabled,
            ["notify_on_success"] = s.NotifyOnSuccess,
            ["notify_on_failure"] = s.NotifyOnFailure,
        };
        var hdtArr = new System.Text.Json.Nodes.JsonArray();
        foreach (var t in s.HiddenDeviceTypes) hdtArr.Add(t);
        json["hidden_device_types"] = hdtArr;
        return json;
    }

    // ---------------------------------------------------------------- ILauncherService 实现

    /// <summary>
    /// 读取设备列表：优先返回本地快照，快照无效时才发一次 device.get_list。
    ///
    /// 这是「列表一直在全部刷新 + 界面无响应」的核心修复点：
    /// 原实现每次都同步发 IPC，而页面订阅的 StateChanged 由每一帧推送触发，
    /// 于是刷新频率 = 推送频率 × 页面数，全部阻塞在 UI 线程上。
    /// 现在快照由推送直接维护（daemon 的 device.* 推送已带完整设备 JSON），
    /// 读取变成纯内存操作，零阻塞。
    /// </summary>
    public IReadOnlyList<DeviceInfo> GetDevices()
    {
        if (_deviceSnapshotValid)
        {
            lock (_snapLock) return _deviceSnapshot.Values.ToList();
        }

        var resp = Request("device.get_list", Payload(o => { }));
        var list = new List<DeviceInfo>();
        foreach (var d in resp.GetProperty("payload").GetProperty("devices").EnumerateArray())
            list.Add(ParseDevice(d));

        lock (_snapLock)
        {
            _deviceSnapshot = list.ToDictionary(d => d.Identity.Id);
            _deviceSnapshotValid = true;
            _deviceSnapshotVersion++;
        }
        return list;
    }

    /// <summary>
    /// 推送到达时把该设备写入快照（增/改/状态变化），不发任何请求。
    /// 返回 true 表示快照有效且发生了实质变化（changed 为最新快照）。
    /// </summary>
    private bool UpsertDeviceSnapshot(System.Text.Json.JsonElement j, out DeviceInfo? changed)
    {
        changed = null;
        try
        {
            var d = ParseDevice(j);
            lock (_snapLock)
            {
                // 快照尚未初始化时不要只写一条：否则列表会变成「只有刚推送的那台设备」。
                // 交给下一次 GetDevices() 做完整拉取。
                if (!_deviceSnapshotValid) return false;
                // 去重：同一设备同状态重复推送不递增版本，避免无意义刷新。
                if (_deviceSnapshot.TryGetValue(d.Identity.Id, out var old) && SameDevice(old, d))
                    return false;
                _deviceSnapshot[d.Identity.Id] = d;
                _deviceSnapshotVersion++;
                changed = d;
            }
            return true;
        }
        catch
        {
            return false;   // 单帧解析失败不应影响后续推送
        }
    }

    /// <summary>判断两次设备快照是否实质相同（忽略心跳时间与稳定计数）。</summary>
    private static bool SameDevice(DeviceInfo a, DeviceInfo b)
    {
        if (a.State != b.State || a.Ignored != b.Ignored) return false;
        if (a.Identity.Id != b.Identity.Id || a.Identity.PhysicalId != b.Identity.PhysicalId ||
            a.Identity.InstanceId != b.Identity.InstanceId || a.Identity.HardwareId != b.Identity.HardwareId ||
            a.Identity.InterfacePath != b.Identity.InterfacePath || a.Identity.FriendlyName != b.Identity.FriendlyName ||
            a.Identity.Serial != b.Identity.Serial || a.Identity.Vid != b.Identity.Vid ||
            a.Identity.Pid != b.Identity.Pid || a.Identity.Type != b.Identity.Type ||
            a.Identity.Description != b.Identity.Description)
            return false;
        if (a.Attributes.Count != b.Attributes.Count) return false;
        foreach (var kv in a.Attributes)
        {
            if (!b.Attributes.TryGetValue(kv.Key, out var v) || v != kv.Value) return false;
        }
        return true;
    }

    public IReadOnlyList<RuleConfig> GetRules()
    {
        // 规则读取短缓存：页面刷新与 state_changed 推送都会读规则，
        // 规则结构只在保存/删除/导入/重连时变，短窗口内复用上一次解析结果。
        var now = Environment.TickCount64;
        lock (_ruleCacheLock)
        {
            if (_ruleCache is not null && now - _ruleCacheAt < RuleCacheTtlMs)
                return _ruleCache;
        }

        var resp = Request("rule.get_list", Payload(o => { }));
        var list = new List<RuleConfig>();
        foreach (var r in resp.GetProperty("payload").GetProperty("rules").EnumerateArray())
            list.Add(ParseRule(r));
        lock (_ruleCacheLock)
        {
            _ruleCache = list;
            _ruleCacheAt = now;
        }
        return list;
    }

    private void InvalidateRuleCache()
    {
        lock (_ruleCacheLock) { _ruleCache = null; _ruleCacheAt = 0; }
    }

    public RuleStatus GetRuleStatus(string ruleId) =>
        _ruleStatus.TryGetValue(ruleId, out var s) ? s : RuleStatus.Waiting;

    public RuleConfig SaveRule(RuleConfig rule)
    {
        var isCreate = string.IsNullOrWhiteSpace(rule.Id);
        if (isCreate) rule.Id = "rule_" + Guid.NewGuid().ToString("N")[..8];
        var resp = Request(isCreate ? "rule.create" : "rule.update",
            Payload(o => o["rule"] = RuleToJson(rule)));
        // daemon 落库后的最终 Id（新规则可能被重编）
        var finalId = resp.GetProperty("payload").GetProperty("id").GetString();
        if (!string.IsNullOrEmpty(finalId)) rule.Id = finalId;
        _ruleStatus[rule.Id] = rule.Enabled ? RuleStatus.Waiting : RuleStatus.Disabled;
        InvalidateRuleCache();
        NotifyNow();
        return rule;
    }

    public void DeleteRule(string ruleId)
    {
        Request("rule.delete", Payload(o => o["id"] = ruleId));
        _ruleStatus.TryRemove(ruleId, out _);
        InvalidateRuleCache();
        NotifyNow();
    }

    public void TestRule(string ruleId)
    {
        // rule.test 在 daemon 侧同步跑完整条规则：若规则含「执行前向用户询问」的条目，
        // 会等确认框关闭（默认超时 60s）才返回。默认 5s 的 IPC 超时必然误报，
        // 这里按最坏情况给足等待时间。
        var resp = Request("rule.test", Payload(o => o["id"] = ruleId), 70000);
        _ruleStatus[ruleId] = (RuleStatus)resp.GetProperty("payload").GetProperty("status").GetInt32();
        InvalidateProcessState();   // 规则测试可能启动程序，运行状态缓存需刷新
        NotifyNow();
    }

    public int GetManagedProcessCount()
    {
        // 复用 application.get_list 的批量快照：同一次请求同时给出每个程序的
        // managed/running；缓存有效时直接计数，不再单独发一次 IPC。
        RefreshApplicationRunningStates(ProcStateTtlMs);
        lock (_procStateLock) return _managedCount;
    }

    /// <summary>
    /// 批量读取程序运行状态：一次 application.get_list 拿全部路径的 running，
    /// 结果缓存短 TTL（应用页在刷新后可同步查询，不再逐行做全进程枚举）。
    /// minRefreshIntervalMs &gt; 0 时该函数内直接比较缓存是否仍在有效期内，避免多页面
    /// 同时刷新（应用页 + 概览页计数）重复发请求。
    /// </summary>
    public void RefreshApplicationRunningStates(int minRefreshIntervalMs = 0)
    {
        if (minRefreshIntervalMs > 0)
        {
            lock (_procStateLock)
            {
                if (Environment.TickCount64 - _procStateAt < minRefreshIntervalMs) return;
            }
        }
        var resp = Request("application.get_list", Payload(o => { }));
        var map = new Dictionary<string, bool>(StringComparer.OrdinalIgnoreCase);
        int managed = 0;
        foreach (var a in resp.GetProperty("payload").GetProperty("applications").EnumerateArray())
        {
            var running = a.TryGetProperty("running", out var r) && r.GetBoolean();
            if (a.TryGetProperty("managed", out var m) && m.GetBoolean()) managed++;
            var path = a.TryGetProperty("path", out var p) ? p.GetString() ?? "" : "";
            if (path.Length == 0) continue;
            // 同一路径被多条规则引用时：任一条目在运行即算运行
            map[path] = map.TryGetValue(path, out var prev) ? (prev || running) : running;
        }
        lock (_procStateLock)
        {
            _procRunning = map;
            _managedCount = managed;
            _procStateAt = Environment.TickCount64;
        }
    }

    public bool IsApplicationRunningCached(string path)
    {
        // 纯内存读取：不阻塞、不发 IPC（由后台刷新调用 RefreshApplicationRunningStates）。
        // 即使缓存过期也返回最后一次已知结果，避免 UI 线程被同步 IPC 卡住。
        lock (_procStateLock)
        {
            return _procRunning.TryGetValue(path, out var running) && running;
        }
    }

    public IReadOnlyList<LogEntry> GetRecentLogs(int count)
    {
        // 日志读取带短缓存。
        //
        // 页面每次 StateChanged 都会调这里，而它原来是同步 IPC（log.get）。
        // 日志本身是「只增」的流，daemon 的 log.created 推送已经把新条目进了 _liveLogs，
        // 所以没必要每次都回源——只在缓存过期时才拉一次 daemon 的历史段。
        // 这样「一条推送 → 一次阻塞请求」被压成「几秒内最多一次」。
        var now = Environment.TickCount64;
        if (_logCache is not null && now - _logCacheAt < LogCacheTtlMs && _logCacheCount == count)
        {
            lock (_snapLock)
            {
                return MergedLogsLocked(count);
            }
        }

        var resp = Request("log.get", Payload(o => o["count"] = count));
        // daemon 返回旧→新；UI 语义是新→旧，反转后合并推送缓存
        var list = new List<LogEntry>();
        foreach (var l in resp.GetProperty("payload").GetProperty("logs").EnumerateArray())
            list.Add(ParseLogEntry(l));
        list.Reverse();

        lock (_snapLock)
        {
            _logCache = list;
            _logCacheAt = now;
            _logCacheCount = count;
            return MergedLogsLocked(count);
        }
    }

    /// <summary>
    /// 返回「推送新增（新→旧）+ 历史段」合并结果。调用方须持有 _snapLock。
    /// 稳态（推送版本与条数未变）直接复用缓存列表，不重建、不拷贝。
    /// </summary>
    private List<LogEntry> MergedLogsLocked(int count)
    {
        var version = _liveLogVersion;
        if (_logMerged is not null && _logMergedCount == count && _logMergedVersion == version)
            return _logMerged;

        var merged = new List<LogEntry>(_liveLogs);
        merged.Reverse();   // ConcurrentQueue 是旧→新，UI 需要新→旧
        merged.AddRange(_logCache!);
        _logMerged = merged;
        _logMergedCount = count;
        _logMergedVersion = version;
        return merged;
    }

    /// <summary>
    /// 读取结构化执行历史（history.get，只读查询）。
    /// 与 GetRecentLogs 不同：执行历史没有 daemon 主动推送，UI 每次进入页签
    /// 或切换过滤时主动拉一次即可，不做缓存合并。
    /// </summary>
    public IReadOnlyList<ExecutionHistoryEntry> GetExecutionHistory(int count)
    {
        var resp = Request("history.get", Payload(o => o["count"] = count));
        var list = new List<ExecutionHistoryEntry>();
        foreach (var r in resp.GetProperty("payload").GetProperty("records").EnumerateArray())
        {
            list.Add(new ExecutionHistoryEntry
            {
                Time = FromUnixMs(r.GetProperty("time_ms").GetDouble()),
                RuleId = r.GetProperty("rule_id").GetString() ?? "",
                RuleName = r.GetProperty("rule_name").GetString() ?? "",
                EventKind = r.GetProperty("event_kind").GetString() ?? "",
                Action = r.GetProperty("action").GetString() ?? "",
                Success = r.GetProperty("success").GetBoolean(),
                Detail = r.GetProperty("detail").GetString() ?? "",
            });
        }
        // daemon 返回旧→新；UI 与日志页语义一致（新→旧），反转展示
        list.Reverse();
        return list;
    }

    /// <summary>
    /// 读取设置：缓存优先。
    /// 日志页每次刷新都要读 LogRetentionDays，而原实现每次都发 settings.get ——
    /// 每来一条日志就多一次阻塞请求。设置只在用户保存时变，写后更新缓存即可。
    /// </summary>
    public Settings GetSettings() => GetSettings(forceRefresh: false);

    public Settings GetSettings(bool forceRefresh)
    {
        if (!forceRefresh && _settingsCache is not null) return _settingsCache;

        var resp = Request("settings.get", Payload(o => { }));
        var s = ParseSettings(resp.GetProperty("payload").GetProperty("settings"));
        _settingsCache = s;
        return s;
    }

    /// <summary>
    /// 请求 daemon 退出。saveConfig=false 时 daemon 不把内存配置写回 rules.json
    /// （卸载流程已清理配置，不能被退出流程重建）。daemon 未响应返回 false。
    /// </summary>
    public bool RequestQuit(bool saveConfig)
    {
        try
        {
            Request("system.quit", Payload(o => o["save_config"] = saveConfig), 3000);
            return true;
        }
        catch
        {
            return false;
        }
    }

    public void SaveSettings(Settings settings)
    {
        Request("settings.update", Payload(o => o["settings"] = SettingsToJson(settings)));
        // 不直接用 settings 覆盖缓存：以 daemon 回读的结果为准。
        // 若写盘被拒/夹取（如保留天数被下限修正），缓存必须反映真实值，
        // 否则界面显示的「已保存」与磁盘内容不一致。
        _settingsCache = null;
        LocalCapabilities.ApplyAutoStart(settings);   // 自启动注册表仍由 UI 侧维护（v1 协议未覆盖）
        NotifyNow();
    }

    public bool TestNotification()
    {
        var resp = Request("notification.test", Payload(o => { }));
        return resp.GetProperty("payload").TryGetProperty("ok", out var ok) &&
               ok.ValueKind == System.Text.Json.JsonValueKind.True;
    }

    public void SetMonitoringPaused(bool paused)
    {
        var resp = Request(paused ? "monitor.pause" : "monitor.resume", Payload(o => { }));
        MonitoringPaused = resp.GetProperty("payload").GetProperty("monitoring_paused").GetBoolean();
        NotifyNow();
    }

    // ---------------------------------------------------------------- Windows 服务控制

    private List<WinServiceInfo>? _serviceListCache;
    private DateTimeOffset _serviceListAt = DateTimeOffset.MinValue;

    /// <summary>
    /// 列举 Windows 服务（编辑器服务分页的选择数据源）。
    /// 服务集合极少变化，缓存 60 秒；控制动作后由编辑器主动失效。
    /// </summary>
    public IReadOnlyList<WinServiceInfo> GetServices(bool forceRefresh = false)
    {
        if (!forceRefresh && _serviceListCache is not null &&
            DateTimeOffset.UtcNow - _serviceListAt < TimeSpan.FromSeconds(60))
        {
            return _serviceListCache;
        }
        var resp = Request("service.get_list", Payload(o => { }));
        var list = new List<WinServiceInfo>();
        foreach (var s in resp.GetProperty("payload").GetProperty("services").EnumerateArray())
        {
            list.Add(new WinServiceInfo
            {
                Name = s.GetProperty("name").GetString() ?? "",
                DisplayName = s.GetProperty("display_name").GetString() ?? "",
                State = s.GetProperty("state").GetInt32(),
                StartType = s.GetProperty("start_type").GetInt32(),
            });
        }
        _serviceListCache = list;
        _serviceListAt = DateTimeOffset.UtcNow;
        return list;
    }

    public void InvalidateServiceList()
    {
        _serviceListCache = null;
    }

    /// <summary>单个服务启停；权限不足时 daemon 侧弹一次 UAC。阻塞时间可达数十秒，调用方须在后台线程执行。</summary>
    public ServiceControlResult ControlService(string name, bool start)
    {
        var resp = Request("service.control", Payload(o =>
        {
            o["name"] = name;
            o["action"] = start ? "start" : "stop";
        }), 70000);   // UAC 确认 + 服务停止等待，远超常规超时
        var p = resp.GetProperty("payload");
        return new ServiceControlResult
        {
            Ok = p.GetProperty("ok").GetBoolean(),
            Elevated = p.GetProperty("elevated").GetBoolean(),
            Detail = p.GetProperty("detail").GetString() ?? "",
        };
    }

    public async Task<bool> RescanDevicesAsync()
    {
        var resp = await System.Threading.Tasks.Task.Run(
            () => Request("device.rescan", Payload(o => { })));
        var ok = resp.GetProperty("payload").GetProperty("ok").GetBoolean();
        InvalidateDeviceSnapshot();
        InvalidateProcessState();
        RaiseDevicesReset();
        NotifyNow();
        return ok;
    }

    public void SetDeviceIgnored(string deviceId, bool ignored)
    {
        Request("device.set_ignored", Payload(o =>
        {
            o["device_id"] = deviceId;
            o["ignored"] = ignored;
        }));
        InvalidateDeviceSnapshot();
        RaiseDevicesReset();
        RequestNotify();
    }

    /// <summary>
    /// 读取别名/分组：同样走快照。
    /// 设备页的 RefreshMetas() 会被每次 StateChanged 调用，而它原来是同步 IPC
    /// （device.get_meta）—— 这是「无响应」的另一半：一次刷新打两条阻塞请求。
    /// 元数据只随用户编辑变化，写操作后主动失效快照即可，无需每次重拉。
    /// </summary>
    public IReadOnlyList<DeviceMeta> GetDeviceMetas()
    {
        if (_metaSnapshotValid)
        {
            lock (_snapLock) return _metaSnapshot.ToList();
        }

        var resp = Request("device.get_meta", Payload(o => { }));
        var list = new List<DeviceMeta>();
        foreach (var m in resp.GetProperty("payload").GetProperty("metas").EnumerateArray())
            list.Add(ParseDeviceMeta(m));

        lock (_snapLock)
        {
            _metaSnapshot = list;
            _metaSnapshotValid = true;
            _metaSnapshotVersion++;
        }
        return list;
    }

    /// <summary>元数据被修改后失效快照，下一次读取再拉全量。</summary>
    private void InvalidateMetaSnapshot()
    {
        lock (_snapLock) { _metaSnapshotValid = false; _metaSnapshotVersion++; }
    }

    /// <summary>程序运行状态在控制/启停后失效，下一次查询重新批量取数。</summary>
    private void InvalidateProcessState()
    {
        lock (_procStateLock) { _procStateAt = 0; }
    }

    /// <summary>设备集合发生结构性变化（重新扫描 / 忽略开关）时失效设备快照。</summary>
    private void InvalidateDeviceSnapshot()
    {
        lock (_snapLock) { _deviceSnapshotValid = false; _deviceSnapshotVersion++; }
    }

    /// <summary>配置整体变化（导入/还原）时全部失效，下次进入页面重新拉取。</summary>
    private void InvalidateAllSnapshots()
    {
        lock (_snapLock)
        {
            _deviceSnapshotValid = false;
            _metaSnapshotValid = false;
            _deviceSnapshotVersion++;
            _metaSnapshotVersion++;
        }
        _settingsCache = null;
        InvalidateRuleCache();
        lock (_procStateLock) { _procStateAt = 0; }
    }

    public string SetDeviceMeta(string deviceId, string alias, string group, bool remove = false)
    {
        try
        {
            Request("device.set_meta", Payload(o =>
            {
                o["device_id"] = deviceId;
                o["alias"] = alias;
                o["group"] = group;
                // 启动策略已迁到规则条件，不再通过 device_meta 读写
                o["remove"] = remove;
            }));
            InvalidateMetaSnapshot();
            InvalidateDeviceSnapshot();
            RaiseDevicesReset();
            NotifyNow();
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    public IReadOnlyList<DryRunRule> GetDryRun(RuleConfig? draft = null)
    {
        var resp = Request("rule.dry_run", Payload(o =>
        {
            if (draft is not null) o["rule"] = RuleToJson(draft);
        }));
        var list = new List<DryRunRule>();
        foreach (var r in resp.GetProperty("payload").GetProperty("rules").EnumerateArray())
            list.Add(ParseDryRunRule(r));
        return list;
    }

    public bool IsApplicationRunning(string path)
    {
        lock (_procStateLock)
        {
            if (Environment.TickCount64 - _procStateAt < ProcStateTtlMs)
                return _procRunning.TryGetValue(path, out var running) && running;
        }
        try
        {
            RefreshApplicationRunningStates();
            lock (_procStateLock)
            {
                return _procRunning.TryGetValue(path, out var running) && running;
            }
        }
        catch
        {
            return LocalCapabilities.IsApplicationRunning(path);
        }
    }

    public IReadOnlyList<StartupItemInfo> ScanStartupItems() => LocalCapabilities.ScanStartupItems();

    public string DisableStartupItem(StartupItemInfo item) => LocalCapabilities.DisableStartupItem(item);

    public string RestoreStartupItem(ApplicationConfig app) => LocalCapabilities.RestoreStartupItem(app);

    public string ExportConfigFile(string path)
    {
        try
        {
            Request("config.export", Payload(o => o["path"] = path));
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    public string ImportConfigFile(string path)
    {
        try
        {
            Request("config.import", Payload(o => o["path"] = path));
            InvalidateAllSnapshots();
            NotifyNow();
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    private static List<string> ParseStringList(System.Text.Json.JsonElement j)
    {
        var list = new List<string>();
        if (j.ValueKind == System.Text.Json.JsonValueKind.Array)
            foreach (var it in j.EnumerateArray()) list.Add(it.GetString() ?? "");
        return list;
    }

    public ConfigPreview GetConfigPreview(string path)
    {
        var p = Request("config.preview", Payload(o => o["path"] = path)).GetProperty("payload");
        if (!p.GetProperty("ok").GetBoolean())
            throw new InvalidOperationException(
                p.TryGetProperty("error", out var e) ? e.GetString() ?? "配置预览失败" : "配置预览失败");
        var j = p.GetProperty("preview");
        int GetInt(string key) => j.TryGetProperty(key, out var v) ? v.GetInt32() : 0;
        return new ConfigPreview
        {
            Version = GetInt("version"),
            CurrentRuleCount = GetInt("current_rule_count"),
            ImportedRuleCount = GetInt("imported_rule_count"),
            CurrentMetaCount = GetInt("current_meta_count"),
            ImportedMetaCount = GetInt("imported_meta_count"),
            AddedRules = GetInt("added_rules"),
            RemovedRules = GetInt("removed_rules"),
            ChangedRules = GetInt("changed_rules"),
            ChangedSettings = GetInt("changed_settings"),
            RuleChanges = j.TryGetProperty("rule_changes", out var rc) ? ParseStringList(rc) : new(),
            SettingChanges = j.TryGetProperty("setting_changes", out var sc) ? ParseStringList(sc) : new(),
            Warnings = j.TryGetProperty("warnings", out var w) ? ParseStringList(w) : new(),
        };
    }

    public ConfigValidation ValidateConfig(string? path = null)
    {
        var p = Request("config.validate", Payload(o =>
        {
            if (!string.IsNullOrEmpty(path)) o["path"] = path;
        })).GetProperty("payload");
        int GetInt(string key) => p.TryGetProperty(key, out var v) ? v.GetInt32() : 0;
        return new ConfigValidation
        {
            Valid = p.TryGetProperty("valid", out var v) && v.GetBoolean(),
            Version = GetInt("version"),
            RuleCount = GetInt("rule_count"),
            DeviceMetaCount = GetInt("device_meta_count"),
            Errors = p.TryGetProperty("errors", out var errs) ? ParseStringList(errs) : new(),
            Warnings = p.TryGetProperty("warnings", out var warns) ? ParseStringList(warns) : new(),
        };
    }

    public IReadOnlyList<DryRunRule> GetRuleDiagnostics(string? ruleId = null)
    {
        var resp = Request("rule.diagnose", Payload(o =>
        {
            if (!string.IsNullOrEmpty(ruleId)) o["id"] = ruleId;
        }));
        var list = new List<DryRunRule>();
        foreach (var r in resp.GetProperty("payload").GetProperty("rules").EnumerateArray())
            list.Add(ParseDryRunRule(r));
        return list;
    }

    // ---------------------------------------------------------------- v3：日志 / 场景 / 单条规则导入导出

    public bool ClearLogs()
    {
        try
        {
            var resp = Request("log.clear", Payload(_ => { }));
            if (resp.GetProperty("payload").TryGetProperty("ok", out var ok) && ok.GetBoolean())
            {
                // daemon 已清空内存日志；本端缓存的推送条目与历史段同样作废，
                // 否则清空后界面会继续显示旧日志（直到 TTL 到期，甚至被推送条目永久残留）。
                while (_liveLogs.TryDequeue(out _)) { }
                _liveLogVersion++;
                lock (_snapLock)
                {
                    _logCache = null;
                    _logCacheAt = 0;
                    _logMerged = null;
                    _logMergedCount = -1;
                    _logMergedVersion = -1;
                }
                NotifyNow();
                return true;
            }
            return false;
        }
        catch
        {
            return false;
        }
    }

    private static SceneConfig ParseScene(System.Text.Json.JsonElement j)
    {
        var s = new SceneConfig
        {
            Id = j.TryGetProperty("id", out var id) ? id.GetString() ?? "" : "",
            Name = j.TryGetProperty("name", out var nm) ? nm.GetString() ?? "" : "",
        };
        if (j.TryGetProperty("rule_ids", out var ids) && ids.ValueKind == System.Text.Json.JsonValueKind.Array)
            foreach (var it in ids.EnumerateArray())
            {
                var rid = it.GetString();
                if (!string.IsNullOrEmpty(rid)) s.RuleIds.Add(rid);
            }
        return s;
    }

    public IReadOnlyList<SceneConfig> GetScenes()
    {
        var p = Request("scene.get_list", Payload(_ => { })).GetProperty("payload");
        var list = new List<SceneConfig>();
        if (p.TryGetProperty("scenes", out var arr) && arr.ValueKind == System.Text.Json.JsonValueKind.Array)
            foreach (var s in arr.EnumerateArray())
                list.Add(ParseScene(s));
        return list;
    }

    public (SceneConfig? Scene, string Error) SaveScene(SceneConfig scene, bool isNew)
    {
        try
        {
            var payload = Payload(o =>
            {
                var sj = new System.Text.Json.Nodes.JsonObject
                {
                    ["name"] = scene.Name,
                };
                if (!isNew && !string.IsNullOrEmpty(scene.Id)) sj["id"] = scene.Id;
                var ids = new System.Text.Json.Nodes.JsonArray();
                foreach (var rid in scene.RuleIds) ids.Add(rid);
                sj["rule_ids"] = ids;
                o["scene"] = sj;
            });
            var p = Request("scene.save", payload).GetProperty("payload");
            var sc = p.TryGetProperty("scene", out var sjOut) ? ParseScene(sjOut) : null;
            // 场景清单变化的刷新由 daemon 的 scenes.changed 广播统一触发（其它界面也会收到），
            // 本端页面另有自己的 ReloadScenes 即时刷新，这里不再重复触发。
            NotifyNow();
            return (sc, "");
        }
        catch (Exception ex)
        {
            return (null, ex.Message);
        }
    }

    public string DeleteScene(string sceneId)
    {
        try
        {
            Request("scene.delete", Payload(o => o["id"] = sceneId));
            NotifyNow();
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    public string ApplyScene(string sceneId)
    {
        try
        {
            Request("scene.apply", Payload(o => o["id"] = sceneId));
            // 场景切换会批量改变规则的启用状态：失效规则缓存并立即通知刷新
            InvalidateRuleCache();
            NotifyNow();
            return "";
        }
        catch (Exception ex)
        {
            return ex.Message;
        }
    }

    public (string? Json, string Error) ExportRuleJson(string ruleId)
    {
        try
        {
            var p = Request("rule.export", Payload(o => o["id"] = ruleId)).GetProperty("payload");
            if (!p.TryGetProperty("rule", out var rule) ||
                rule.ValueKind != System.Text.Json.JsonValueKind.Object)
                return (null, "规则导出失败");
            // 导出为带缩进的独立 JSON，便于阅读与手工编辑
            return (System.Text.Json.JsonSerializer.Serialize(rule), "");
        }
        catch (Exception ex)
        {
            return (null, ex.Message);
        }
    }

    public (RuleConfig? Rule, string Error) ImportRuleJson(string json)
    {
        try
        {
            using var doc = System.Text.Json.JsonDocument.Parse(json);
            var root = doc.RootElement;
            // 兼容导出文件直接是规则对象，或包一层 { "rule": {...} }
            var ruleEl = root.ValueKind == System.Text.Json.JsonValueKind.Object &&
                         root.TryGetProperty("rule", out var wrapped) &&
                         wrapped.ValueKind == System.Text.Json.JsonValueKind.Object
                ? wrapped : root;
            if (ruleEl.ValueKind != System.Text.Json.JsonValueKind.Object)
                return (null, "规则文件格式不正确");
            var node = System.Text.Json.Nodes.JsonNode.Parse(ruleEl.GetRawText());
            var payload = Payload(o => o["rule"] = node);
            var p = Request("rule.import", payload).GetProperty("payload");
            RuleConfig? parsed = null;
            if (p.TryGetProperty("rule", out var rOut) && rOut.ValueKind == System.Text.Json.JsonValueKind.Object)
            {
                parsed = ParseRule(rOut);
                _ruleStatus[parsed.Id] = (RuleStatus)(
                    rOut.TryGetProperty("runtime", out var rt) ? rt.GetProperty("status").GetInt32() : 0);
            }
            InvalidateRuleCache();
            NotifyNow();
            return (parsed, "");
        }
        catch (Exception ex)
        {
            return (null, ex.Message);
        }
    }
}
