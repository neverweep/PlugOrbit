#include "StateManager.h"
#include "Utils.h"

namespace hl {

StateManager& StateManager::instance() {
    static StateManager inst;
    return inst;
}

RuleRuntimeState StateManager::state(const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = states_.find(ruleId);
    return it == states_.end() ? RuleRuntimeState{} : it->second;
}

void StateManager::update(const std::wstring& ruleId, const RuleRuntimeState& state) {
    std::lock_guard<std::mutex> lk(mu_);
    states_[ruleId] = state;
}

void StateManager::setStatus(const std::wstring& ruleId, RuleStatus status) {
    std::lock_guard<std::mutex> lk(mu_);
    states_[ruleId].status = status;
}

void StateManager::setResult(const std::wstring& ruleId, bool success, const std::wstring& message) {
    std::lock_guard<std::mutex> lk(mu_);
    auto& s = states_[ruleId];
    s.lastResultSuccess = success;
    s.lastResultMessage = message;
    s.lastExecuted = utils::Now();
    ++s.executeCount;
}

void StateManager::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    states_.clear();
}

} // namespace hl
