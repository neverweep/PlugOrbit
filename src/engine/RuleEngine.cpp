#include "RuleEngine.h"
#include "ConditionEval.h"
#include "RuleStateMachine.h"
#include "DeviceRegistry.h"
#include "ConfigManager.h"
#include "NotificationPolicy.h"
#include "RunResultAggregator.h"
#include "WindowsNotifier.h"
#include "ModelJson.h"
#include "StateManager.h"
#include "ExecutionHistory.h"
#include "Debouncer.h"
#include "Logger.h"
#include "ProcessDetector.h"
#include "ProcessLauncher.h"
#include "ProcessTerminator.h"
#include "ProcessManager.h"
#include "ProcessCoordinator.h"
#include "CommandRunner.h"
#include "AudioControl.h"
#include <unordered_set>
#include "ResourceSnapshot.h"   // RunCommand 执行内核：System32 cmd + 等待/退出码/超时/取消
#include "ServiceManager.h"
#include "FileAction.h"
#include "UserPrompt.h"   // 「执行前询问」：确认框经独立 Prompt.exe 弹出
#include "Utils.h"
#include <algorithm>
#include <chrono>
#include <optional>

namespace hl {

namespace {

/// <summary>
/// 事件源时间的判定粒度：分钟序号 = 星期*1440 + 时*60 + 分（周一=0）。
/// Schedule 条件按分钟匹配，星期跨天时序号也会变化，无需单独处理跨午夜。
/// </summary>
int SourceMinuteOf(std::time_t t) {
    if (t == 0) t = std::time(nullptr);
    std::tm lt{};
    localtime_s(&lt, &t);
    return ((lt.tm_wday + 6) % 7) * 1440 + lt.tm_hour * 60 + lt.tm_min;
}

} // namespace

RuleEngine& RuleEngine::instance() {
    static RuleEngine inst;
    return inst;
}

void RuleEngine::initialize(const Config& config) {
    // 动作结果观察者：把每次 setResult 汇入按规则分组的结果聚合器（审计 1.11）。
    // 在锁外设置，避免与正在执行的 setResult 回调互相等待。
    StateManager::instance().setResultObserver(
        [](const std::wstring& ruleId, bool success, const std::wstring&, const std::wstring&) {
            RunResultAggregator::instance().record(ruleId, success);
        });
    std::lock_guard<std::mutex> lk(mu_);
    // 设置（日志等级/防抖等）或设备元数据变化也会触发 config.onChanged，
    // 此时规则内容没变：若照旧重建状态机并递增代次，会把正在等待/延迟/已激活的
    // 规则全部打回 Waiting，下一次 evaluateAll 会重复执行所有已满足的规则。
    // 因此仅在规则集合真正变化时才重建；否则保留运行状态，由调用方按需差分求值。
    const bool rulesUnchanged =
        config_.rules.size() == config.rules.size() &&
        std::equal(config_.rules.begin(), config_.rules.end(), config.rules.begin(),
                   [](const RuleConfig& a, const RuleConfig& b) {
                       return modeljson::ruleToJson(a).dump() ==
                              modeljson::ruleToJson(b).dump();
                   });
    config_ = config;
    // 第 6 轮 A：缓存「是否存在启用的事件源条件」。
    // updateSourceContext 每秒调用一次，原本每次都遍历全部规则的条件树
    // （含 std::function 递归分配）；这里在配置变更时算一次即可。
    {
        bool any = false;
        auto hasSrc = [](const ConditionGroup& g) {
            std::function<bool(const ConditionGroup&)> walk = [&](const ConditionGroup& grp) {
                for (const auto& n : grp.children) {
                    if (!n.enabled) continue;
                    if (n.isGroup) { if (walk(n.group)) return true; }
                    else if (IsSourceLeaf(n)) return true;
                }
                return false;
            };
            return walk(g);
        };
        for (const auto& r : config.rules) {
            if (!r.enabled) continue;
            if (hasSrc(r.conditions) || hasSrc(r.exclusions)) { any = true; break; }
        }
        hasSourceRules_ = any;
    }
    if (rulesUnchanged && !rules_.empty()) return;
    rules_.clear();
    ++generation_;                    // 代次递增：所有旧的延迟任务回调会因代次不符而作废
    const uint64_t gen = generation_;
    for (const auto& r : config.rules) {
        auto entry = std::make_shared<RuleEntry>();
        entry->config = r;
        entry->generation = gen;
        entry->machine = std::make_shared<RuleStateMachine>(r.id);
        // 先设置初始状态再安装回调：disable() 会触发状态变更回调，
        // 若此时还持有 mu_ 且回调需要再次加锁，会造成自死锁。
        if (!r.enabled) entry->machine->disable();
        entry->machine->setOnChanged([this, id = r.id](RuleStatus, RuleStatus to) {
            StateManager::instance().setStatus(id, to);
            std::function<void(const std::wstring&, RuleStatus)> cb;
            {
                std::lock_guard<std::mutex> lk2(mu_);
                cb = onStateChanged_;
            }
            if (cb) cb(id, to);
        });
        rules_[r.id] = std::move(entry);
    }
    ProcessCoordinator::instance().clear();
    // 协调器状态被清空后，需要把"当前条件已满足"的规则需求重新声明回去。
    // 否则配置热重载之后，任何一次断开都会误判为"没有规则需要该程序"，
    // 把仍处于活动状态规则的程序提前关闭。
    const auto initDevices = DeviceRegistry::instance().list();
    const auto initMetas = ConfigManager::instance().deviceMetasSnapshot();
    for (auto& kv : rules_) {
        if (!kv.second->config.enabled) continue;
        if (!evaluateConditions(kv.second->config, initDevices, initMetas, source_)) continue;
        for (const auto& app : kv.second->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().declareNeed(kv.second->config.id, app.path);
    }
}

bool RuleEngine::evaluateConditions(const RuleConfig& rule) const {
    // 单条求值入口：内部取一次快照（evaluateAll 走下面的批量重载，
    // 整轮只取一次设备列表与元数据快照，避免每条规则重复深拷贝）。
    const auto devices = DeviceRegistry::instance().list();
    const auto metas = ConfigManager::instance().deviceMetasSnapshot();
    SourceContext src;
    {
        std::lock_guard<std::mutex> lk(mu_);
        src = source_;   // v1.8.3：shared_ptr 快照，零深拷贝
    }
    return EvaluateRuleConditions(rule, devices, metas, src);
}

bool RuleEngine::evaluateConditions(const RuleConfig& rule,
                                    const std::vector<DeviceInfo>& devices,
                                    const std::vector<DeviceMeta>& metas,
                                    const SourceContext& src) const {
    // 与试运行共用同一求值器：设备 Id、分组、属性匹配（类别/名称/卷标/SSID 等）
    // 语义完全一致，避免"实际触发用一套规则、试运行显示另一套"的漂移。
    // 规则语义：Include 组满足 且 Exclude 组（默认 OR）不命中。
    // v3：事件源条件（进程/窗口/定时）由 src 提供上下文。
    return EvaluateRuleConditions(rule, devices, metas, src);
}

void RuleEngine::onDeviceEvent(const DeviceEvent& e) {
    // 设备状态已在 DeviceRegistry 更新；重新求值所有受影响规则。
    // 为避免漏判组合条件，此处对所有规则重算（规则数量有限，开销可忽略）。
    // 启动阶段为 Normal 策略设备合成的到达事件（synthetic）只对「把该设备设为
    // 当作刚插入」的规则求值，避免波及其它规则的仅建快照语义。
    if (e.synthetic) {
        evaluateFiltered(false, &e.deviceId);
    } else {
        evaluateAll(false);
    }
}

/// <summary>
/// v3 事件源上下文更新：daemon 轮询采集的进程/窗口/时间快照写入引擎。
///
/// 只有「上次快照与本次有实质差异」（进程集合 / 前台窗口 / 星期与分钟变化）
/// 才触发全量重求值：daemon 每秒轮询一次，若每次都 evaluateAll，规则的状态机
/// 与动作队列会被无意义的重复评估淹没。定时条件以「分钟」为粒度，分钟数变化
/// 必然出现在差异里，因此整分时刻的触发不会漏掉。
/// </summary>
void RuleEngine::updateSourceContext(const SourceContext& src) {
    bool changed = false;
    bool minuteChanged = false;
    bool hasSourceRules = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // 比较函数：进程/窗口集合逐项对比（顺序不敏感，按名字/路径/标题/类名排序）
        auto sameProc = [](const std::vector<ProcessEntry>& a, const std::vector<ProcessEntry>& b) {
            if (a.size() != b.size()) return false;
            // 逐项比对（daemon 采集顺序稳定：按快照遍历顺序，不做排序以免丢信息）
            for (size_t i = 0; i < a.size(); ++i) {
                if (a[i].name != b[i].name || a[i].path != b[i].path) return false;
            }
            return true;
        };
        auto sameWin = [](const std::vector<WindowEntry>& a, const std::vector<WindowEntry>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i) {
                if (a[i].title != b[i].title || a[i].className != b[i].className) return false;
            }
            return true;
        };
        auto sameSvc = [](const ServiceState& a, const ServiceState& b) {
            if (a.running.size() != b.running.size()) return false;
            for (size_t i = 0; i < a.running.size(); ++i) {
                if (a.running[i].first != b.running[i].first ||
                    a.running[i].second != b.running[i].second) return false;
            }
            return true;
        };
        // v1.8.3 内存优化：shared_ptr 指针相等短路——采集侧节拍未到时复用同一份
        // 快照对象，指针相同即内容必然相同，跳过逐项比对（241 进程逐条 wstring
        // 比较每秒一次也是纯浪费）；指针不同才走逐项比较。
        const bool procSamePtr = source_.processes == src.processes;
        const bool winSamePtr = source_.windows == src.windows;
        const bool svcSamePtr = source_.services == src.services;
        const bool processChanged = !procSamePtr && !sameProc(source_.Processes(), src.Processes());
        const bool windowChanged = !winSamePtr && !sameWin(source_.Windows(), src.Windows());
        // 服务状态变化（第 5 轮续，审计 1.6）：服务启停是事件，必须触发重求值
        const bool serviceChanged = !svcSamePtr && !sameSvc(source_.Services(), src.Services());
        // 时间：只关心分钟与星期（Schedule 条件的判定粒度是分钟）
        const int oldMinute = SourceMinuteOf(source_.now);
        const int newMinute = SourceMinuteOf(src.now);
        minuteChanged = oldMinute != newMinute;
        source_ = src;   // shared_ptr 快照：只拷几个智能指针 + 标量，零深拷贝
        changed = processChanged || windowChanged || serviceChanged || minuteChanged;
        // 与 initialize() 的写入使用同一把锁，避免配置热重载与轮询并发时发生数据竞争。
        hasSourceRules = hasSourceRules_;
        // v1.8.2.1：记录非时间性差异，供 daemon 侧自适应轮询降频复位判断
        lastSourceDiffNonTime_ = processChanged || windowChanged || serviceChanged;
    }
    // 没有任何事件源条件时无需为源变化触发求值；但分钟变化仍可能影响时间窗策略，
    // 这里保守地只在「有事件源条件」或「进程/窗口变化」时求值（分钟由定时条件驱动）。
    if (!changed) return;
    // 没有事件源条件时，只有分钟变化才需要重求值（时间窗等时间相关策略）；
    // 否则进程/窗口变化的差异不可能改变任何规则的判定结果，直接跳过。
    // 第 6 轮 A：hasSourceRules_ 在 initialize() 时算好并缓存，
    // 不再每秒遍历全部规则的条件树（该遍历含 std::function 递归，每秒一次不划算）。
    if (!hasSourceRules && !minuteChanged) return;
    evaluateAll(false);
}

