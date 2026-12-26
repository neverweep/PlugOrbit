#pragma once
// 运行状态管理：规则状态、最近执行结果、监控暂停状态。
#include "Types.h"
#include <mutex>
#include <unordered_map>
#include <vector>

namespace hl {

struct RuleRuntimeState {
    RuleStatus status = RuleStatus::Waiting;
    bool lastResultSuccess = false;
    std::wstring lastResultMessage;
    TimePoint lastExecuted{};
    int executeCount = 0;
};

class StateManager {
public:
    static StateManager& instance();

    RuleRuntimeState state(const std::wstring& ruleId) const;
    void update(const std::wstring& ruleId, const RuleRuntimeState& state);
    void setStatus(const std::wstring& ruleId, RuleStatus status);
    void setResult(const std::wstring& ruleId, bool success, const std::wstring& message);
    void clear();

    bool monitoringPaused() const { return paused_; }
    void setMonitoringPaused(bool p) { paused_ = p; }

private:
    StateManager() = default;
    StateManager(const StateManager&) = delete;
    StateManager& operator=(const StateManager&) = delete;

    mutable std::mutex mu_;
    std::unordered_map<std::wstring, RuleRuntimeState> states_;
    bool paused_ = false;
};

} // namespace hl
