#pragma once
// 规则引擎：条件求值、状态机推进、延迟启动、断开策略、进程协调。
#include "Types.h"
#include "ProcessDetector.h"
#include <optional>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <thread>
#include <unordered_map>
#include <memory>
#include <functional>
#include <vector>
#include <future>
#include <map>
#include <set>

namespace hl {

class RuleStateMachine;

/// <summary>
/// 计算规则触发延迟：取规则级触发延迟与所有「启用」程序启动延迟的最大值。
/// 实现在 RuleStateMachine.cpp，便于纯逻辑单测独立链接（无需完整 daemon 依赖）。
/// </summary>
int ComputeTriggerDelayMs(const RuleConfig& rule);

class RuleEngine {
public:
    static RuleEngine& instance();

    // 用配置初始化规则引擎（重建状态机）
    void initialize(const Config& config);

    // 处理设备事件（来自 EventDispatcher）
    void onDeviceEvent(const DeviceEvent& e);

    // 重新求值所有规则（初始化同步 / 配置变更 / 手动触发）。
    // initial=true 为启动初轮：按每条规则条件上绑定的启动策略（startup_policy），
    // 把该规则设为「仅建立快照 / 当作刚插入」的已连接设备从本次求值中剔除
    // （视为尚未到达），避免它们凭「开机前就已连接」提前触发规则；
    // 「补触发一次」（默认）的设备照常参与求值 → 满足即补触发一次。
    void evaluateAll(bool initial = false);


    // 单条规则求值（手动测试）
    void evaluateRule(const std::wstring& ruleId, bool manual = false);

    // v3 事件源上下文：daemon 轮询采集到进程/窗口/当前时间快照后调用。
    // 与上次快照有实质变化（或配置里存在事件源条件）时才触发全量重求值，避免空转。
    void updateSourceContext(const SourceContext& src);

    // 当前事件源快照（只读副本，供试运行/诊断等只读请求复用同一份数据）
    SourceContext sourceContext() const;

    // v1.8.2.1 CPU 优化：最近一轮 updateSourceContext 是否出现「非时间性差异」
    // （进程集合 / 前台窗口 / 服务状态变化）。分钟翻转不算——分钟节奏固定，
    // 不应打断 daemon 侧事件源轮询的稳定态降频；进程/窗口突变才是恢复快轮询的信号。
    bool lastSourceDiffNonTime() const;

    // 设置/获取规则的启用状态
    void setRuleEnabled(const std::wstring& ruleId, bool enabled);

    // 暂停/恢复所有规则
    void setPaused(bool paused);

    // 查询规则状态
    RuleStatus statusOf(const std::wstring& ruleId) const;

    // UI 状态变化通知
    void setOnStateChanged(std::function<void(const std::wstring&, RuleStatus)> cb) { onStateChanged_ = cb; }

    void shutdown();

private:
    RuleEngine() = default;
    /// 兜底：若未走 shutdown()，joinable 的 std::thread 析构会直接 abort 进程。
    ~RuleEngine() { stopActionThread(); }
    RuleEngine(const RuleEngine&) = delete;
    RuleEngine& operator=(const RuleEngine&) = delete;

    struct RuleEntry {
        RuleConfig config;
        std::shared_ptr<RuleStateMachine> machine;
        bool needsMet = false;        // 当前条件是否满足（受 mu_ 保护）
        uint64_t delayToken = 0;      // 当前启动延迟 token（受 mu_ 保护）
        uint64_t disconnectToken = 0; // 断开重连宽限定时器 token（受 mu_ 保护）
        uint64_t rearmToken = 0;      // 条件持续满足期间周期重执行定时器 token（受 mu_ 保护）
        TimePoint lastTrigger{};      // 上次触发时刻，供冷却时间判断（受 mu_ 保护）
        uint64_t generation = 0;      // 创建时的配置代次，用于废弃过期延迟任务
    };
    using RulePtr = std::shared_ptr<RuleEntry>;