SourceContext RuleEngine::sourceContext() const {
    std::lock_guard<std::mutex> lk(mu_);
    return source_;
}

bool RuleEngine::lastSourceDiffNonTime() const {
    std::lock_guard<std::mutex> lk(mu_);
    return lastSourceDiffNonTime_;
}

void RuleEngine::evaluateAll(bool initial) {
    evaluateFiltered(initial, nullptr);
}

void RuleEngine::evaluateFiltered(bool initial, const std::wstring* onlyReplayDevice) {
    // 持有 shared_ptr 而非裸指针：配置热重载清空 rules_ 时，
    // 正在处理的条目不会被销毁，避免悬空指针。
    std::vector<RulePtr> toMatch;
    std::vector<RulePtr> toUnmatch;
    uint64_t gen;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (paused_) return;
        gen = generation_;
        // 整轮只取一次快照：设备列表与元数据在同一轮求值中保持一致，
        // 同时避免每条规则重复深拷贝整份配置。
        auto devices = DeviceRegistry::instance().list();
        const auto metas = ConfigManager::instance().deviceMetasSnapshot();
        // v1.8.3：shared_ptr 快照——拷贝 SourceContext 只拷几个智能指针，不再
        // 每次求值深拷贝 241×2 个 wstring 的进程列表。
        const SourceContext src = source_;

        // 启动初轮：按每条规则条件上的启动策略，逐规则剔除「仅建立快照 / 当作刚插入」
        // 的已连接设备（视为尚未到达）。同一台设备在不同规则可设不同策略，因此
        // 抑制是规则级的，而不是全局设备集合。
        // v1.8.3 性能优化：抑制集合改 unordered_set，过滤从 O(D^2) 降为 O(D)。
        auto suppressedForRule = [&](const RuleConfig& rule) {
            std::unordered_set<std::wstring> out;
            for (const auto& d : devices) {
                if (d.state != DeviceState::Connected) continue;
                const auto p = ResolveStartupPolicyForRule(rule, d.identity.id, metas);
                if (p == StartupDevicePolicy::Snapshot || p == StartupDevicePolicy::Normal) {
                    out.insert(d.identity.id);
                }
            }
            return out;
        };

        // 启动重放事件：只对「该设备在条件里设为 Normal」的规则求值；
        // 否则这次合成事件会误触发仅建快照（Snapshot）的规则。
        auto isReplayForRule = [&](const RuleConfig& rule) {
            if (!onlyReplayDevice) return true;
            return ResolveStartupPolicyForRule(rule, *onlyReplayDevice, metas) ==
                   StartupDevicePolicy::Normal;
        };

        // v1.8.3 性能优化：原实现每条规则都无条件深拷贝整份 devices（含每台设备的
        // 多个 wstring），且整段在 mu_ 锁内执行。现在仅 initial 且确实需要抑制时
        // 才构造过滤副本；常规求值直接共享 devices 常量引用，零拷贝。
        for (auto& kv : rules_) {
            RulePtr& e = kv.second;
            if (!e->config.enabled) continue;
            if (!isReplayForRule(e->config)) continue;
            std::vector<DeviceInfo> filtered;
            const std::vector<DeviceInfo>* evalDevices = &devices;
            if (initial) {
                const auto suppressed = suppressedForRule(e->config);
                if (!suppressed.empty()) {
                    filtered.reserve(devices.size());
                    for (const auto& d : devices) {
                        if (suppressed.find(d.identity.id) == suppressed.end())
                            filtered.push_back(d);
                    }
                    evalDevices = &filtered;
                }
            }
            bool met = evaluateConditions(e->config, *evalDevices, metas, src);
            if (met && !e->needsMet) toMatch.push_back(e);
            else if (!met && e->needsMet) toUnmatch.push_back(e);
            else if (initial && met) toMatch.push_back(e);
        }
    }
    // priority（规则优先级）：多条规则在同一轮求值中同时命中时，按「数值越小越先执行」
    // 依次 applyMatched。原先 rules_ 是 unordered_map，遍历顺序不确定，UI 提示的
    // 「priority 决定执行次序」实际未生效（R3）。这里对 toMatch/toUnmatch 稳定排序
    // （同 priority 保持收集顺序即 unordered_map 顺序，稳定排序不打乱既有相对行为）。
    // 注意：priority 只约束「同一轮命中的规则之间的串行投递顺序」——动作仍经
    // 动作线程单队列执行，跨轮的先来后到不受 priority 影响。
    std::stable_sort(toMatch.begin(), toMatch.end(),
        [](const RulePtr& a, const RulePtr& b) { return RulePriorityLess(a->config, b->config); });
    std::stable_sort(toUnmatch.begin(), toUnmatch.end(),
        [](const RulePtr& a, const RulePtr& b) { return RulePriorityLess(a->config, b->config); });

    // 注意：不能在持锁状态下调用 applyMatched/applyUnmatched，因为它们触发的
    // 状态机回调会再次获取 mu_。这里只在每次迭代前做一次短促的代次校验。
    auto stillCurrent = [this, gen]() {
        std::lock_guard<std::mutex> lk(mu_);
        return gen == generation_;
    };
    for (auto& e : toMatch) {
        if (!stillCurrent()) return;
        applyMatched(e);
    }
    for (auto& e : toUnmatch) {
        if (!stillCurrent()) return;
        applyUnmatched(e);
    }
}

HANDLE RuleEngine::actionCancelEvent() {
    if (!cancelEvent_) cancelEvent_ = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    return cancelEvent_;
}

void RuleEngine::ensureActionThread() {
    if (actionThread_.joinable()) return;
    actionStopping_ = false;
    actionThread_ = std::thread([this] { actionLoop(); });
}

bool RuleEngine::enqueueAction(uint64_t gen, RuleAction work) {
    std::lock_guard<std::mutex> lk(actionMu_);
    if (actionStopping_) return false;
    ensureActionThread();
    actionQueue_.emplace_back(gen, std::move(work));
    actionCv_.notify_one();
    return true;
}

void RuleEngine::actionLoop() {
    for (;;) {
        std::pair<uint64_t, RuleAction> job;
        {
            std::unique_lock<std::mutex> lk(actionMu_);
            actionCv_.wait(lk, [this] { return actionStopping_ || !actionQueue_.empty(); });
            if (actionQueue_.empty()) {
                if (actionStopping_) return;
                continue;
            }
            job = std::move(actionQueue_.front());
            actionQueue_.pop_front();
        }
        // 动作在锁外执行：可能弹确认框（最长 60s）或启动/结束进程。
        // 代次校验在真正执行前进行：配置热重载后，队列里排队的旧动作直接作废，
        // 避免对已被替换的规则继续启动程序或关闭服务。
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (job.first != generation_) continue;
        }
        if (job.second) {
            try { job.second(); } catch (...) { /* 动作异常不得中断执行线程 */ }
        }
    }
}

/// <summary>只有真正进入执行态才登记触发：延迟期内条件失效取消不计入次数 / 不开启冷却。</summary>
void RuleEngine::recordTrigger(const RulePtr& entry) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        entry->lastTrigger = Clock::now();
    }
    // R4：触发计数持久化在 StateManager（跨 daemon 重启保留，maxTriggers 不再因重启归零）。
    StateManager::instance().bumpTriggerCount(entry->config.id);
    const uint64_t count = StateManager::instance().triggerCount(entry->config.id);
    // 结构化执行历史：触发本身也成一条记录（动作结果另有 setResult 伴随记录）。
    ExecutionRecord rec;
    rec.time = Clock::now();
    rec.ruleId = entry->config.id;
    rec.ruleName = entry->config.name;
    rec.eventKind = L"rule.triggered";
    rec.action = L"Rule triggered";
    rec.success = true;
    rec.detail = L"Trigger count " + std::to_wstring(count);
    ExecutionHistory::instance().record(rec);
}

