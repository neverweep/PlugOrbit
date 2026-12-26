#include "ProcessCoordinator.h"
#include "Utils.h"
#include <algorithm>

namespace hl {

ProcessCoordinator& ProcessCoordinator::instance() {
    static ProcessCoordinator inst;
    return inst;
}

void ProcessCoordinator::declareNeed(const std::wstring& ruleId, const std::wstring& exePath) {
    std::lock_guard<std::mutex> lk(mu_);
    needMap_[utils::ToLower(exePath)].insert(ruleId);
}

void ProcessCoordinator::releaseNeed(const std::wstring& ruleId, const std::wstring& exePath) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = needMap_.find(utils::ToLower(exePath));
    if (it != needMap_.end()) {
        it->second.erase(ruleId);
        if (it->second.empty()) needMap_.erase(it);
    }
}

void ProcessCoordinator::clearRule(const std::wstring& ruleId) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = needMap_.begin(); it != needMap_.end();) {
        it->second.erase(ruleId);
        if (it->second.empty()) it = needMap_.erase(it);
        else ++it;
    }
}

bool ProcessCoordinator::isNeeded(const std::wstring& exePath) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = needMap_.find(utils::ToLower(exePath));
    return it != needMap_.end() && !it->second.empty();
}

bool ProcessCoordinator::canClose(const std::wstring& exePath) const {
    return !isNeeded(exePath);
}

std::vector<std::wstring> ProcessCoordinator::needingRules(const std::wstring& exePath) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = needMap_.find(utils::ToLower(exePath));
    if (it == needMap_.end()) return {};
    return std::vector<std::wstring>(it->second.begin(), it->second.end());
}

void ProcessCoordinator::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    needMap_.clear();
}

} // namespace hl
