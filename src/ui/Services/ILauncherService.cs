using PlugOrbit.Models;

namespace PlugOrbit.Services;

/// <summary>
/// UI 层数据服务。所有页面只通过此接口取数，不直接关心数据来源——
/// 当前实现为演示数据源（DemoLauncherService），daemon 拆分完成后由
/// IpcLauncherService（命名管道 JSON，对齐 core/ipc/IpcProtocol.h v1）替换。
/// </summary>
public interface ILauncherService
{
    /// <summary>daemon 是否可达（演示源恒为 true）。</summary>
    bool DaemonConnected { get; }

    /// <summary>监控是否处于暂停状态（总览卡片展示用）。</summary>
    bool MonitoringPaused { get; }

    /// <summary>设备 / 规则 / 进程 / 日志任一发生变化时触发，页面自行拉取刷新。</summary>
    event Action? StateChanged;

    /// <summary>
    /// 单条设备快照变化（新增 / 更新 / 连接状态切换），携带该设备的最新完整信息。
    /// 订阅方（设备页）据此原位更新单行，不必因整表状态变化而全量重建。
    /// </summary>
    event Action<DeviceInfo>? DeviceChanged;

    /// <summary>设备集合需要全量重读（重新扫描 / 重连同步 / 忽略或元数据变化导致快照失效）。</summary>
    event Action? DevicesReset;

    /// <summary>场景清单发生变化（daemon 推送 scenes.changed 或本地增删改场景），规则页据此重载场景下拉。</summary>
    event Action? ScenesChanged;

    /// <summary>
    /// 后台 daemon 主动退出（托盘「退出程序」/ 系统关机）。
    /// UI 收到后应保存收尾并退出，且不得再拉起 daemon。
    /// </summary>
    event Action? DaemonExiting;

    IReadOnlyList<DeviceInfo> GetDevices();

    IReadOnlyList<RuleConfig> GetRules();

    /// <summary>规则的实时状态（引擎视角，对应 C++ StateManager）。</summary>
    RuleStatus GetRuleStatus(string ruleId);

    /// <summary>新增或更新规则（按 Id 匹配；新增时 Id 为空则自动生成）。</summary>
    /// <returns>落库后的规则（含最终 Id）。</returns>
    RuleConfig SaveRule(RuleConfig rule);

    void DeleteRule(string ruleId);

    /// <summary>手动触发一次规则求值（「测试」按钮），结果通过 StateChanged 广播。</summary>
    void TestRule(string ruleId);

    /// <summary>扫描 Windows 启动项（注册表 Run 键 + 启动文件夹），供规则编辑器导入。</summary>
    IReadOnlyList<StartupItemInfo> ScanStartupItems();

    /// <summary>禁用一条 Windows 启动项（写 StartupApproved 标记，保持原名称与内容不变，可由 RestoreStartupItem 还原）。</summary>
    /// <returns>禁用结果描述（成功为空串，失败为错误信息）。</returns>
    string DisableStartupItem(StartupItemInfo item);

    /// <summary>恢复一条从 Windows 启动项导入的程序（清除 StartupApproved 禁用标记）。</summary>
    /// <returns>恢复结果描述（成功为空串，失败为错误信息）。</returns>
    string RestoreStartupItem(ApplicationConfig app);

    /// <summary>受管（由规则拉起且仍在运行）的进程数。</summary>
    int GetManagedProcessCount();

    /// <summary>
    /// 批量查询各程序路径是否正在运行（应用页运行状态展示）。
    /// 默认实现逐个调用 <see cref="IsApplicationRunning"/>；IPC 源可覆盖为一次批量取数。
    /// </summary>
    bool IsApplicationRunningCached(string path);

    /// <summary>批量刷新程序运行状态快照（默认实现空操作，IPC 源按短 TTL 发一次 application.get_list）。</summary>
    void RefreshApplicationRunningStates(int minRefreshIntervalMs = 0) { }

    /// <summary>最近的日志，按时间倒序。count <= 0 表示全部。</summary>
    IReadOnlyList<LogEntry> GetRecentLogs(int count);

    /// <summary>结构化执行历史（history.get），按时间倒序。count 上限为 daemon 内存环形容量（500）。</summary>
    IReadOnlyList<ExecutionHistoryEntry> GetExecutionHistory(int count);