void RuleEngine::applyMatched(const RulePtr& entry) {
    // v5 规则级执行策略：必须在 tryBeginExecution 之前判定，
    // 否则状态机已从 Waiting 迁到 Matched 而无法回退。
    const auto& ex = entry->config.execution;
    const TimePoint now = Clock::now();
    std::wstring skipReason;
    uint64_t cancelDisconnectToken = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        entry->needsMet = true;
        if (entry->disconnectToken != 0) {
            cancelDisconnectToken = entry->disconnectToken;
            entry->disconnectToken = 0;
        }
        if (!InTimeWindow(ex, Clock::to_time_t(now))) {
            skipReason = L"Blocked by time window";
        } else if (ex.cooldownMs > 0 &&
                   entry->lastTrigger.time_since_epoch().count() != 0 &&
                   now - entry->lastTrigger < std::chrono::milliseconds(ex.cooldownMs)) {
            skipReason = L"Skipped by cooldown (" + std::to_wstring(ex.cooldownMs) + L" ms)";
        } else if (ex.maxTriggers > 0 &&
                   StateManager::instance().triggerCount(entry->config.id) >=
                       static_cast<uint64_t>(ex.maxTriggers)) {
            skipReason = L"Max trigger count reached (" + std::to_wstring(ex.maxTriggers) + L")";
        }
    }
    if (cancelDisconnectToken != 0) {
        Debouncer::instance().cancel(cancelDisconnectToken);
        HL_LOG(2, EventType::Info, L"", entry->config.id, L"Rule policy",
               L"Recovered within reconnect grace; disconnect action cancelled");
    }
    if (!skipReason.empty()) {
        HL_LOG(2, EventType::Info, L"", entry->config.id, L"Rule policy", skipReason);
        return;
    }

    RuleStateMachine& sm = *entry->machine;
    if (!sm.tryBeginExecution()) return; // 防止重复触发

    // 声明进程需求（供多规则协调）
    for (const auto& app : entry->config.applicationsOf(ChainPhase::Start)) {
        ProcessCoordinator::instance().declareNeed(entry->config.id, app.path);
    }

    const int minDelay = ComputeTriggerDelayMs(entry->config);

    const uint64_t gen = entry->generation;
    auto scheduleExecution = [this, entry, gen, delay = minDelay] {
        // 通过 shared_ptr 持有条目，配置重载后对象仍存活；代次不符则放弃。
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_) return;
            if (!entry->needsMet) return; // 延迟中条件失效
        }
        if (!entry->machine->beginDelay()) return;
        uint64_t token = Debouncer::instance().schedule(delay, [this, entry, gen] {
            uint64_t expectedToken = 0;
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (gen != generation_) return;
                if (!entry->needsMet) return; // 延迟结束后条件已失效，不启动
                expectedToken = entry->delayToken;
                if (expectedToken == 0) return;
            }
            // beginExecute 必须在锁外调用：它触发状态变更回调，回调内部会再次获取 mu_。
            // 若条件在此期间失效，applyUnmatched 会把 delayToken 清零，
            // 状态机的 token 校验会拒绝本次执行，因此此处无 TOCTOU 风险。
            // 状态迁移在此同步完成（保持去重语义），实际副作用投递到动作线程，
            // 避免确认框把 Debouncer 唯一工作线程堵住。
            if (!entry->machine->beginExecute(expectedToken)) return;
            recordTrigger(entry);
            enqueueAction(gen, [this, entry, gen] {
                // 排队期间条件可能已失效（applyUnmatched 会把状态打回 Waiting）：
                // 只有仍处于 Executing 才执行，避免启动一个既已不再需要的程序。
                if (entry->machine->status() != RuleStatus::Executing) return;
                executeChain(entry, ChainPhase::Start, gen);
                entry->machine->markActive();
                scheduleRearm(entry, gen);   // 条件持续满足期间的周期重执行（rearmIntervalMs）
            });
        });
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_) { Debouncer::instance().cancel(token); return; }
            entry->delayToken = token;
            entry->machine->setDelayToken(token);
        }
    };

    if (minDelay > 0) {
        scheduleExecution();
    } else {
        // 零延迟路径同样设置有效 token，避免绕过重复执行保护。
        if (sm.beginDelay()) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                // applyUnmatched 会在 mu_ 下把 delayToken 清零并回退状态机；
                // 这里同样在 mu_ 下写入，避免并发无锁写造成数据竞争或复活已取消的执行。
                if (gen != generation_ || !entry->needsMet) {
                    sm.setDelayToken(0);
                    sm.markUnmatched();
                    return;
                }
                entry->delayToken = 1;
            }
            sm.setDelayToken(1);
            if (sm.beginExecute(1)) {
                recordTrigger(entry);
                enqueueAction(gen, [this, entry, gen] {
                    if (entry->machine->status() != RuleStatus::Executing) return;
                    executeChain(entry, ChainPhase::Start, gen);
                    entry->machine->markActive();
                    scheduleRearm(entry, gen);   // 条件持续满足期间的周期重执行（rearmIntervalMs）
                });
            }
        }
    }
}

void RuleEngine::applyUnmatched(const RulePtr& entry) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        entry->needsMet = false;
        if (entry->delayToken != 0) {
            Debouncer::instance().cancel(entry->delayToken);
            entry->delayToken = 0;
        }
        // 条件不再满足：停止持续满足期间的周期重执行（rearm）。
        if (entry->rearmToken != 0) {
            Debouncer::instance().cancel(entry->rearmToken);
            entry->rearmToken = 0;
        }
    }
    entry->machine->setDelayToken(0);
    for (const auto& app : entry->config.applicationsOf(ChainPhase::Start)) {
        ProcessCoordinator::instance().releaseNeed(entry->config.id, app.path);
    }
    // 断开动作（关闭程序 / 停止服务）可能阻塞在确认框上 → 投递到动作线程。
    // 需求声明释放仍在此同步完成（协调器状态必须立刻反映"本规则不再需要"）。
    const uint64_t gen = entry->generation;
    auto fireDisconnect = [this, entry, gen] {
        enqueueAction(gen, [this, entry, gen] {
            executeChain(entry, ChainPhase::Stop, gen);
        });
    };
    // v5 重连宽限：断开后若用户在宽限期内重新插回设备，applyMatched 会撤销该定时器，
    // 程序/服务不被关闭或重启，避免瞬时抖动造成反复启停。
    const int graceMs = std::max(0, entry->config.execution.reconnectGraceMs);
    if (graceMs > 0) {
        const uint64_t token = Debouncer::instance().schedule(graceMs,
            [this, entry, gen, fireDisconnect, graceMs] {
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (gen != generation_) return;
                    if (entry->needsMet || entry->disconnectToken == 0) return;
                    entry->disconnectToken = 0;
                }
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Rule policy",
                       L"Reconnect grace (" + std::to_wstring(graceMs) + L" ms) elapsed; running disconnect action");
                fireDisconnect();
            });
        bool cancel = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_ || entry->needsMet) cancel = true;
            else entry->disconnectToken = token;
        }
        if (cancel) Debouncer::instance().cancel(token);
    } else {
        fireDisconnect();
    }
    entry->machine->markUnmatched();
}

// v6：条件持续满足期间的周期重执行（rearmIntervalMs）。
// 规则执行完 markActive 后调用；定时器到期时若条件仍满足，清 needsMet 并重新求值，
// 使规则再次命中（走完整冷却/次数上限/时间窗逻辑）——形成「持续满足期间每 N 毫秒执行一次」。
// 条件失效由 applyUnmatched 取消（清 rearmToken），配置重建时由 initialize 取消。
void RuleEngine::scheduleRearm(const RulePtr& entry, uint64_t gen) {
    const int interval = entry->config.execution.rearmIntervalMs;
    if (interval <= 0) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        // 旧定时器（若有）先取消：避免同一规则残留多个 rearm
        if (entry->rearmToken != 0) {
            Debouncer::instance().cancel(entry->rearmToken);
            entry->rearmToken = 0;
        }
        if (gen != generation_ || !entry->needsMet) return;
    }
    const uint64_t token = Debouncer::instance().schedule(interval, [this, entry, gen, interval] {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_) return;
            // 只有仍处于满足态且 rearmToken 仍有效才重新触发
            if (!entry->needsMet || entry->rearmToken == 0) return;
            entry->rearmToken = 0;
        }
        HL_LOG(2, EventType::Info, L"", entry->config.id, L"Rule policy",
               L"Rearm interval (" + std::to_wstring(interval) + L" ms) elapsed; re-evaluating while condition holds");
        // 清 needsMet 让 evaluateFiltered 重新走匹配门控（met && !needsMet）。
        // 先把状态机从 Active 受控回退到 Waiting（beginRearm）：tryBeginExecution 只
        // 接受 Waiting 状态，否则 applyMatched 会被状态机拒绝而不执行（首版踩坑）。
        // 若条件此时已失效，evaluateFiltered 会走 toUnmatch 路径（applyUnmatched 再取消 rearm）。
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_ || !entry->needsMet) return;
            entry->needsMet = false;
        }
        entry->machine->beginRearm();
        evaluateFiltered(false);
    });
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (gen != generation_ || !entry->needsMet) {
            Debouncer::instance().cancel(token);
            return;
        }
        entry->rearmToken = token;
    }
}

