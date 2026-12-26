#pragma once
// 全局进程协调器：多条规则共享同一程序时，只有所有活动规则都不再需要
// 某个由 Launcher 启动的进程时，才允许执行关闭策略。
// 进程所有权在规则间共享，但绝不接管用户原有进程。
#include "Types.h"
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace hl {

class ProcessCoordinator {
public:
    static ProcessCoordinator& instance();

    // 规则声明需要某个 exe（条件匹配时调用）
    void declareNeed(const std::wstring& ruleId, const std::wstring& exePath);
    // 规则声明不再需要（条件失配/断开时调用）
    void releaseNeed(const std::wstring& ruleId, const std::wstring& exePath);
    // 规则清空所有需求
    void clearRule(const std::wstring& ruleId);

    // 查询某 exe 是否仍被任何活动规则需要
    bool isNeeded(const std::wstring& exePath) const;

    // 判断某个进程是否可安全关闭（无活动规则需要它）
    bool canClose(const std::wstring& exePath) const;

    // 返回仍需要该 exe 的规则列表
    std::vector<std::wstring> needingRules(const std::wstring& exePath) const;

    void clear();

private:
    ProcessCoordinator() = default;
    ProcessCoordinator(const ProcessCoordinator&) = delete;
    ProcessCoordinator& operator=(const ProcessCoordinator&) = delete;

    mutable std::mutex mu_;
    // exe(小写) -> 规则集合
    std::unordered_map<std::wstring, std::unordered_set<std::wstring>> needMap_;
};

} // namespace hl
