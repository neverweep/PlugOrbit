#pragma once
// 规则执行结果聚合（审计 1.11）：把一次启动链中所有 StateManager::setResult
// 调用汇总成一条 RunOutcome，供 Windows 通知决策使用。
//
// 并行 stage 的动作在不同线程调用 setResult，因此内部加锁；
// 按 ruleId 分桶，支持规则联动（TriggerRule）嵌套执行时互不干扰。
#include "NotificationPolicy.h"
#include <mutex>
#include <string>
#include <unordered_map>

namespace hl {

class RunResultAggregator {
public:
    static RunResultAggregator& instance();

    /// <summary>开始一轮执行：重置该规则的结果计数。</summary>
    void begin(const std::wstring& ruleId) {
        std::lock_guard<std::mutex> lk(mu_);
        running_[ruleId] = RunOutcome{};
    }

    /// <summary>记录一个动作结果（由 StateManager::setResult 观察者调用）。</summary>
    void record(const std::wstring& ruleId, bool success) {
        std::lock_guard<std::mutex> lk(mu_);
        auto& o = running_[ruleId];
        if (success) ++o.successCount;
        else ++o.failureCount;
    }

    /// <summary>结束一轮执行并取出结果；无 begin 时返回空结果。</summary>
    RunOutcome finish(const std::wstring& ruleId) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = running_.find(ruleId);
        if (it == running_.end()) return {};
        const RunOutcome o = it->second;
        running_.erase(it);
        return o;
    }

private:
    RunResultAggregator() = default;
    RunResultAggregator(const RunResultAggregator&) = delete;
    RunResultAggregator& operator=(const RunResultAggregator&) = delete;

    std::mutex mu_;
    std::unordered_map<std::wstring, RunOutcome> running_;
};

} // namespace hl