void RuleEngine::launchApplication(const RulePtr& entry, const ApplicationConfig& app,
                                   std::optional<ProcessIndex>* procIdxCache, uint64_t gen) {
    if (!app.enabled) return;   // 条目级禁用：不启动该程序
    if (gen == 0) gen = generation_;   // 未传代次（防御）时取当前值

    // 一次进程快照服务本规则的全部程序条目：缓存由调用方传入（executeApplications
    // 跨程序共享；动作链 RunApplication 传入局部 cache 变量或 nullptr 各自建）。
    std::optional<ProcessIndex> localIdx;
    std::optional<ProcessIndex>* procIdx = procIdxCache ? procIdxCache : &localIdx;
    if (!procIdx->has_value()) procIdx->emplace(ProcessIndex::build());
    ProcessSnapshot detected;
    auto matches = (*procIdx)->findByPath(app.path);
    const bool alreadyRunning = !matches.empty();
    if (alreadyRunning) detected = matches.front();

    if (alreadyRunning) {
        switch (app.instancePolicy) {
        case InstancePolicy::Skip:
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                   app.name + L" already running; skipped (instance policy: Skip)");
            return;
        case InstancePolicy::Activate:
            ProcessLauncher::activateWindow(detected.pid);
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                   app.name + L" already running; activated its window");
            return;
        case InstancePolicy::SingleInstance:
            return;
        case InstancePolicy::Ask:
            return;
        case InstancePolicy::NewInstance:
            break;
        }
    }

    if (app.instancePolicy == InstancePolicy::SingleInstance) {
        auto owned = ProcessManager::instance().findByExe(app.path);
        if (!owned.empty()) return;
    }

    // 「执行前询问」：条目被用户标记为 askUser 时，启动前弹确认框。
    // 拒绝 / 超时 / 弹窗失败一律跳过该程序（安全侧不执行）。
    // 运行在规则动作线程（非 Debouncer 线程），等待确认不会阻塞设备防抖。
    if (app.askUser) {
        if (!UserPrompt::confirmLocalized(
                L"PlugOrbit: Launch confirmation",
                L"Launch app \"" + app.name + L"\"?\n" + app.path,
                L"PlugOrbit：启动确认",
                L"启动程序「" + app.name + L"」？\n" + app.path,
                60000, actionCancelEvent())) {
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                   app.name + L" launch cancelled (user declined)");
            return;
        }
    }

    LaunchResult result = ProcessLauncher::launch(app);
    if (!result.success) {
        HL_LOG(1, EventType::AppLaunchFailed, L"", entry->config.id, L"Launch app", result.error);
        StateManager::instance().setResult(entry->config.id, false, result.error, L"Launch app");
        entry->machine->markError();
        return;
    }

    // waitForProcess 条目：等待本程序退出后再返回（后续程序/服务/动作链步骤自然延后）。
    // 上限 10 分钟 + 可中断（daemon 退出 / 配置热重载），等待期间动作线程按既有设计允许阻塞。
    if (app.waitForProcess && result.pid != 0) {
        const HANDLE cancel = actionCancelEvent();
        bool exited = false;
        int remain = 600000;   // 与动作链 Wait 步骤一致的上限
        while (remain > 0) {
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (gen != generation_) {   // 配置热重载：作废本次等待
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                           app.name + L" wait aborted (config reloaded)");
                    return;
                }
            }
            const int slice = std::min(remain, 100);
            if (ProcessLauncher::waitForExit(result.pid, slice, cancel)) {
                exited = true;
                break;
            }
            remain -= slice;
        }
        if (exited) {
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                   app.name + L" exited; continuing (waited for process)");
        } else {
            HL_LOG(1, EventType::Info, L"", entry->config.id, L"Launch app",
                   app.name + L" wait timeout/cancelled (10 min limit); continuing");
        }
    }

    OwnedProcess owned;
    owned.ruleId = entry->config.id;
    owned.applicationId = app.id;
    owned.pid = result.pid;
    owned.creationTime = result.creationTime;
    owned.executablePath = app.path;
    owned.launchTime = utils::Now();
    ProcessManager::instance().registerProcess(owned);

    HL_LOG(2, EventType::AppLaunched, L"", entry->config.id, L"Launch app",
           app.name + L" (PID " + std::to_wstring(result.pid) + L")");
    StateManager::instance().setResult(entry->config.id, true, L"Started " + app.name, L"Launch app");
    // 新进程已启动：清空共享快照缓存，本规则后续条目需重新拍快照才能看到它
    if (procIdxCache) procIdxCache->reset();
}

void RuleEngine::executeApplications(const RulePtr& entry, bool manual, uint64_t gen) {
    (void)manual;
    // 一次进程快照服务本规则的全部程序条目（跨程序共享缓存；只有真正启动了
    // 新进程时才由 launchApplication 清空缓存，其余条目复用同一份快照）。
    std::optional<ProcessIndex> procIdx;
    for (const auto& app : entry->config.applicationsOf(ChainPhase::Start)) {
        if (!app.enabled) continue;
        launchApplication(entry, app, &procIdx, gen);
    }
    // 清理已退出的登记进程：仅在规则触发时低频执行，避免归属表无限增长。
    ProcessManager::instance().pruneDead();
}

