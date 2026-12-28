#pragma once
// 最小资源快照 / 所有权模型（第 4 轮续，R5 恢复层的第一步）。
//
// 为什么需要它：音频默认设备切换 / 音量设置是「可逆动作」，多规则同时操作
// 同一资源会互相覆盖用户设置。规则拿到的语义：
//   - 动作执行前记下「原值」（before）与「我们设的值」（applied）；
//   - 同一资源只保留一个拥有者（新规则接管时旧规则的所有权失效，旧快照作废）；
//   - 恢复时只有「当前值 == 我们设的值」才还原（用户手动改过就不覆盖用户意图）。
//
// 纯内存 + 纯逻辑，不依赖 daemon / 系统 API，便于单测。
#include <map>
#include <mutex>
#include <string>

namespace hl {

class ResourceSnapshot {
public:
    static ResourceSnapshot& instance();

    // 记录动作执行前的「原值」。同一 (resource, rule) 已存在 before 时不覆盖
    // （同一规则反复执行时，"首次进入前的原值"才是真正要恢复的目标）。
    void recordBefore(const std::wstring& resourceKey, const std::wstring& ruleId,
                      const std::wstring& beforeValue);
    // 记录我们「设下的值」（同时登记所有权：该资源归此规则）。
    void recordApplied(const std::wstring& resourceKey, const std::wstring& ruleId,
                       const std::wstring& appliedValue);
    // 当前资源是否由该规则拥有（用于恢复前确认归属）。
    bool ownedBy(const std::wstring& resourceKey, const std::wstring& ruleId) const;
    // 当前拥有者规则 Id；无主返回空串。
    std::wstring ownerOf(const std::wstring& resourceKey) const;

    // 计算恢复值：仅当 current == applied（用户没手动改）时返回 before（并清所有权）；
    // 否则返回空串（表示不恢复，避免覆盖用户手动更改）。
    std::wstring restoreValue(const std::wstring& resourceKey, const std::wstring& ruleId,
                              const std::wstring& currentValue);

    // 放弃某规则对某资源的所有权（规则禁用 / 配置重载时清掉其快照）。
    void release(const std::wstring& resourceKey, const std::wstring& ruleId);
    void releaseAllForRule(const std::wstring& ruleId);

    // 清空（测试 / daemon 退出）。
    void clear();

    // 诊断：当前记录快照数（测试用）。
    size_t snapshotCount() const;

private:
    ResourceSnapshot() = default;
    ResourceSnapshot(const ResourceSnapshot&) = delete;
    ResourceSnapshot& operator=(const ResourceSnapshot&) = delete;

    struct Entry {
        std::wstring ruleId;       // 拥有者
        std::wstring before;
        std::wstring applied;
    };
    // resourceKey -> Entry（同一资源只保留一个拥有者）
    std::map<std::wstring, Entry> entries_;
    mutable std::mutex mu_;
};

} // namespace hl
