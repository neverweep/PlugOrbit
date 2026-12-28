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
    /// <summary>动作结果汇聚点。action 为动作名（如 "Launch app"/"Action chain"/"Service"），
    /// 写入执行历史记录；message 为结果详情。</summary>
    void setResult(const std::wstring& ruleId, bool success, const std::wstring& message,
                   const std::wstring& action = L"");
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