// ---------------------------------------------------------------- 动作链（v3）
// 借鉴 EventGhost 的动作链：触发后按顺序执行的步骤序列。
// 运行在规则动作线程（单一串行队列），因此 Wait 直接用可中断的 sleep 实现，
// 不会阻塞设备防抖或 IPC 会话线程；每次进入下一步前校验配置代次，
// 配置热重载后剩余步骤直接作废。
//
// 步骤支持：
//   Wait            —— 等待 N 毫秒（0..600000），期间可被退出事件中断
//   RunApplication  —— 启动本规则 applications 中指定 id 的程序（复用 launchApplication）
//   RunService      —— 启动/停止一个 Windows 服务（ServiceManager::Control）
//   TriggerRule     —— 触发另一条规则（联动；带递归深度上限防循环）
//   RunCommand      —— 经 cmd.exe /c 执行命令行（可选执行前确认）
//
// 每条步骤的成败都写入日志；失败时把结果设为失败并让规则进入 Error，
// 但不终止后续步骤（与程序启动的既有语义一致：逐条尽力执行）。
bool RuleEngine::runActionStep(const RulePtr& entry, const ActionStep& step, uint64_t gen,
                               const std::vector<std::wstring>& ancestors,
                               std::optional<ProcessIndex>* procIdx) {
    // 每步前检查代次：配置热重载后剩余步骤作废
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (gen != generation_) return false;
    }
    switch (step.kind) {
        case ActionStepKind::Wait: {
            const int ms = std::max(0, std::min(600000, step.delayMs));
            if (ms <= 0) break;
            // 可中断等待：分片等待，每片检查取消事件
            const HANDLE cancel = actionCancelEvent();
            int remain = ms;
            while (remain > 0) {
                const int slice = std::min(remain, 100);
                if (cancel) {
                    if (::WaitForSingleObject(cancel, static_cast<DWORD>(slice)) == WAIT_OBJECT_0)
                        return false;   // daemon 退出：中止剩余步骤
                } else {
                    ::Sleep(static_cast<DWORD>(slice));
                }
                remain -= slice;
                std::lock_guard<std::mutex> lk(mu_);
                if (gen != generation_) return false;
            }
            break;
        }
        case ActionStepKind::RunApplication: {
            const ApplicationConfig* app = nullptr;
            for (const auto& a : entry->config.applicationsOf(ChainPhase::Start)) {
                if (a.id == step.targetApplicationId) { app = &a; break; }
            }
            if (!app) {
                const std::wstring detail = L"Action step: target application not found: " +
                                            (step.targetApplicationId.empty() ? L"<not set>" : step.targetApplicationId);
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (step.askUser) {
                const std::wstring name = app->name.empty() ? app->path : app->name;
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        L"Run application \"" + name + L"\"?\n" + app->path,
                        L"PlugOrbit：动作链确认",
                        L"运行程序「" + name + L"」？\n" + app->path,
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           name + L" launch cancelled (user declined)");
                    break;
                }
            }
            launchApplication(entry, *app, procIdx, gen);
            break;
        }
        case ActionStepKind::RunService: {
            if (step.targetServiceName.empty()) {
                const std::wstring detail = L"Action step: service name is empty";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (step.askUser) {
                const std::wstring verb = step.serviceStart ? L"Start" : L"Stop";
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        verb + L" service \"" + step.targetServiceName + L"\"?",
                        L"PlugOrbit：动作链确认",
                        std::wstring(step.serviceStart ? L"启动" : L"停止") + L"服务「" +
                            step.targetServiceName + L"」？",
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           verb + L" " + step.targetServiceName + L" cancelled (user declined)");
                    break;
                }
            }
            const auto outcome = ServiceManager::Control(step.targetServiceName, step.serviceStart);
            std::wstring verb = step.serviceStart ? L"Start " : L"Stop ";
            std::wstring detail = verb + step.targetServiceName +
                (outcome.success ? L": " + outcome.detail : L" failed: " + outcome.detail);
            // 等待达到状态（第 6 轮 B，审计 1.6）：启停指令送达 ≠ 服务真的就绪，
            // 需要按用户配置等到目标状态（或超时）才继续后续步骤。
            bool stepOk = outcome.success;
            if (step.serviceWaitForState) {
                const int target = step.serviceTargetState == 1 ? 1 : 4;
                const DWORD timeout = (step.serviceWaitTimeoutMs <= 0)
                    ? 0 : static_cast<DWORD>(step.serviceWaitTimeoutMs);
                const auto w = ServiceManager::WaitForTargetState(step.targetServiceName, target, timeout);
                detail += L"; wait " + std::wstring(target == 4 ? L"running" : L"stopped") + L": " + w.detail;
                if (!w.reached) stepOk = false;
            }
            if (stepOk) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain", detail);
            } else {
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
            }
            break;
        }
        case ActionStepKind::SetServiceStartType: {
            if (step.targetServiceName.empty()) {
                const std::wstring detail = L"Action step: service name is empty";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            // 2=自动 / 3=手动 / 4=禁用；其它值一律按「手动」处理并如实记录
            ServiceStartType st = ServiceStartType::Manual;
            if (step.serviceStartType == 2) st = ServiceStartType::Auto;
            else if (step.serviceStartType == 4) st = ServiceStartType::Disabled;
            if (step.askUser) {
                const std::wstring verb = st == ServiceStartType::Auto ? L"Automatic"
                                       : st == ServiceStartType::Manual ? L"Manual" : L"Disabled";
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        L"Set start type of service \"" + step.targetServiceName + L"\" to " + verb + L"?",
                        L"PlugOrbit：动作链确认",
                        L"将服务「" + step.targetServiceName + L"」的启动类型设为" +
                            std::wstring(st == ServiceStartType::Auto ? L"自动"
                                        : st == ServiceStartType::Manual ? L"手动" : L"禁用") + L"？",
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           L"Set start type of " + step.targetServiceName + L" cancelled (user declined)");
                    break;
                }
            }
            const auto outcome = ServiceManager::SetStartType(step.targetServiceName, st);
            const std::wstring detail = L"Set start type of " + step.targetServiceName +
                (outcome.success ? L": " + outcome.detail : L" failed: " + outcome.detail);
            if (outcome.success) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain", detail);
            } else {
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
            }
            break;
        }
        case ActionStepKind::TriggerRule: {
            if (step.targetRuleId.empty()) {
                const std::wstring detail = L"Action step: target rule id is empty";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (step.askUser) {
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        L"Trigger rule \"" + step.targetRuleId + L"\"?",
                        L"PlugOrbit：动作链确认",
                        L"触发规则「" + step.targetRuleId + L"」？",
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           L"Trigger rule " + step.targetRuleId + L" cancelled (user declined)");
                    break;
                }
            }
            // 规则联动：显式触发目标规则（忽略其自身条件，作为动作执行）。
            // 防循环：祖先链重复（A→B→A）或深度达到上限即拒绝，避免无限触发。
            // 注意：TriggerRule 经由动作线程排队执行，因此不能靠线程局部计数判断深度，
            // 必须把祖先链随动作一起传递。
            {
                auto chain = ancestors;
                chain.push_back(entry->config.id);
                const bool cycle = std::find(chain.begin(), chain.end(), step.targetRuleId) != chain.end();
                if (cycle) {
                    const std::wstring detail = L"Action step: trigger cycle detected, skipped: " + step.targetRuleId;
                    HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                    StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                    break;
                }
                if (chain.size() > kMaxChainDepth) {
                    const std::wstring detail = L"Action step: trigger chain depth limit reached (" +
                                                std::to_wstring(kMaxChainDepth) + L")";
                    HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                    StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                    break;
                }
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                       L"Trigger rule " + step.targetRuleId);
                triggerRuleFromChain(step.targetRuleId, std::move(chain));
            }
            break;
        }
        case ActionStepKind::RunCommand: {
            if (step.commandLine.empty()) {
                const std::wstring detail = L"Action step: command line is empty";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (step.askUser) {
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        L"Run command?\n" + step.commandLine,
                        L"PlugOrbit：动作链确认",
                        L"执行命令？\n" + step.commandLine,
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           L"Command cancelled (user declined)");
                    break;
                }
            }
            // 命令执行器（CommandRunner）：
            //   cmd.exe 取自 System32（不经 PATH，消除劫持面）+ CREATE_NO_WINDOW；
            //   waitCompletion=true 时等待退出并读取退出码，超时经 Job Object 终止
            //   整个进程树；daemon 退出（cancelEvent）同样中止等待并杀树。
            //   waitCompletion=false 保持旧「即发即忘」语义（兼容既有规则）。
            // 命令语义与「运行」对话框一致：重定向 / && / 环境变量展开均可用；
            // 可选的执行前确认由 askUser 承担，不做白名单（命令行来自用户配置）。
            CommandOptions cmd;
            cmd.commandLine = step.commandLine;
            cmd.workingDirectory = step.workingDirectory;
            cmd.wait = step.waitCompletion;
            cmd.timeoutMs = static_cast<DWORD>(std::max(0, std::min(600000, step.timeoutMs)));
            cmd.cancelEvent = actionCancelEvent();
            cmd.captureOutput = step.captureOutput;
            cmd.usePowerShell = step.usePowerShell;
            const CommandResult cr = CommandRunner::run(cmd);
            if (!cr.started) {
                const std::wstring detail = L"Run command failed (CreateProcess error " +
                                            std::to_wstring(cr.osError) + L"): " + step.commandLine;
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (cr.completed) {
                const std::wstring detail = L"Run command: " + step.commandLine +
                                            L" (exit " + std::to_wstring(cr.exitCode) + L")";
                if (cr.exitCode == 0) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain", detail);
                    // 成功也记入 setResult：既更新规则的「上次执行结果」，
                    // 也让 Windows 通知的结果聚合（审计 1.11）能区分全成功与部分失败。
                    StateManager::instance().setResult(entry->config.id, true, detail, L"Action chain");
                } else {
                    HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                    StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                }
                // 输出捕获（第 4 轮续）：把 stdout+stderr 写入日志（截断到 512 字符显示，
                // 完整内容已在执行历史 / result 详情之外由日志承载；超长用省略号）。
                if (!cr.output.empty()) {
                    std::wstring shown = cr.output;
                    std::wstring::size_type pos = shown.find_last_not_of(L"\r\n");
                    if (pos != std::wstring::npos) shown.resize(pos + 1);
                    if (shown.size() > 512) {
                        shown.resize(512);
                        shown += L"…(truncated)";
                    }
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           L"Command output: " + shown);
                } else if (cr.outputTruncated) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           L"Command output truncated (64KB limit)");
                }
                break;
            }
            if (cr.timedOut) {
                const std::wstring detail = L"Run command timed out after " +
                                            std::to_wstring(cmd.timeoutMs) + L" ms (process tree killed): " +
                                            step.commandLine;
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (cr.cancelled) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                       L"Run command cancelled (daemon shutting down): " + step.commandLine);
                break;
            }
            // !wait 路径：与旧版一致，只记录已启动
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                   L"Run command: " + step.commandLine);
            break;
        }
        case ActionStepKind::KillApplication: {
            // 终止程序（v1.8.1）：RunApplication 的逆操作——结束目标程序的全部运行实例。
            // 目标程序来自本规则 applications（引用 Id），与 RunApplication 同源；
            // 关闭语义与「关闭程序」停止策略一致：先发 WM_CLOSE 优雅退出，
            // 宽限期（killGraceMs，0=立即按 forceKill 处理）满后按 forceKill 决定是否强杀。
            // 与停止策略的差异：本动作可在启动链/停止链任意位置显式排布（含条件失效前）。
            const ApplicationConfig* app = nullptr;
            for (const auto& a : entry->config.applicationsOf(ChainPhase::Start)) {
                if (a.id == step.targetApplicationId) { app = &a; break; }
            }
            if (!app || app->path.empty()) {
                const std::wstring detail = L"Kill application step: target application not found: " +
                                            (step.targetApplicationId.empty() ? L"<not set>" : step.targetApplicationId);
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
                break;
            }
            if (step.askUser) {
                const std::wstring name = app->name.empty() ? app->path : app->name;
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Action chain confirmation",
                        L"Kill application \"" + name + L"\"?\n" + app->path,
                        L"PlugOrbit：动作链确认",
                        L"终止程序「" + name + L"」？\n" + app->path,
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                           name + L" kill cancelled (user declined)");
                    break;
                }
            }
            // 候选实例：优先取本规则登记的归属进程；登记表查不到时按路径全量查找
            // （覆盖 daemon 重启后登记丢失、或程序由旧版启动未登记的场景）。
            std::vector<OwnedProcess> candidates = ProcessManager::instance().findByExe(app->path);
            if (candidates.empty()) {
                const int grace = std::max(0, std::min(600000, step.killGraceMs));
                const bool force = step.forceKill;
                for (const auto& snap : ProcessDetector::findByPath(app->path)) {
                    OwnedProcess p;
                    p.pid = snap.pid;
                    p.creationTime = snap.creationTime;
                    p.executablePath = snap.executablePath;
                    (void)grace; (void)force;
                    candidates.push_back(p);
                }
            }
            if (candidates.empty()) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                       L"Kill application: no running instance of " + app->path);
                break;
            }
            const int graceMs = std::max(0, std::min(600000, step.killGraceMs));
            bool allClosed = true;
            for (const auto& proc : candidates) {
                if (!ProcessDetector::isSameProcess(proc.pid, proc.creationTime)) continue; // 已退出
                const bool ok = ProcessTerminator::closeOwned(proc, graceMs, step.forceKill);
                ProcessManager::instance().unregisterByPid(proc.pid);
                if (!ok) allClosed = false;
                HL_LOG(ok ? 2 : 1, ok ? EventType::AppClosed : EventType::Error,
                       L"", entry->config.id, L"Action chain",
                       utils::FileNameOf(proc.executablePath) +
                       (ok ? L" killed (PID " + std::to_wstring(proc.pid) + L")"
                           : L" kill failed (PID " + std::to_wstring(proc.pid) + L")"));
            }
            const std::wstring detail = std::wstring(L"Kill application: ") + app->path +
                (allClosed ? L" (all instances closed)" : L" (some instances failed)");
            HL_LOG(allClosed ? 2 : 1, allClosed ? EventType::Info : EventType::Error,
                   L"", entry->config.id, L"Action chain", detail);
            if (!allClosed) {
                StateManager::instance().setResult(entry->config.id, false, detail, L"Action chain");
            }
            break;
        }
        case ActionStepKind::SetDefaultAudio: {
            if (step.audioEndpointId.empty()) {
                const std::wstring detail = L"Audio step: endpoint id is empty";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Audio action", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Audio action");
                break;
            }
            const std::wstring resourceKey = step.audioRender
                ? L"audio.default.render" : L"audio.default.capture";
            // 最小快照：记下切换前的当前默认设备（同一规则首次进入时记录原值）
            const std::wstring before = AudioControl::defaultEndpointId(step.audioRender);
            // 端点 id 允许带 AUDIO\ 前缀（与 AudioMonitor 的 id 对齐）或裸 MMDevice id
            std::wstring target = step.audioEndpointId;
            if (target.rfind(L"AUDIO\\", 0) == 0) target = target.substr(6);
            if (ResourceSnapshot::instance().ownerOf(resourceKey).empty()) {
                ResourceSnapshot::instance().recordBefore(resourceKey, entry->config.id, before);
            }
            std::wstring err;
            if (AudioControl::setDefaultEndpoint(target, step.audioRender, err)) {
                ResourceSnapshot::instance().recordApplied(resourceKey, entry->config.id, target);
                const std::wstring detail = std::wstring(L"Set default audio endpoint (")
                    + (step.audioRender ? L"render" : L"capture") + L"): " + target;
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Audio action", detail);
                StateManager::instance().setResult(entry->config.id, true, detail, L"Audio action");
            } else {
                const std::wstring detail = L"Set default audio endpoint failed: " + err;
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Audio action", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Audio action");
            }
            break;
        }
        case ActionStepKind::SetAudioVolume: {
            // 目标端点：显式指定 endpoint id（可带 AUDIO\ 前缀）；空则用当前默认端点
            std::wstring endpoint = step.audioEndpointId;
            if (endpoint.rfind(L"AUDIO\\", 0) == 0) endpoint = endpoint.substr(6);
            if (endpoint.empty()) endpoint = AudioControl::defaultEndpointId(step.audioRender);
            if (endpoint.empty()) {
                const std::wstring detail = L"Audio step: no endpoint (default unavailable)";
                HL_LOG(1, EventType::Error, L"", entry->config.id, L"Audio action", detail);
                StateManager::instance().setResult(entry->config.id, false, detail, L"Audio action");
                break;
            }
            const std::wstring resourceKey = (step.audioRender ? L"audio.volume.render:"
                                                              : L"audio.volume.capture:") + endpoint;
            if (step.audioVolumePercent >= 0) {
                // 快照：改前值（标量 0..1 的百分比文本）
                float currentScalar = 0.f;
                if (AudioControl::getVolume(endpoint, currentScalar)) {
                    if (ResourceSnapshot::instance().ownerOf(resourceKey).empty()) {
                        const int curPct = static_cast<int>(currentScalar * 100.f + 0.5f);
                        ResourceSnapshot::instance().recordBefore(resourceKey, entry->config.id,
                                                                  std::to_wstring(curPct));
                    }
                }
                const float scalar = static_cast<float>(
                    std::max(0, std::min(100, step.audioVolumePercent))) / 100.f;
                if (AudioControl::setVolume(endpoint, scalar)) {
                    ResourceSnapshot::instance().recordApplied(resourceKey, entry->config.id,
                                                               std::to_wstring(step.audioVolumePercent));
                    const std::wstring detail = L"Set audio volume to " +
                        std::to_wstring(step.audioVolumePercent) + L"%: " + endpoint;
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Audio action", detail);
                    StateManager::instance().setResult(entry->config.id, true, detail, L"Audio action");
                } else {
                    const std::wstring detail = L"Set audio volume failed: " + endpoint;
                    HL_LOG(1, EventType::Error, L"", entry->config.id, L"Audio action", detail);
                    StateManager::instance().setResult(entry->config.id, false, detail, L"Audio action");
                }
            }
            if (step.audioVolumePercent < 0 || step.audioMute) {
                // 静音切换（audioVolumePercent=-1 且 audioMute 指定时只用静音；
                // 同时指定音量与静音时先设音量再切静音）
                bool currentMuted = false;
                if (AudioControl::getMute(endpoint, currentMuted)) {
                    const std::wstring muteKey = L"audio.mute:" + endpoint;
                    if (ResourceSnapshot::instance().ownerOf(muteKey).empty()) {
                        ResourceSnapshot::instance().recordBefore(muteKey, entry->config.id,
                                                                  currentMuted ? L"1" : L"0");
                    }
                }
                if (AudioControl::setMute(endpoint, step.audioMute)) {
                    ResourceSnapshot::instance().recordApplied(L"audio.mute:" + endpoint,
                                                               entry->config.id,
                                                               step.audioMute ? L"1" : L"0");
                    const std::wstring detail = step.audioMute ? L"Mute audio: " + endpoint
                                                               : L"Unmute audio: " + endpoint;
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Audio action", detail);
                    StateManager::instance().setResult(entry->config.id, true, detail, L"Audio action");
                } else {
                    const std::wstring detail = L"Set audio mute failed: " + endpoint;
                    HL_LOG(1, EventType::Error, L"", entry->config.id, L"Audio action", detail);
                    StateManager::instance().setResult(entry->config.id, false, detail, L"Audio action");
                }
            }
            break;
        }
        case ActionStepKind::FileOperation: {
            FileActionRequest req;
            req.kind = static_cast<FileActionKind>(std::max(0, std::min(3, step.fileOp)));
            req.source = step.fileSource;
            req.destination = step.fileDestination;
            req.overwrite = step.fileOverwrite;
            req.createDirs = step.fileCreateDirs;
            auto res = FileAction::Execute(req, [this]() {
                const HANDLE cancel = actionCancelEvent();
                return cancel && ::WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0;
            });
            if (!res.ok && res.error == L"Cancelled") return false;
            const std::wstring detail = res.ok ? res.detail : (L"File action failed: " + res.error);
            HL_LOG(res.ok ? 2 : 1, res.ok ? EventType::Info : EventType::Error,
                   L"", entry->config.id, L"File action", detail);
            StateManager::instance().setResult(entry->config.id, res.ok, detail, L"File action");
            break;
        }
        }
    return true;
}