    Settings GetSettings();

    void SaveSettings(Settings settings);

    /// <summary>发送一条测试 Windows 通知（对应 notification.test，绕过总开关）。</summary>
    bool TestNotification();

    /// <summary>暂停或恢复 daemon 的硬件监控与规则求值（对应托盘「暂停监控」）。</summary>
    void SetMonitoringPaused(bool paused);

    // ---------------------------------------------------------------- Windows 服务控制

    /// <summary>列举 Win32 服务（编辑器服务分页的选择数据源）。结果缓存 60 秒。</summary>
    IReadOnlyList<WinServiceInfo> GetServices(bool forceRefresh = false);

    /// <summary>清除服务列表缓存（用户点「刷新服务列表」时调用）。</summary>
    void InvalidateServiceList();

    /// <summary>
    /// 单个服务启停。权限不足时 daemon 侧弹一次 UAC；可能阻塞数十秒，
    /// 调用方必须在后台线程执行（Task.Run）。
    /// </summary>
    ServiceControlResult ControlService(string name, bool start);

    /// <summary>手动触发一次设备扫描，返回是否成功发起。</summary>
    Task<bool> RescanDevicesAsync();

    /// <summary>设置/取消设备的忽略标记。</summary>
    void SetDeviceIgnored(string deviceId, bool ignored);

    /// <summary>读取设备别名/分组元数据。</summary>
    IReadOnlyList<DeviceMeta> GetDeviceMetas();

    /// <summary>设置或清除设备别名/分组；remove=true 时删除该条元数据。
    /// 启动策略不保存在设备元数据里：它随自动化规则的条件保存（ConditionNode.StartupPolicy）。</summary>
    /// <returns>成功为空串，失败为错误信息。</returns>
    string SetDeviceMeta(string deviceId, string alias, string group, bool remove = false);

    /// <summary>
    /// 试运行：只读求值，不启动/关闭程序。draft 非空时只求值该草稿规则。
    /// </summary>
    IReadOnlyList<DryRunRule> GetDryRun(RuleConfig? draft = null);

    /// <summary>程序路径当前是否有进程在运行（应用页运行状态展示）。</summary>
    bool IsApplicationRunning(string path);

    /// <summary>导出当前完整配置（规则 + 设置 + 设备元数据）到 JSON 文件；成功返回空串。</summary>
    string ExportConfigFile(string path);

    /// <summary>从指定 JSON 文件导入完整配置（用于备份还原）；成功返回空串。</summary>
    string ImportConfigFile(string path);

    /// <summary>只读预览导入文件与当前配置的差异（不修改任何配置）。</summary>
    ConfigPreview GetConfigPreview(string path);

    /// <summary>只读校验配置文件（path 为空时校验当前配置文件）。</summary>
    ConfigValidation ValidateConfig(string? path = null);

    /// <summary>规则诊断：只读求值 + 运行状态 + 最近触发/失败原因；ruleId 为空时诊断全部规则。</summary>
    IReadOnlyList<DryRunRule> GetRuleDiagnostics(string? ruleId = null);

    // ---------------------------------------------------------------- v3：场景 / 日志 / 单条规则导入导出

    /// <summary>清空日志历史（log.clear）。返回是否成功。</summary>
    bool ClearLogs();

    /// <summary>读取场景列表（scene.get_list）。</summary>
    IReadOnlyList<SceneConfig> GetScenes();

    /// <summary>新建或更新场景（scene.save）；返回落库后的场景，失败返回 null 并给出错误。</summary>
    (SceneConfig? Scene, string Error) SaveScene(SceneConfig scene, bool isNew);

    /// <summary>删除场景（scene.delete）；成功返回空串。</summary>
    string DeleteScene(string sceneId);

    /// <summary>应用场景（scene.apply）：场景内规则启用、其余禁用，并全量重求值；成功返回空串。</summary>
    string ApplyScene(string sceneId);

    /// <summary>导出单条规则为 JSON 文本（rule.export）；失败返回 null 并给出错误。</summary>
    (string? Json, string Error) ExportRuleJson(string ruleId);

    /// <summary>导入单条规则 JSON（rule.import）；返回导入后的规则与错误信息。</summary>
    (RuleConfig? Rule, string Error) ImportRuleJson(string json);
}
