#include "RuleStateMachine.h"
#include "RuleEngine.h"
#include <algorithm>

namespace hl {

int ComputeTriggerDelayMs(const RuleConfig& rule) {
    int delay = std::max(rule.execution.triggerDelayMs, 0);
    // 仅统计启用的程序条目：禁用的程序不会启动，其 startupDelayMs 不应拖慢整条规则。
    for (const auto& app : rule.applicationsOf(ChainPhase::Start)) {
        if (!app.enabled) continue;
        delay = std::max(delay, std::max(app.startupDelayMs, 0));
    }
    return delay;
}

RuleStatus RuleStateMachine::status() const {
    std::lock_guard<std::mutex> lk(mu_);
    return status_;
}

void RuleStateMachine::transition(RuleStatus to) {
    RuleStatus from = status_;
    if (from == to) return;
    status_ = to;
    auto cb = onChanged_;
    (void)from;
    if (cb) cb(from, to);
}

bool RuleStateMachine::tryBeginExecution() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ == RuleStatus::Waiting) {
        transition(RuleStatus::Matched);
        return true;
    }
    return false;
}

bool RuleStateMachine::beginDelay() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ != RuleStatus::Matched) return false;
    transition(RuleStatus::Delaying);
    return true;
}

bool RuleStateMachine::beginExecute(uint64_t delayToken) {
    std::lock_guard<std::mutex> lk(mu_);
    // 延迟过程中条件失效会清空调度 token；token 为 0 或与调度 token 不匹配则拒绝启动
    if (status_ != RuleStatus::Delaying) return false;
    if (delayToken_ == 0 || delayToken != delayToken_) return false;
    transition(RuleStatus::Executing);
    delayToken_ = 0;
    return true;
}

void RuleStateMachine::markActive() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ == RuleStatus::Executing) transition(RuleStatus::Active);
}

void RuleStateMachine::markError() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ == RuleStatus::Disabled) return;   // 已禁用的规则不应被排队动作改写成 Error
    transition(RuleStatus::Error);
}

void RuleStateMachine::markUnmatched() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ == RuleStatus::Disabled) return;
    // Error 也必须能随条件失效回到 Waiting：一次偶发启动失败（如 EXE 被临时占用）
    // 不应把规则永久锁死在 Error —— 否则 tryBeginExecution 永远返回 false，
    // 只能靠重载配置或手动禁用/启用恢复，与事件驱动语义相悖。
    if (status_ != RuleStatus::Waiting) transition(RuleStatus::Waiting);
    delayToken_ = 0;
}

bool RuleStateMachine::beginRearm() {
    std::lock_guard<std::mutex> lk(mu_);
    if (status_ != RuleStatus::Active) return false;
    transition(RuleStatus::Waiting);
    return true;
}

void RuleStateMachine::disable() {
    std::lock_guard<std::mutex> lk(mu_);
    transition(RuleStatus::Disabled);
    delayToken_ = 0;
}

void RuleStateMachine::enable() {
    std::lock_guard<std::mutex> lk(mu_);
    // 从 Error 启用同样恢复为 Waiting，给用户一条明确的手动恢复路径。
    if (status_ == RuleStatus::Disabled || status_ == RuleStatus::Error)
        transition(RuleStatus::Waiting);
}

uint64_t RuleStateMachine::delayToken() const {
    std::lock_guard<std::mutex> lk(mu_);
    return delayToken_;
}

void RuleStateMachine::setDelayToken(uint64_t token) {
    std::lock_guard<std::mutex> lk(mu_);
    delayToken_ = token;
}

// ------------------------------------------------------------------ 条件求值

static bool evaluateState(const std::function<bool(const std::wstring&, ConditionState)>& get,
                          const std::wstring& id, ConditionState state) {
    switch (state) {
    case ConditionState::Connected:
        return get(id, ConditionState::Connected);
    case ConditionState::Disconnected:
        return get(id, ConditionState::Disconnected);
    case ConditionState::AllConnected:
        return get(id, ConditionState::AllConnected);
    case ConditionState::AnyConnected:
        return get(id, ConditionState::AnyConnected);
    case ConditionState::AllDisconnected:
        return get(id, ConditionState::AllDisconnected);
    }
    return false;
}

bool evaluateConditionGroup(const ConditionGroup& group,
                            const std::function<bool(const std::wstring&, ConditionState)>& deviceState) {
    if (group.children.empty()) return false;
    std::vector<bool> results;
    results.reserve(group.children.size());
    for (const auto& node : group.children) {
        if (!node.enabled) continue;   // 条目级禁用：不参与求值
        if (node.isGroup) {
            results.push_back(evaluateConditionGroup(node.group, deviceState));
        } else {
            results.push_back(evaluateState(deviceState, node.deviceId, node.state));
        }
    }
    if (results.empty()) return false;  // 全部子项禁用时不应被 AND 判为成立

    switch (group.logic) {
    case LogicOp::And:
        for (bool r : results) if (!r) return false;
        return true;
    case LogicOp::Or:
        for (bool r : results) if (r) return true;
        return false;
    case LogicOp::Not:
        // NOT 对子结果整体取反
        for (bool r : results) if (!r) return true;
        return false;
    }
    return false;
}

} // namespace hl