/// <summary>
/// 统一执行链：启动链与停止链共用同一套调度。
/// 同一 stage 内的项目默认同时执行（parallel=true），不同 stage 之间严格串行；
/// Wait 作为显式屏障，需要「等待后再执行」的步骤放到更高 stage。
/// </summary>
// 一次启动链执行的结果聚合 + Windows 通知守卫（审计 1.11）：
// 离开作用域时汇总本轮全部动作结果（含并行 stage 与失败提前返回），
// 按「设置总开关 + 分项开关 + 规则开关」决定是否弹一条 Toast。
struct RunNotifyGuard {
    const RuleConfig& cfg;
    bool active;
    explicit RunNotifyGuard(const RuleConfig& c, bool a) : cfg(c), active(a) {
        if (active) RunResultAggregator::instance().begin(cfg.id);
    }
    ~RunNotifyGuard() {
        if (!active) return;
        const RunOutcome outcome = RunResultAggregator::instance().finish(cfg.id);
        const Config snap = ConfigManager::instance().snapshot();
        const NotificationDecision decision =
            DecideRunNotification(snap.settings, cfg.notifyOnExecution, outcome);
        if (!decision.shouldSend) return;
        const NotificationText text = BuildRunNotificationText(
            cfg.name, decision.kind, snap.settings.language == L"en-US");
        WindowsNotifier::send(text.title, text.body);
    }
};

void RuleEngine::executeChain(const RulePtr& entry, ChainPhase phase, uint64_t gen,
                              std::vector<std::wstring> ancestors) {
    RunNotifyGuard notifyGuard(entry->config, phase == ChainPhase::Start);
    ChainConfig chain;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (gen != generation_) return;
        chain = entry->config.chain(phase);
    }

    // 停止链自动投影启动链中程序/服务的停止行为（无第二份配置）：
    // 程序按各自 disconnect 策略关闭；服务按 disconnectAction 控制。
    if (phase == ChainPhase::Stop) {
        applyDisconnectPolicy(entry);
        executeServiceActions(entry, false);
        restoreAudioSnapshots(entry);
    }

    // 按 stage 升序分组，保证跨阶段严格串行。
    std::map<int, std::vector<ChainItem>> stages;
    for (const auto& it : chain.items) {
        if (!it.enabled) continue;
        stages[std::max(0, it.stage)].push_back(it);
    }

    for (auto& [stageNum, items] : stages) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (gen != generation_) return;
        }
        const HANDLE cancel = actionCancelEvent();
        if (cancel && ::WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) return;

        auto runItem = [&](const ChainItem& it) -> bool {
            if (it.kind == ChainItemKind::Application) {
                // v1.8.2：程序链项按 appOp 分派——Launch 启动（仅启动链；停止链的 Launch 旧行为忽略），
                // Terminate 终止该程序的全部运行实例（两种链均生效）。
                if (it.appOp == AppOperation::Terminate) {
                    const ApplicationConfig& a = it.app;
                    if (a.path.empty()) {
                        HL_LOG(1, EventType::Error, L"", entry->config.id, L"Action chain",
                               L"Terminate application: path is empty");
                        return true;
                    }
                    if (it.askUser || a.askUser) {
                        const std::wstring name = a.name.empty() ? a.path : a.name;
                        if (!UserPrompt::confirmLocalized(
                                L"PlugOrbit: Terminate application confirmation",
                                L"Terminate application \"" + name + L"\"?\n" + a.path,
                                L"PlugOrbit：终止程序确认",
                                L"终止程序「" + name + L"」？\n" + a.path,
                                60000, actionCancelEvent())) {
                            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                                   name + L" terminate cancelled (user declined)");
                            return true;
                        }
                    }
                    std::vector<OwnedProcess> candidates = ProcessManager::instance().findByExe(a.path);
                    if (candidates.empty()) {
                        for (const auto& snap : ProcessDetector::findByPath(a.path)) {
                            OwnedProcess p;
                            p.pid = snap.pid;
                            p.creationTime = snap.creationTime;
                            p.executablePath = snap.executablePath;
                            candidates.push_back(p);
                        }
                    }
                    if (candidates.empty()) {
                        HL_LOG(2, EventType::Info, L"", entry->config.id, L"Action chain",
                               L"Terminate application: no running instance of " + a.path);
                        return true;
                    }
                    const int graceMs = std::max(0, std::min(600000, a.disconnect.gracePeriodMs));
                    const bool force = a.disconnect.forceTerminate;
                    bool allClosed = true;
                    for (const auto& proc : candidates) {
                        if (!ProcessDetector::isSameProcess(proc.pid, proc.creationTime)) continue;
                        const bool ok = ProcessTerminator::closeOwned(proc, graceMs, force);
                        ProcessManager::instance().unregisterByPid(proc.pid);
                        if (!ok) allClosed = false;
                        HL_LOG(ok ? 2 : 1, ok ? EventType::AppClosed : EventType::Error,
                               L"", entry->config.id, L"Action chain",
                               utils::FileNameOf(proc.executablePath) +
                               (ok ? L" terminated (PID " + std::to_wstring(proc.pid) + L")"
                                   : L" terminate failed (PID " + std::to_wstring(proc.pid) + L")"));
                    }
                    if (!allClosed) {
                        StateManager::instance().setResult(entry->config.id, false,
                            L"Terminate application failed (some instances remain): " + a.path, L"Action chain");
                    }
                    return true;
                }
                if (phase == ChainPhase::Start) {
                    std::optional<ProcessIndex> procIdx;
                    launchApplication(entry, it.app, &procIdx, gen);
                }
                return true;
            }
            if (it.kind == ChainItemKind::Service) {
                ServiceActionKind kind = phase == ChainPhase::Stop
                    ? it.service.disconnectAction : it.service.connectAction;
                if (kind == ServiceActionKind::None) return true;
                if (it.askUser || it.service.askUser) {
                    const std::wstring disp = it.service.displayName.empty()
                        ? it.service.name : it.service.displayName + L"(" + it.service.name + L")";
                    const std::wstring verb = (kind == ServiceActionKind::Start ? L"start" : L"stop");
                    const std::wstring msg = std::wstring(L"Start or stop service \"") + disp + L"\"?\n" + it.service.name;
                    const std::wstring zhMsg = L"启动或停止服务「" + disp + L"」？\n" + it.service.name;
                    if (!UserPrompt::confirmLocalized(
                            L"PlugOrbit: Service action confirmation", msg,
                            L"PlugOrbit：服务动作确认", zhMsg, 60000, cancel)) {
                        HL_LOG(2, EventType::Info, L"", entry->config.id, L"Service action",
                               verb + L" " + disp + L" cancelled (user declined)");
                        return true;
                    }
                }
                const std::wstring label = it.service.displayName.empty()
                    ? it.service.name : it.service.displayName + L"(" + it.service.name + L")";
                auto outcomes = ServiceManager::ControlBatch({{ it.service.name, kind == ServiceActionKind::Start }});
                if (!outcomes.empty()) {
                    const auto& o = outcomes[0];
                    const std::wstring actionText = std::wstring(kind == ServiceActionKind::Start ? L"Start " : L"Stop ") + label;
                    const std::wstring detail = o.success
                        ? (actionText + (o.usedElevation ? L" (elevated)" : L"") + L": " + o.detail)
                        : (actionText + L" failed: " + o.detail);
                    HL_LOG(o.success ? 2 : 1, o.success ? EventType::Info : EventType::Error,
                           L"", entry->config.id, L"Service action", detail);
                    StateManager::instance().setResult(entry->config.id, o.success, detail, L"Service action");
                }
                return true;
            }
            ActionStep step = it.action;   // 副本：askUser / enabled 以链项为准
            if (!step.enabled) step.enabled = it.enabled;
            step.askUser = step.askUser || it.askUser;
            std::optional<ProcessIndex> procIdx;
            return runActionStep(entry, step, gen, ancestors, &procIdx);
        };

        if (!chain.parallel || items.size() <= 1) {
            for (const auto& it : items)
                if (!runItem(it)) return;
            continue;
        }

        // 同 stage 并行执行；以 100ms 分片等待，及时响应 daemon 退出与配置热重载。
        std::vector<std::future<bool>> futures;
        futures.reserve(items.size());
        for (const auto& it : items)
            futures.push_back(std::async(std::launch::async, runItem, std::cref(it)));
        bool active = true;
        for (auto& f : futures) {
            while (f.wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
                if (cancel && ::WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) {
                    active = false;
                    break;
                }
                std::lock_guard<std::mutex> lk(mu_);
                if (gen != generation_) { active = false; break; }
            }
            if (!active) break;
        }
        if (!active) return;
        for (auto& f : futures)
            if (!f.get()) return;
    }
}

