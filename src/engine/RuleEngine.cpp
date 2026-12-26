#include "RuleEngine.h"
#include "ConditionEval.h"
#include "RuleStateMachine.h"
#include "DeviceRegistry.h"
#include "ConfigManager.h"
#include "ModelJson.h"
#include "StateManager.h"
#include "Debouncer.h"
#include "Logger.h"
#include "ProcessDetector.h"
#include "ProcessLauncher.h"
#include "ProcessTerminator.h"
#include "ProcessManager.h"
#include "ProcessCoordinator.h"
#include "ServiceManager.h"
#include "UserPrompt.h"   // 「执行前询问」：确认框经独立 Prompt.exe 弹出
#include "Utils.h"
#include <algorithm>
#include <chrono>
#include <optional>

namespace hl {

RuleEngine& RuleEngine::instance() {
    static RuleEngine inst;
    return inst;
}

void RuleEngine::initialize(const Config& config) {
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
    const auto initMetas = ConfigManager::instance().snapshot().deviceMetas;
    for (auto& kv : rules_) {
        if (!kv.second->config.enabled) continue;
        if (!evaluateConditions(kv.second->config, initDevices, initMetas)) continue;
        for (const auto& app : kv.second->config.applications)
            ProcessCoordinator::instance().declareNeed(kv.second->config.id, app.path);
    }
}

bool RuleEngine::evaluateConditions(const RuleConfig& rule) const {
    // 单条求值入口：内部取一次快照（evaluateAll 走下面的批量重载，
    // 整轮只取一次设备列表与元数据快照，避免每条规则重复深拷贝）。
    const auto devices = DeviceRegistry::instance().list();
    const auto metas = ConfigManager::instance().snapshot().deviceMetas;
    return EvaluateRuleConditions(rule, devices, metas);
}

bool RuleEngine::evaluateConditions(const RuleConfig& rule,
                                    const std::vector<DeviceInfo>& devices,
                                    const std::vector<DeviceMeta>& metas) const {
    // 与试运行共用同一求值器：设备 Id、分组、属性匹配（类别/名称/卷标/SSID 等）
    // 语义完全一致，避免"实际触发用一套规则、试运行显示另一套"的漂移。
    // 规则语义：Include 组满足 且 Exclude 组（默认 OR）不命中。
    return EvaluateRuleConditions(rule, devices, metas);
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
        const auto metas = ConfigManager::instance().snapshot().deviceMetas;

        // 启动初轮：按每条规则条件上的启动策略，逐规则剔除「仅建立快照 / 当作刚插入」
        // 的已连接设备（视为尚未到达）。同一台设备在不同规则可设不同策略，因此
        // 抑制是规则级的，而不是全局设备集合。
        auto suppressedForRule = [&](const RuleConfig& rule) {
            std::vector<std::wstring> out;
            for (const auto& d : devices) {
                if (d.state != DeviceState::Connected) continue;
                const auto p = ResolveStartupPolicyForRule(rule, d.identity.id, metas);
                if (p == StartupDevicePolicy::Snapshot || p == StartupDevicePolicy::Normal) {
                    out.push_back(d.identity.id);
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

        for (auto& kv : rules_) {
            RulePtr& e = kv.second;
            if (!e->config.enabled) continue;
            if (!isReplayForRule(e->config)) continue;
            auto ruleDevices = devices;
            if (initial) {
                const auto suppressed = suppressedForRule(e->config);
                if (!suppressed.empty()) {
                    ruleDevices.erase(std::remove_if(ruleDevices.begin(), ruleDevices.end(),
                        [&](const DeviceInfo& d) {
                            return std::find(suppressed.begin(), suppressed.end(),
                                             d.identity.id) != suppressed.end();
                        }), ruleDevices.end());
                }
            }
            bool met = evaluateConditions(e->config, ruleDevices, metas);
            if (met && !e->needsMet) toMatch.push_back(e);
            else if (!met && e->needsMet) toUnmatch.push_back(e);
            else if (initial && met) toMatch.push_back(e);
        }
    }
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
    std::lock_guard<std::mutex> lk(mu_);
    entry->triggerCount++;
    entry->lastTrigger = Clock::now();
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
                   entry->triggerCount >= static_cast<uint64_t>(ex.maxTriggers)) {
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
    for (const auto& app : entry->config.applications) {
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
            enqueueAction(gen, [this, entry] {
                // 排队期间条件可能已失效（applyUnmatched 会把状态打回 Waiting）：
                // 只有仍处于 Executing 才执行，避免启动一个既已不再需要的程序。
                if (entry->machine->status() != RuleStatus::Executing) return;
                executeApplications(entry, false);
                executeServiceActions(entry, true);
                entry->machine->markActive();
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
                enqueueAction(gen, [this, entry] {
                    if (entry->machine->status() != RuleStatus::Executing) return;
                    executeApplications(entry, false);
                    executeServiceActions(entry, true);
                    entry->machine->markActive();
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
    }
    entry->machine->setDelayToken(0);
    for (const auto& app : entry->config.applications) {
        ProcessCoordinator::instance().releaseNeed(entry->config.id, app.path);
    }
    // 断开动作（关闭程序 / 停止服务）可能阻塞在确认框上 → 投递到动作线程。
    // 需求声明释放仍在此同步完成（协调器状态必须立刻反映"本规则不再需要"）。
    const uint64_t gen = entry->generation;
    auto fireDisconnect = [this, entry, gen] {
        enqueueAction(gen, [this, entry] {
            applyDisconnectPolicy(entry);
            executeServiceActions(entry, false);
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

void RuleEngine::executeApplications(const RulePtr& entry, bool manual) {
    (void)manual;
    // 一次进程快照服务本规则的全部程序条目（原实现每个程序做一次全量快照）。
    std::optional<ProcessIndex> procIdx;
    for (const auto& app : entry->config.applications) {
        if (!app.enabled) continue;   // 条目级禁用：不启动该程序
        if (!procIdx) procIdx.emplace(ProcessIndex::build());
        ProcessSnapshot detected;
        auto matches = procIdx->findByPath(app.path);
        const bool alreadyRunning = !matches.empty();
        if (alreadyRunning) detected = matches.front();

        if (alreadyRunning) {
            switch (app.instancePolicy) {
            case InstancePolicy::Skip:
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                       app.name + L" already running; skipped (instance policy: Skip)");
                continue;
            case InstancePolicy::Activate:
                ProcessLauncher::activateWindow(detected.pid);
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                       app.name + L" already running; activated its window");
                continue;
            case InstancePolicy::SingleInstance:
                continue;
            case InstancePolicy::Ask:
                continue;
            case InstancePolicy::NewInstance:
                break;
            }
        }

        if (app.instancePolicy == InstancePolicy::SingleInstance) {
            auto owned = ProcessManager::instance().findByExe(app.path);
            if (!owned.empty()) continue;
        }

        // 「执行前询问」：条目被用户标记为 askUser 时，启动前弹确认框。
        // 拒绝 / 超时 / 弹窗失败一律跳过该程序（安全侧不执行）。
        // 运行在规则动作线程（非 Debouncer 线程），等待确认不会阻塞设备防抖。
        if (app.askUser) {
            if (!UserPrompt::confirm(L"PlugOrbit: Launch confirmation",
                    L"Launch app \"" + app.name + L"\"?\n" + app.path,
                    60000, actionCancelEvent())) {
                HL_LOG(2, EventType::Info, L"", entry->config.id, L"Launch app",
                       app.name + L" launch cancelled (user declined)");
                continue;
            }
        }

        LaunchResult result = ProcessLauncher::launch(app);
        if (!result.success) {
            HL_LOG(1, EventType::AppLaunchFailed, L"", entry->config.id, L"Launch app", result.error);
            StateManager::instance().setResult(entry->config.id, false, result.error);
            entry->machine->markError();
            continue;
        }

        OwnedProcess owned;
        owned.ruleId = entry->config.id;
        owned.applicationId = app.id;
        owned.pid = result.pid;
        owned.creationTime = result.creationTime;
        owned.executablePath = app.path;
        owned.launchTime = utils::Now();
        ProcessManager::instance().registerProcess(owned);
        procIdx.reset();   // 新进程已启动：本规则后续条目需重新拍快照才能看到它

        HL_LOG(2, EventType::AppLaunched, L"", entry->config.id, L"Launch app",
               app.name + L" (PID " + std::to_wstring(result.pid) + L")");
        StateManager::instance().setResult(entry->config.id, true, L"Started " + app.name);
    }
    // 清理已退出的登记进程：仅在规则触发时低频执行，避免归属表无限增长。
    ProcessManager::instance().pruneDead();
}

/// <summary>
/// 执行规则的服务动作（onConnect=true 设备插入，false 设备拔出）。
/// 与程序启动共用规则执行线程；控制服务可能触发一次 UAC 提权（合并批次），
/// 由 ServiceManager 兜底，这里只负责记录日志与结果状态。
/// </summary>
void RuleEngine::executeServiceActions(const RulePtr& entry, bool onConnect) {
    std::vector<std::pair<std::wstring, bool>> actions;
    std::vector<std::wstring> labels;      // 与 actions 对齐，用于日志
    for (const auto& s : entry->config.services) {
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
            if (!UserPrompt::confirm(L"PlugOrbit: Service action confirmation", msg, 60000,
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
            StateManager::instance().setResult(entry->config.id, true, detail);
        } else {
            std::wstring detail = actionText + L" failed: " + outcomes[i].detail;
            HL_LOG(1, EventType::Error, L"", entry->config.id, L"Service action", detail);
            StateManager::instance().setResult(entry->config.id, false, detail);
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

    for (const auto& app : entry->config.applications) {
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
                if (!UserPrompt::confirm(L"PlugOrbit: Close app confirmation",
                        L"Device disconnected. Close app \"" + app.name + L"\"?\n" + app.path,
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
        for (const auto& app : target->config.applications)
            ProcessCoordinator::instance().declareNeed(ruleId, app.path);
        target->machine->beginDelay();
        target->machine->setDelayToken(1);
        if (target->machine->beginExecute(1)) {
            // 手动测试在 IPC 会话线程上同步执行：此前会阻塞整个会话（含确认框最长 60s），
            // 且期间同一客户端的所有其它请求全部排队。改为投递到动作线程，立即返回。
            // 注意：releaseNeed 与 markUnmatched 必须跟 execute 放在同一个动作里，
            // 否则动作线程里的 markError() 会在规则已被打回 Waiting 之后把状态改成
            // Error（永久卡死）。状态机迁移与副作用保持同一线程内的先后顺序。
            const bool queued = enqueueAction(target->generation, [this, target, ruleId] {
                executeApplications(target, true);
                executeServiceActions(target, true);
                target->machine->markActive();
                for (const auto& app : target->config.applications)
                    ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
                target->machine->markUnmatched();
            });
            if (queued) return;   // 已交给动作线程收尾
        }
        for (const auto& app : target->config.applications)
            ProcessCoordinator::instance().releaseNeed(ruleId, app.path);
        target->machine->markUnmatched();
        return;
    }
    if (met && !target->needsMet) applyMatched(target);
    else if (!met && target->needsMet) applyUnmatched(target);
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
    uint64_t cancelDelay = 0, cancelDisconnect = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        target->needsMet = false;
        cancelDelay = target->delayToken;
        cancelDisconnect = target->disconnectToken;
        target->delayToken = 0;
        target->disconnectToken = 0;
    }
    if (cancelDelay != 0) Debouncer::instance().cancel(cancelDelay);
    if (cancelDisconnect != 0) Debouncer::instance().cancel(cancelDisconnect);
    target->machine->setDelayToken(0);
    // 禁用等同于一次断开：必须释放需求声明，否则协调器会一直认为该程序仍被需要，
    // 导致其它规则断开时无法关闭它。
    for (const auto& app : target->config.applications)
        ProcessCoordinator::instance().releaseNeed(target->config.id, app.path);
    // 与 applyUnmatched 同理：断开策略与服务停止可能弹确认框（最长 60s），
    // 不能堵住 IPC 会话线程（rule.disable 的响应会一起被拖住）。
    enqueueAction(target->generation, [this, target] {
        applyDisconnectPolicy(target);
        executeServiceActions(target, false);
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
