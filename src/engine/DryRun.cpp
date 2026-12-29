#include "DryRun.h"
#include "ConditionEval.h"
#include <algorithm>

namespace hl {

// ---------------------------------------------------------------- 动作链摘要（v3）
// 每个启用的步骤输出一行，顺序与执行顺序一致；试运行只读展示，不执行。
std::wstring ActionStepLine(const ActionStep& s, const RuleConfig& rule) {
    switch (s.kind) {
    case ActionStepKind::Wait:
        return L"Wait " + std::to_wstring(std::max(0, s.delayMs)) + L" ms";
    case ActionStepKind::RunApplication: {
        std::wstring label = s.targetApplicationId;
        for (const auto& a : rule.applicationsOf(ChainPhase::Start)) {
            if (a.id == s.targetApplicationId) {
                label = a.name.empty() ? a.path : a.name;
                if (!a.path.empty()) label += L" (" + a.path + L")";
                break;
            }
        }
        return L"Run application " + label;
    }
    case ActionStepKind::KillApplication: {
        // 终止程序（v1.8.1）：与启动程序互为逆操作，目标同源（本规则 applications）
        std::wstring label = s.targetApplicationId;
        for (const auto& a : rule.applicationsOf(ChainPhase::Start)) {
            if (a.id == s.targetApplicationId) {
                label = a.name.empty() ? a.path : a.name;
                if (!a.path.empty()) label += L" (" + a.path + L")";
                break;
            }
        }
        std::wstring text = L"Kill application " + label;
        if (s.killGraceMs > 0) text += L" (grace " + std::to_wstring(s.killGraceMs) + L" ms";
        else text += L" (no grace";
        text += s.forceKill ? L", force)" : L", close only)";
        return text;
    }
    case ActionStepKind::RunService: {
        std::wstring text = std::wstring(s.serviceStart ? L"Start service " : L"Stop service ") +
                            (s.targetServiceName.empty() ? L"<not set>" : s.targetServiceName);
        // v6：等待达到状态（第 6 轮 B，审计 1.6）
        if (s.serviceWaitForState) {
            text += L" (wait until " + std::wstring(s.serviceTargetState == 1 ? L"stopped" : L"running");
            if (s.serviceWaitTimeoutMs > 0) {
                text += L", timeout " + std::to_wstring(s.serviceWaitTimeoutMs) + L" ms";
            }
            text += L")";
        }
        return text;
    }
    case ActionStepKind::SetServiceStartType: {
        const wchar_t* type = s.serviceStartType == 2 ? L"automatic"
                          : s.serviceStartType == 4 ? L"disabled" : L"manual";
        return std::wstring(L"Set start type of service ") +
               (s.targetServiceName.empty() ? L"<not set>" : s.targetServiceName) +
               L" to " + type;
    }
    case ActionStepKind::TriggerRule:
        return L"Trigger rule " + (s.targetRuleId.empty() ? L"<not set>" : s.targetRuleId);
    case ActionStepKind::SetDefaultAudio:
        return std::wstring(L"Set default audio (") + (s.audioRender ? L"render" : L"capture") +
               L"): " + (s.audioEndpointId.empty() ? L"<not set>" : s.audioEndpointId);
    case ActionStepKind::SetAudioVolume: {
        std::wstring t = L"Set audio volume";
        if (s.audioVolumePercent >= 0) t += L" " + std::to_wstring(s.audioVolumePercent) + L"%";
        t += s.audioMute ? L" + mute" : L"";
        return t;
    }
    case ActionStepKind::FileOperation: {
        const wchar_t* verb = s.fileOp == 1 ? L"Copy directory"
                            : s.fileOp == 2 ? L"Move file"
                            : s.fileOp == 3 ? L"Create directory" : L"Copy file";
        std::wstring t = std::wstring(verb) + L": " +
                         (s.fileSource.empty() ? L"<not set>" : s.fileSource) + L" -> " +
                         (s.fileDestination.empty() ? L"<not set>" : s.fileDestination);
        if (s.fileOverwrite) t += L" (overwrite)";
        return t;
    }
    case ActionStepKind::RunCommand:
        return std::wstring(s.usePowerShell ? L"Run PowerShell script: " : L"Run command: ") +
               (s.commandLine.empty() ? L"<empty>" : s.commandLine) +
               (s.workingDirectory.empty() ? L"" : L" (in " + s.workingDirectory + L")") +
               // v6：等待/超时语义标注（试运行只读预览，与执行行为一致）
               (s.waitCompletion
                    ? (L" (wait completion" +
                       (s.timeoutMs > 0 ? L", timeout " + std::to_wstring(s.timeoutMs) + L" ms" : L"") +
                       L")")
                    : L" (fire and forget)");
    }
    return L"Unknown step";
}

namespace {

std::wstring DisconnectText(const DisconnectPolicy& p) {
    switch (p.action) {
    case DisconnectAction::CloseApplication:
        return L"Close app after " + std::to_wstring(p.gracePeriodMs) + L" ms" +
               (p.forceTerminate ? L" (force)" : L"");
    case DisconnectAction::NoAction:
        return L"No action";
    case DisconnectAction::CustomAction:
        return L"Run custom action after " + std::to_wstring(p.customDelayMs) + L" ms";
    case DisconnectAction::KeepRunning:
    default:
        return L"Keep running";
    }
}

// v4：停止策略按程序展示——各程序策略相同的合并显示，不同则逐个列出
std::wstring DisconnectSummary(const std::vector<ApplicationConfig>& apps) {
    // 禁用的程序不参与规则执行，停止策略摘要也应忽略它们
    std::vector<const ApplicationConfig*> active;
    for (const auto& a : apps) if (a.enabled) active.push_back(&a);
    if (active.empty()) return L"Keep running";
    const std::wstring first = DisconnectText(active[0]->disconnect);
    const bool allSame = std::all_of(active.begin(), active.end(),
        [&](const ApplicationConfig* a) { return DisconnectText(a->disconnect) == first; });
    if (allSame) return first;
    std::wstring out;
    for (const auto* a : active) {
        if (!out.empty()) out += L"; ";
        out += (a->name.empty() ? a->path : a->name) + L": " + DisconnectText(a->disconnect);
    }
    return out;
}

ActionPlan PlanApplication(const ApplicationConfig& app, const DryRunContext& ctx) {
    ActionPlan plan;
    plan.appName = app.name.empty() ? app.path : app.name;
    plan.path = app.path;
    plan.delayMs = std::max(0, app.startupDelayMs);

    if (app.path.empty()) {
        plan.action = PlannedAction::MissingPath;
        plan.reason = L"No app path set; cannot launch";
        return plan;
    }

    const bool ownedRunning = std::any_of(ctx.owned.begin(), ctx.owned.end(),
        [&](const OwnedProcess& p) { return p.executablePath == app.path; });
    if (app.instancePolicy == InstancePolicy::SingleInstance && ownedRunning) {
        plan.action = PlannedAction::SingleInstanceSkip;
        plan.reason = L"Owned instance running; skipped (single instance)";
        return plan;
    }

    auto it = ctx.running.find(app.path);
    const bool running = it != ctx.running.end() && it->second != 0;
    if (!running) {
        plan.action = PlannedAction::Launch;
        plan.reason = L"No running instance; will launch";
        if (app.waitForProcess) plan.reason += L" and wait for it to exit";
        return plan;
    }

    switch (app.instancePolicy) {
    case InstancePolicy::Skip:
        plan.action = PlannedAction::SkipAlreadyRunning;
        plan.reason = L"Already running; skipped (skip if running)";
        break;
    case InstancePolicy::Activate:
        plan.action = PlannedAction::ActivateExisting;
        plan.reason = L"Already running; will activate existing window";
        break;
    case InstancePolicy::Ask:
        plan.action = PlannedAction::AskUser;
        plan.reason = L"Already running; would ask user (dry run shows no dialog)";
        break;
    case InstancePolicy::NewInstance:
        plan.action = PlannedAction::Launch;
        plan.reason = L"Already running; will launch a new instance";
        break;
    case InstancePolicy::SingleInstance:
    default:
        plan.action = PlannedAction::SingleInstanceSkip;
        plan.reason = L"Running instance exists; skipped (single instance)";
        break;
    }
    return plan;
}


// 规则级执行策略摘要（试运行只读展示，含当前时间窗是否放行）
std::wstring ExecutionSummaryText(const ExecutionPolicy& ex, std::time_t now) {
    std::wstring out;
    auto append = [&](const std::wstring& part) {
        if (!out.empty()) out += L"; ";
        out += part;
    };
    if (ex.triggerDelayMs > 0)
        append(L"Trigger delay " + std::to_wstring(ex.triggerDelayMs) + L" ms");
    if (ex.cooldownMs > 0)
        append(L"Cooldown " + std::to_wstring(ex.cooldownMs) + L" ms");
    if (ex.reconnectGraceMs > 0)
        append(L"Reconnect grace " + std::to_wstring(ex.reconnectGraceMs) + L" ms");
    if (ex.maxTriggers > 0)
        append(L"Max triggers " + std::to_wstring(ex.maxTriggers) + L")");
    if (ex.timeWindowEnabled) {
        static const wchar_t* dayNames[7] = { L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun" };
        std::wstring days;
        for (int i = 0; i < 7; ++i) {
            if (!DayMatchesMask(ex.daysMask, i)) continue;
            if (!days.empty()) days += L",";
            days += dayNames[i];
        }
        if (days.empty()) days = L"every day";
        append(L"Time window " + days + L" " + FormatHHMM(ex.startMinute) + L"-" + FormatHHMM(ex.endMinute)
               + (InTimeWindow(ex, now) ? L" (currently allowed)" : L" (currently blocked)"));
    }
    return out;
}

RulePlan PlanRule(const RuleConfig& rule, const DryRunContext& ctx,
                  const std::vector<DeviceMeta>& metas) {
    RulePlan plan;
    plan.id = rule.id;
    plan.name = rule.name;
    plan.enabled = rule.enabled;
    plan.disconnectSummary = DisconnectSummary(rule.applicationsOf(ChainPhase::Start));
    plan.executionSummary = ExecutionSummaryText(rule.execution, Clock::to_time_t(Clock::now()));
    plan.delayMs = std::max(0, rule.execution.triggerDelayMs);

    // 设备快照版求值：属性匹配叶子（类别/名称/卷标/SSID 等）与旧设备 Id 叶子共用；
    // 事件源上下文（进程/窗口/定时）随 ctx.source 注入：试运行与规则引擎共用同一求值器。
    plan.conditions = EvaluateConditionGroupDetailed(rule.conditions, ctx.devices, metas, ctx.source);
    // 排除条件单独求值展示；最终 matched = include 满足且 exclude 不命中
    // 排除组全被禁用时求值返回 met=false，不会误否决
    const auto exclusionEval = EvaluateConditionGroupDetailed(rule.exclusions, ctx.devices, metas, ctx.source);
    const bool excludeHit = exclusionEval.met;
    plan.exclusions = exclusionEval;
    plan.matched = plan.conditions.met && !excludeHit;
    if (excludeHit) plan.disconnectSummary = L"Conditions met but vetoed by exclusions; " + plan.disconnectSummary;

    // 统一双链摘要：启动链与停止链的所有程序/服务/动作/流程项都来自同一份链数据。
    auto actionText = [](ServiceActionKind k) -> std::wstring {
        switch (k) {
        case ServiceActionKind::Start: return L"Start";
        case ServiceActionKind::Stop: return L"Stop";
        case ServiceActionKind::None: default: return L"Keep";
        }
    };
    auto describeChain = [&](const ChainConfig& chain, const wchar_t* prefix, bool isStart) {
        for (const auto& it : chain.items) {
            if (!it.enabled) continue;
            const std::wstring stage = L"[Stage " + std::to_wstring(std::max(0, it.stage))
                                     + (chain.parallel ? L", parallel" : L", serial") + L"] ";
            if (it.kind == ChainItemKind::Application) {
                const auto& app = it.app;
                const bool terminate = it.appOp == AppOperation::Terminate;
                if (isStart && !terminate) {
                    plan.actions.push_back(PlanApplication(app, ctx));
                    plan.delayMs = std::max(plan.delayMs, std::max(0, app.startupDelayMs));
                }
                plan.actionStepSummary.push_back(std::wstring(prefix) + L" chain " + stage +
                    (terminate ? L"Terminate app: " : L"App: ") +
                    (app.name.empty() ? app.path : app.name) +
                    (terminate ? L"" : L" (" + DisconnectText(app.disconnect) + L")"));
            } else if (it.kind == ChainItemKind::Service) {
                const auto& s = it.service;
                const auto kind = isStart ? s.connectAction : s.disconnectAction;
                std::wstring label = s.displayName.empty() ? s.name : s.displayName + L"(" + s.name + L")";
                plan.serviceSummary.push_back(label + L": " + actionText(kind));
                plan.actionStepSummary.push_back(std::wstring(prefix) + L" chain " + stage +
                    L"Service: " + label + L" " + actionText(kind));
            } else {
                plan.actionStepSummary.push_back(std::wstring(prefix) + L" chain " + stage +
                                                 ActionStepLine(it.action, rule));
            }
        }
    };
    describeChain(rule.startChain, L"Start", true);
    describeChain(rule.stopChain, L"Stop", false);
    return plan;
}

} // namespace

std::wstring PlannedActionText(PlannedAction action) {
    switch (action) {
    case PlannedAction::Launch: return L"Will launch";
    case PlannedAction::SkipAlreadyRunning: return L"Skip (already running)";
    case PlannedAction::ActivateExisting: return L"Activate existing window";
    case PlannedAction::SingleInstanceSkip: return L"Skip (single instance)";
    case PlannedAction::AskUser: return L"Ask user";
    case PlannedAction::MissingPath: return L"Missing path";
    }
    return L"Unknown";
}

std::vector<RulePlan> BuildDryRunForRules(const std::vector<RuleConfig>& rules,
                                          const DryRunContext& ctx,
                                          const std::vector<DeviceMeta>& metas) {
    std::vector<RulePlan> out;
    out.reserve(rules.size());
    for (const auto& rule : rules) out.push_back(PlanRule(rule, ctx, metas));
    return out;
}

std::vector<RulePlan> BuildDryRun(const Config& cfg, const DryRunContext& ctx) {
    return BuildDryRunForRules(cfg.rules, ctx, cfg.deviceMetas);
}

} // namespace hl