/// <summary>
/// 执行规则的服务动作（onConnect=true 设备插入，false 设备拔出）。
/// 与程序启动共用规则执行线程；控制服务可能触发一次 UAC 提权（合并批次），
/// 由 ServiceManager 兜底，这里只负责记录日志与结果状态。
/// </summary>
void RuleEngine::executeServiceActions(const RulePtr& entry, bool onConnect) {
    std::vector<std::pair<std::wstring, bool>> actions;
    std::vector<std::wstring> labels;      // 与 actions 对齐，用于日志
    for (const auto& s : entry->config.servicesOf(ChainPhase::Start)) {
        if (!s.enabled) continue;   // 条目级禁用：不执行该服务动作
        const auto kind = onConnect ? s.connectAction : s.disconnectAction;
        if (kind == ServiceActionKind::None) continue;

        // 「执行前询问」：逐服务确认，拒绝者不进控制批次（其余服务照常执行）。
        if (s.askUser) {
            const std::wstring disp = s.displayName.empty() ? s.name
                                    : s.displayName + L"(" + s.name + L")";
            const std::wstring verb = (kind == ServiceActionKind::Start ? L"start" : L"stop");
            const std::wstring msg = std::wstring(onConnect ? L"Device connected. " : L"Device disconnected. ")
                                   + std::wstring(L"Start or stop service \"") + disp + L"\"?\n" + s.name;
            const std::wstring zhMsg = std::wstring(onConnect ? L"设备已连接。" : L"设备已断开。")
                                     + L"启动或停止服务「" + disp + L"」？\n" + s.name;
            if (!UserPrompt::confirmLocalized(
                    L"PlugOrbit: Service action confirmation", msg,
                    L"PlugOrbit：服务动作确认", zhMsg, 60000,
                    actionCancelEvent())) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Service action",
                       verb + L" " + disp + L" cancelled (user declined)");
                continue;
            }
        }

        actions.emplace_back(s.name, kind == ServiceActionKind::Start);
        labels.push_back(s.displayName.empty() ? s.name : s.displayName + L"(" + s.name + L")");
    }
    if (actions.empty()) return;

    auto outcomes = ServiceManager::ControlBatch(actions);
    for (size_t i = 0; i < actions.size(); ++i) {
        const bool start = actions[i].second;
        std::wstring actionText = (start ? L"Start " : L"Stop ") + labels[i];
        if (outcomes[i].success) {
            std::wstring detail = actionText + (outcomes[i].usedElevation ? L" (elevated)" : L"")
                                + L": " + outcomes[i].detail;
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Service action", detail);
            StateManager::instance().setResult(entry->config.id, true, detail, L"Service action");
        } else {
            std::wstring detail = actionText + L" failed: " + outcomes[i].detail;
            HL_LOG(1, EventType::Error, L"", entry->config.id, L"Service action", detail);
            StateManager::instance().setResult(entry->config.id, false, detail, L"Service action");
        }
    }
}

void RuleEngine::applyDisconnectPolicy(const RulePtr& entry) {
    // v4：停止策略归属到每个程序——同一个规则里 A 程序可以保持运行，
    // B 程序关闭，C 程序触发自定义动作。逐程序按各自策略执行。
    // 候选进程按"程序路径"查找，而不是只按规则 ID 查找。
    // 多条规则共享同一个程序时，进程归最初启动它的规则所有；
    // 若只按规则 ID 查找，最后一个规则断开时就找不到该进程，程序会残留。
    std::vector<OwnedProcess> closeCandidates;   // 待关闭进程（跨程序按 PID 去重）
    std::vector<int> closeGrace;                 // 与 closeCandidates 对齐：该程序自己的宽限期
    std::vector<bool> closeForce;                // 与 closeCandidates 对齐：该程序是否强制结束

    for (const auto& app : entry->config.applicationsOf(ChainPhase::Start)) {
        if (!app.enabled) continue;   // 条目级禁用：断开时也不对其执行停止策略
        const auto& policy = app.disconnect;
        switch (policy.action) {
        case DisconnectAction::KeepRunning:
        case DisconnectAction::NoAction:
            break;
        case DisconnectAction::CustomAction: {
            if (policy.customApplicationId.empty()) break;
            const uint64_t gen = entry->generation;
            const std::wstring ruleId = entry->config.id;
            const std::wstring appId = policy.customApplicationId;
            auto fire = [this, gen, ruleId, appId] {
                {
                    std::lock_guard<std::mutex> lk(mu_);
                    if (gen != generation_) return;
                }
                // CustomAction：按 customApplicationId 指定的路径启动程序。
                ApplicationConfig app;
                app.id = appId;
                app.name = utils::FileNameOf(appId);
                app.path = appId;
                HL_LOG(2, EventType::Info, L"", ruleId, L"Custom action", app.path);
                LaunchResult result = ProcessLauncher::launch(app);
                if (result.success) {
                    OwnedProcess owned;
                    owned.ruleId = ruleId;
                    owned.applicationId = app.id;
                    owned.pid = result.pid;
                    owned.creationTime = result.creationTime;
                    owned.executablePath = app.path;
                    owned.launchTime = utils::Now();
                    ProcessManager::instance().registerProcess(owned);
                }
            };
            if (policy.customDelayMs > 0)
                Debouncer::instance().schedule(policy.customDelayMs, std::move(fire));
            else
                fire();
            break;
        }
        case DisconnectAction::CloseApplication: {
            // 「执行前询问」：条目被标记 askUser 时，关闭前先征求用户同意。
            // 拒绝 / 超时 / 弹窗失败 → 跳过整个程序的关闭（安全侧保留运行）。
            if (app.askUser) {
                if (!UserPrompt::confirmLocalized(
                        L"PlugOrbit: Close app confirmation",
                        L"Device disconnected. Close app \"" + app.name + L"\"?\n" + app.path,
                        L"PlugOrbit：关闭程序确认",
                        L"设备已断开。关闭程序「" + app.name + L"」？\n" + app.path,
                        60000, actionCancelEvent())) {
                    HL_LOG(2, EventType::Info, L"", entry->config.id, L"Close app",
                           app.name + L" close cancelled (user declined)");
                    break;
                }
            }
            for (const auto& proc : ProcessManager::instance().findByExe(app.path)) {
                bool dup = false;
                for (const auto& c : closeCandidates) {
                    if (c.pid == proc.pid) { dup = true; break; }
                }
                if (!dup) {
                    closeCandidates.push_back(proc);
                    closeGrace.push_back(policy.gracePeriodMs);
                    closeForce.push_back(policy.forceTerminate);
                }
            }
            break;
        }
        }
    }

    for (size_t i = 0; i < closeCandidates.size(); ++i) {
        const auto& proc = closeCandidates[i];
        if (!ProcessCoordinator::instance().canClose(proc.executablePath)) {
            HL_LOG(2, EventType::Info, L"", entry->config.id, L"Close app",
                   L"Other rules still need this app; close skipped");
            continue;
        }
        bool ok = ProcessTerminator::closeOwned(proc, closeGrace[i], closeForce[i]);
        ProcessManager::instance().unregisterByPid(proc.pid);
        HL_LOG(2, EventType::AppClosed, L"", entry->config.id, L"Close app",
               utils::FileNameOf(proc.executablePath) + (ok ? L" closed" : L" close failed"));
    }
    restoreAudioSnapshots(entry);
}

