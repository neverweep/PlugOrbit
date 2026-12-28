#include "ResourceSnapshot.h"

namespace hl {

ResourceSnapshot& ResourceSnapshot::instance() {
    static ResourceSnapshot inst;
    return inst;
}

void ResourceSnapshot::recordBefore(const std::wstring& resourceKey, const std::wstring& ruleId,
                                    const std::wstring& beforeValue) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    // 已存在且属于同一规则 → 保留首次 before（"进入前"的原值才是恢复目标）
    if (it != entries_.end() && it->second.ruleId == ruleId) return;
    // 新拥有者接管：旧拥有者的快照作废（覆盖为新的 before）
    entries_[resourceKey] = Entry{ ruleId, beforeValue, std::wstring() };
}

void ResourceSnapshot::recordApplied(const std::wstring& resourceKey, const std::wstring& ruleId,
                                     const std::wstring& appliedValue) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    if (it == entries_.end() || it->second.ruleId != ruleId) {
        // 未记录 before（例如调用方漏了）：仍登记所有权，before 留空（不恢复）
        entries_[resourceKey] = Entry{ ruleId, std::wstring(), appliedValue };
        return;
    }
    it->second.applied = appliedValue;
}

bool ResourceSnapshot::ownedBy(const std::wstring& resourceKey, const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    return it != entries_.end() && it->second.ruleId == ruleId;
}

std::wstring ResourceSnapshot::ownerOf(const std::wstring& resourceKey) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    return it == entries_.end() ? std::wstring() : it->second.ruleId;
}

std::wstring ResourceSnapshot::restoreValue(const std::wstring& resourceKey,
                                            const std::wstring& ruleId,
                                            const std::wstring& currentValue) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    if (it == entries_.end()) return std::wstring();
    if (it->second.ruleId != ruleId) return std::wstring();   // 不是本规则拥有
    // 用户手动改过（current != applied）→ 不覆盖用户意图，放弃所有权
    if (currentValue != it->second.applied) {
        entries_.erase(it);
        return std::wstring();
    }
    std::wstring result = it->second.before;
    entries_.erase(it);   // 恢复后释放所有权（同一原值只恢复一次）
    return result;
}

void ResourceSnapshot::release(const std::wstring& resourceKey, const std::wstring& ruleId) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = entries_.find(resourceKey);
    if (it != entries_.end() && it->second.ruleId == ruleId) entries_.erase(it);
}

void ResourceSnapshot::releaseAllForRule(const std::wstring& ruleId) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = entries_.begin(); it != entries_.end();) {
        if (it->second.ruleId == ruleId) it = entries_.erase(it);
        else ++it;
    }
}

void ResourceSnapshot::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    entries_.clear();
}

size_t ResourceSnapshot::snapshotCount() const {
    std::lock_guard<std::mutex> lk(mu_);
    return entries_.size();
}

} // namespace hl
