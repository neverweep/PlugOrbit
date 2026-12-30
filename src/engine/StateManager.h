#pragma once
// 运行状态管理：规则状态、最近执行结果、监控暂停状态。
#include "Types.h"
#include <functional>
#include <mutex>
#include <string>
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

    // ---- 持久化（R4）----
    // 设置状态文件所在目录（通常 = 配置目录）；空串 = 不持久化（测试/未初始化场景）。
    // 文件为 runtime-state.json：保存各规则的 lastResult/executeCount/lastExecuted
    // 与暂停标记。损坏/缺失一律按空状态处理（不阻断启动）。
    void setPersistDirectory(const std::wstring& dir);
    std::wstring persistFile() const;
    // 从持久化文件恢复；返回恢复的规则条数（0 = 无文件/损坏）。
    int loadFromDisk();
    // 写盘（原子替换：tmp + rename）。失败静默（运行状态丢失可接受）。
    void saveToDisk() const;

    RuleRuntimeState state(const std::wstring& ruleId) const;
    void update(const std::wstring& ruleId, const RuleRuntimeState& state);
    void setStatus(const std::wstring& ruleId, RuleStatus status);
    /// <summary>动作结果汇聚点。action 为动作名（如 "Launch app"/"Action chain"/"Service"），
    /// 写入执行历史记录；message 为结果详情。</summary>
    void setResult(const std::wstring& ruleId, bool success, const std::wstring& message,
                   const std::wstring& action = L"");
    /// <summary>动作结果观察者（审计 1.11）：每次 setResult 触发，供通知聚合器统计。</summary>
    using ResultObserver = std::function<void(const std::wstring&, bool,
                                              const std::wstring&, const std::wstring&)>;
    void setResultObserver(ResultObserver cb);
    void clear();

    bool monitoringPaused() const { return paused_; }
    void setMonitoringPaused(bool p);

    // ---- 触发计数（maxTriggers 用，跨重启保留；R4）----
    uint64_t triggerCount(const std::wstring& ruleId) const;
    void setTriggerCount(const std::wstring& ruleId, uint64_t count);
    void bumpTriggerCount(const std::wstring& ruleId);
    void clearTriggerCounts();

private:
    StateManager() = default;
    StateManager(const StateManager&) = delete;
    StateManager& operator=(const StateManager&) = delete;

    mutable std::mutex mu_;
    std::unordered_map<std::wstring, RuleRuntimeState> states_;
    std::unordered_map<std::wstring, uint64_t> triggerCounts_;
    bool paused_ = false;
    std::wstring persistDir_;         // 空 = 不持久化
    ResultObserver resultObserver_;   // 动作结果观察者（锁内拷贝，锁外调用）
};

} // namespace hl