// 最小快照恢复（R5 第一步）：规则断开时，把它拥有且未被用户手动改过的音频资源恢复原值。
// 仅当「当前值 == 我们设的值」才恢复——用户手动改过就放弃所有权（保留用户意图）。
void RuleEngine::restoreAudioSnapshots(const RulePtr& entry) {
    auto& snap = ResourceSnapshot::instance();
    const std::wstring& ruleId = entry->config.id;

    // 1) 默认播放/录音设备
    for (const auto& kv : { std::make_pair(L"audio.default.render", true),
                            std::make_pair(L"audio.default.capture", false) }) {
        if (!snap.ownedBy(kv.first, ruleId)) continue;
        const std::wstring current = AudioControl::defaultEndpointId(kv.second);
        const std::wstring target = snap.restoreValue(kv.first, ruleId, current);
        if (target.empty()) continue;   // 用户手动改过（或无可恢复值）
        std::wstring err;
        if (AudioControl::setDefaultEndpoint(target, kv.second, err)) {
            HL_LOG(2, EventType::Info, L"", ruleId, L"Audio restore",
                   std::wstring(L"Restored default audio endpoint (")
                       + (kv.second ? L"render" : L"capture") + L"): " + target);
        } else {
            HL_LOG(1, EventType::Warning, L"", ruleId, L"Audio restore",
                   L"Restore default audio endpoint failed: " + err);
        }
    }

    // 2) 音量/静音（按「设过低或设过静音」的端点恢复，通过规则 ActionSteps 的字段推导）
    //    注意：快照表只保存 resourceKey -> before/applied，需按规则重新枚举它设过的端点：
    //    从规则动作链里收集 audioEndpointId（带 AUDIO\ 前缀的要剥掉）。
    std::set<std::wstring> endpoints;
    auto collectVol = [&](ChainPhase phase) {
    for (const auto& step : entry->config.actionsOf(phase)) {
        if (step.kind != ActionStepKind::SetAudioVolume) continue;
        std::wstring ep = step.audioEndpointId;
        if (ep.rfind(L"AUDIO\\", 0) == 0) ep = ep.substr(6);
        if (!ep.empty()) endpoints.insert(ep);
    }
    };
    collectVol(ChainPhase::Start);
    collectVol(ChainPhase::Stop);
    for (const auto& ep : endpoints) {
        const std::wstring volKey = L"audio.volume.render:" + ep;
        // 音量：先读当前，与 applied 比较
        float cur = 0.f;
        if (AudioControl::getVolume(ep, cur)) {
            const int curPct = static_cast<int>(cur * 100.f + 0.5f);
            const std::wstring before = snap.restoreValue(volKey, ruleId, std::to_wstring(curPct));
            if (!before.empty()) {
                // 快照值来自运行时，异常字符串不得抛到动作线程（否则 std::terminate）
                int beforePct = 0;
                try { beforePct = std::max(0, std::min(100, std::stoi(before))); }
                catch (...) { beforePct = 0; }
                if (AudioControl::setVolume(ep, beforePct / 100.f)) {
                    HL_LOG(2, EventType::Info, L"", ruleId, L"Audio restore",
                           L"Restored audio volume to " + std::to_wstring(beforePct) + L"%: " + ep);
                }
            }
        }
        // 静音
        bool curMuted = false;
        if (AudioControl::getMute(ep, curMuted)) {
            const std::wstring muteKey = L"audio.mute:" + ep;
            const std::wstring before = snap.restoreValue(muteKey, ruleId, curMuted ? L"1" : L"0");
            if (!before.empty()) {
                const bool restoreMute = (before == L"1");
                if (AudioControl::setMute(ep, restoreMute)) {
                    HL_LOG(2, EventType::Info, L"", ruleId, L"Audio restore",
                           std::wstring(L"Restored audio mute=") + (restoreMute ? L"1" : L"0") + L": " + ep);
                }
            }
        }
    }
    snap.releaseAllForRule(ruleId);
}

void RuleEngine::evaluateRule(const std::wstring& ruleId, bool manual) {
    RulePtr target;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = rules_.find(ruleId);
        if (it == rules_.end()) return;
        target = it->second;
    }
    bool met = evaluateConditions(target->config);
    if (manual && !met) {
        // 手动测试：忽略条件执行一次；需求声明/释放成对，避免协调状态泄漏。
        target->machine->tryBeginExecution();
        for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().declareNeed(ruleId, app.path);
        target->machine->beginDelay();
        target->machine->setDelayToken(1);
        if (target->machine->beginExecute(1)) {
            // 手动测试与自然触发同口径登记（触发计数 + rule.triggered 历史记录）：
            // 动作真实执行了，缺记录会让执行历史看不到这次执行的入口。
            recordTrigger(target);
            // 手动测试在 IPC 会话线程上同步执行：此前会阻塞整个会话（含确认框最长 60s），
            // 且期间同一客户端的所有其它请求全部排队。改为投递到动作线程，立即返回。
            // 注意：releaseNeed 与 markUnmatched 必须跟 execute 放在同一个动作里，
            // 否则动作线程里的 markError() 会在规则已被打回 Waiting 之后把状态改成
            // Error（永久卡死）。状态机迁移与副作用保持同一线程内的先后顺序。
            const bool queued = enqueueAction(target->generation, [this, target, ruleId, gen = target->generation] {
                executeChain(target, ChainPhase::Start, gen);
                target->machine->markActive();
                for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
                    ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
                target->machine->markUnmatched();
            });
            if (queued) return;   // 已交给动作线程收尾
        }
        for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
        target->machine->markUnmatched();
        return;
    }
    if (met && !target->needsMet) applyMatched(target);
    else if (!met && target->needsMet) applyUnmatched(target);
}

/// <summary>
/// 规则联动入口（动作链 TriggerRule）：在动作线程上排队执行目标规则一次，
/// 忽略目标规则自身条件（与手动测试同一语义）。
/// 与 evaluateRule(id, true) 的区别：把触发链祖先传给目标规则的动作链，
/// 用于识别 A→B→A 循环并限制最大链深（见 executeActionSteps）。
/// </summary>
void RuleEngine::triggerRuleFromChain(const std::wstring& ruleId,
                                       std::vector<std::wstring> ancestors) {
    RulePtr target;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = rules_.find(ruleId);
        if (it == rules_.end()) {
            HL_LOG(1, EventType::Error, L"", L"", L"Action chain",
                   L"Trigger rule not found: " + ruleId);
            return;
        }
        if (!it->second->config.enabled) {
            HL_LOG(2, EventType::Info, L"", ruleId, L"Action chain",
                   L"Target rule is disabled; skipped");
            return;
        }
        target = it->second;
    }
    if (!target->machine->tryBeginExecution()) return;
    for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
        ProcessCoordinator::instance().declareNeed(ruleId, app.path);
    target->machine->beginDelay();
    target->machine->setDelayToken(1);
    if (!target->machine->beginExecute(1)) {
        for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
        target->machine->markUnmatched();
        return;
    }
    const uint64_t gen = target->generation;
    const bool queued = enqueueAction(gen, [this, target, ruleId, gen, ancestors] {
        executeChain(target, ChainPhase::Start, gen, std::move(ancestors));
        target->machine->markActive();
        for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
        target->machine->markUnmatched();
    });
    if (!queued) {
        for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
            ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
        target->machine->markUnmatched();
    }
}

void RuleEngine::setRuleEnabled(const std::wstring& ruleId, bool enabled) {
    RulePtr target;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = rules_.find(ruleId);
        if (it == rules_.end()) return;
        it->second->config.enabled = enabled;
        target = it->second;
    }
    if (enabled) {
        target->machine->enable();
        return;
    }
    target->machine->disable();
    // 禁用必须一并作废尚未到期的启动延迟与重连宽限定时器：
    // 否则禁用后延迟任务仍会启动程序、宽限定时器仍会执行断开动作。
    // 同理取消持续满足周期的 rearm 定时器，否则禁用后仍会周期触发。
    uint64_t cancelDelay = 0, cancelDisconnect = 0, cancelRearm = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        target->needsMet = false;
        cancelDelay = target->delayToken;
        cancelDisconnect = target->disconnectToken;
        cancelRearm = target->rearmToken;
        target->delayToken = 0;
        target->disconnectToken = 0;
        target->rearmToken = 0;
    }
    if (cancelDelay != 0) Debouncer::instance().cancel(cancelDelay);
    if (cancelDisconnect != 0) Debouncer::instance().cancel(cancelDisconnect);
    if (cancelRearm != 0) Debouncer::instance().cancel(cancelRearm);
    target->machine->setDelayToken(0);
    // 禁用等同于一次断开：必须释放需求声明，否则协调器会一直认为该程序仍被需要，
    // 导致其它规则断开时无法关闭它。
    for (const auto& app : target->config.applicationsOf(ChainPhase::Start))
        ProcessCoordinator::instance().releaseNeed(target->config.id, app.path);
    // 与 applyUnmatched 同理：断开策略与服务停止可能弹确认框（最长 60s），
    // 不能堵住 IPC 会话线程（rule.disable 的响应会一起被拖住）。
    enqueueAction(target->generation, [this, target] {
        executeChain(target, ChainPhase::Stop, target->generation);
    });
}

void RuleEngine::setPaused(bool paused) {
    std::lock_guard<std::mutex> lk(mu_);
    paused_ = paused;
}

RuleStatus RuleEngine::statusOf(const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = rules_.find(ruleId);
    return it == rules_.end() ? RuleStatus::Disabled : it->second->machine->status();
}

void RuleEngine::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        rules_.clear();
        ++generation_;
    }
    stopActionThread();
}

void RuleEngine::stopActionThread() {
    // 停止动作线程。若它正阻塞在确认框等待上（最长 60s），先置位取消事件
    // 让 confirm 立刻返回拒绝，再 join —— 否则退出流程会被拖住一分钟。
    {
        std::lock_guard<std::mutex> lk(actionMu_);
        actionStopping_ = true;
        actionQueue_.clear();
    }
    if (cancelEvent_) ::SetEvent(cancelEvent_);
    actionCv_.notify_all();
    // 不能持 actionMu_ 做 join：执行线程收尾时还要获取 actionMu_/mu_。
    if (actionThread_.joinable()) actionThread_.join();
    if (cancelEvent_) { ::CloseHandle(cancelEvent_); cancelEvent_ = nullptr; }
}

} // namespace hl