    bool evaluateConditions(const RuleConfig& rule) const;
    bool evaluateConditions(const RuleConfig& rule,
                            const std::vector<DeviceInfo>& devices,
                            const std::vector<DeviceMeta>& metas,
                            const SourceContext& src) const;
    // 求值公共实现：initial=启动初轮（按每条规则条件上的启动策略逐规则剔除
    // 「仅建立快照 / 当作刚插入」的设备）；onlyReplayDevice 非空时只对「该设备
    // 在条件里设为 Normal（当作刚插入）」的规则求值（启动重放事件的过滤）。
    void evaluateFiltered(bool initial, const std::wstring* onlyReplayDevice = nullptr);
    void applyMatched(const RulePtr& entry);
    void applyUnmatched(const RulePtr& entry);
    void recordTrigger(const RulePtr& entry);
    void executeApplications(const RulePtr& entry, bool manual, uint64_t gen = 0);
    // 启动单个程序条目（executeApplications 与动作链 RunApplication 共用）。
    // procIdxCache 为可选的共享进程快照缓存；启动新进程后会被清空。
    // gen 为配置代次：waitForProcess 等待期间每次分片校验，热重载后作废等待。
    void launchApplication(const RulePtr& entry, const ApplicationConfig& app,
                           std::optional<ProcessIndex>* procIdxCache = nullptr, uint64_t gen = 0);
    void executeServiceActions(const RulePtr& entry, bool onConnect);
    void applyDisconnectPolicy(const RulePtr& entry);
    // R5 第一步：规则断开时按快照恢复它拥有且未被用户手动改过的音频资源
    void restoreAudioSnapshots(const RulePtr& entry);
    // v6：条件持续满足期间的周期重执行（rearmIntervalMs>0 时）：
    // 规则进入 Active 后安排定时器；到期若条件仍满足（needsMet 仍 true）则
    // 清 needsMet 并触发一次重新求值，从而再次走完整匹配/执行链路。
    // 条件失效（applyUnmatched）或重建时会取消该定时器。
    void scheduleRearm(const RulePtr& entry, uint64_t gen);
    // 统一执行链：启动链与停止链按 stage 并行/串行调度程序、服务、动作与流程控制。
    // ancestors 为本次触发链的祖先规则 Id（防 A→B→A 循环；深度上限 8）。
    void executeChain(const RulePtr& entry, ChainPhase phase, uint64_t gen,
                      std::vector<std::wstring> ancestors = {});
    // 执行链中的单个动作步骤；返回 false 表示取消或配置热重载，剩余步骤作废。
    bool runActionStep(const RulePtr& entry, const ActionStep& step, uint64_t gen,
                       const std::vector<std::wstring>& ancestors,
                       std::optional<ProcessIndex>* procIdx = nullptr);
    // 规则联动入口：按 manual 语义执行目标规则，并把祖先链传给它的动作链。
    void triggerRuleFromChain(const std::wstring& ruleId, std::vector<std::wstring> ancestors);

    // 规则动作执行线程：启动程序 / 服务控制 / 断开策略都可能阻塞在
    // 「执行前询问」确认框上（最长 60s）。Debouncer 只有一个工作线程，
    // 若在其中同步等待确认，期间所有设备防抖与规则触发全部停摆。
    // 因此状态机迁移仍在调用线程同步完成（保证去重与重入语义不变），
    // 副作用动作统一按决定顺序投递到这个单线程队列执行。
    using RuleAction = std::function<void()>;
    bool enqueueAction(uint64_t gen, RuleAction work);
    void actionLoop();
    void ensureActionThread();
    void stopActionThread();
    /// 惰性创建手动重置事件；daemon 退出时置位，令正在等待的确认框立即返回。
    HANDLE actionCancelEvent();

    mutable std::mutex mu_;
    std::unordered_map<std::wstring, RulePtr> rules_;
    Config config_;
    uint64_t generation_ = 0;         // 每次 initialize 递增
    uint64_t actionSeq_ = 0;          // 动作链执行序号（仅动作线程访问）
    bool paused_ = false;
    // 第 6 轮 A：是否存在启用的「事件源条件」（配置变更时重算，避免每秒遍历条件树）
    bool hasSourceRules_ = false;
    // v1.8.2.1：最近一轮快照是否有非时间性差异（受 mu_ 保护）
    bool lastSourceDiffNonTime_ = false;
    static constexpr size_t kMaxChainDepth = 8;   // 规则联动最大深度
    SourceContext source_;            // v3 事件源最新快照（受 mu_ 保护）
    std::function<void(const std::wstring&, RuleStatus)> onStateChanged_;

    std::mutex actionMu_;
    std::condition_variable actionCv_;
    std::deque<std::pair<uint64_t, RuleAction>> actionQueue_;
    std::thread actionThread_;
    bool actionStopping_ = false;
    HANDLE cancelEvent_ = nullptr;
};

} // namespace hl
