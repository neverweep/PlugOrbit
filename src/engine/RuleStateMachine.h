#pragma once
// 单条规则的状态机：Disabled → Waiting → Matched → Delaying → Executing → Active → Waiting
// 防止重复触发、重复启动、延迟过程中条件失效仍启动。
#include "Types.h"
#include <mutex>
#include <functional>

namespace hl {

class RuleStateMachine {
public:
    explicit RuleStateMachine(const std::wstring& ruleId) : ruleId_(ruleId) {}

    RuleStatus status() const;

    // 尝试开始一次执行流程；仅当处于 Waiting/Matched 时成功。
    bool tryBeginExecution();
    // 进入延迟阶段，返回 false 表示状态冲突。
    bool beginDelay();
    // 延迟完成，准备执行。若 token 已失效（条件变化/取消）返回 false。
    bool beginExecute(uint64_t delayToken);
    // 执行完成
    void markActive();
    // 执行失败
    void markError();
    // 条件不再满足，回到 Waiting
    void markUnmatched();
    // v6 rearm（条件持续满足期间的周期重执行）：Active -> Waiting 的受控回退。
    // 仅当当前处于 Active 时成功（其余状态返回 false，保持既有语义）。
    // 与 markUnmatched 的区别：不触发「断开」语义，只是允许规则在同一轮重新匹配。
    bool beginRearm();
    // 禁用/启用
    void disable();
    void enable();

    // 当前延迟 token（用于取消）
    uint64_t delayToken() const;
    void setDelayToken(uint64_t token);

    std::wstring ruleId() const { return ruleId_; }

    // 状态变化通知
    void setOnChanged(std::function<void(RuleStatus, RuleStatus)> cb) { onChanged_ = cb; }

private:
    mutable std::mutex mu_;
    std::wstring ruleId_;
    RuleStatus status_ = RuleStatus::Waiting;
    uint64_t delayToken_ = 0;
    std::function<void(RuleStatus, RuleStatus)> onChanged_;

    void transition(RuleStatus to);
};

// 纯函数：条件求值（供规则引擎与测试使用）
bool evaluateConditionGroup(const ConditionGroup& group,
                            const std::function<bool(const std::wstring&, ConditionState)>& deviceState);

} // namespace hl
