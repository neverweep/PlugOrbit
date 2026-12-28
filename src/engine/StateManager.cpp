#include "StateManager.h"
#include "ExecutionHistory.h"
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

void StateManager::setResult(const std::wstring& ruleId, bool success, const std::wstring& message,
                             const std::wstring& action) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& s = states_[ruleId];
        s.lastResultSuccess = success;
        s.lastResultMessage = message;
        s.lastExecuted = utils::Now();
        ++s.executeCount;
    }
    // 结构化执行历史（尽力而为，失败不影响引擎）：
    // setResult 是引擎全部动作结果的汇聚点，在此伴随写入可覆盖启动程序、
    // 动作链、服务动作、断开策略等所有成功/失败路径，无需逐调用点插桩。
    // 规则名由执行历史内部按 Id 反查（本类不依赖 ConfigManager，避免环）。
    ExecutionRecord rec;
    rec.time = utils::Now();
    rec.ruleId = ruleId;
    rec.action = action;
    rec.eventKind = L"action.result";
    rec.success = success;
    rec.detail = message;
    ExecutionHistory::instance().record(rec);
}

void StateManager::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    states_.clear();
}

} // namespace hl
