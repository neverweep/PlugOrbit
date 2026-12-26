#include "ProcessManager.h"
#include "ProcessDetector.h"
#include "Utils.h"
#include <algorithm>

namespace hl {

ProcessManager& ProcessManager::instance() {
    static ProcessManager inst;
    return inst;
}

void ProcessManager::registerProcess(const OwnedProcess& proc) {
    std::lock_guard<std::mutex> lk(mu_);
    owned_.push_back(proc);
}

void ProcessManager::unregisterByPid(DWORD pid) {
    std::lock_guard<std::mutex> lk(mu_);
    owned_.erase(std::remove_if(owned_.begin(), owned_.end(),
        [pid](const OwnedProcess& p) { return p.pid == pid; }), owned_.end());
}

std::vector<OwnedProcess> ProcessManager::findByExe(const std::wstring& exePath) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::wstring target = utils::ToLower(exePath);
    std::vector<OwnedProcess> out;
    for (const auto& p : owned_) {
        if (utils::ToLower(p.executablePath) == target) out.push_back(p);
    }
    return out;
}

std::vector<OwnedProcess> ProcessManager::findByRule(const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<OwnedProcess> out;
    for (const auto& p : owned_) if (p.ruleId == ruleId) out.push_back(p);
    return out;
}

std::vector<OwnedProcess> ProcessManager::all() const {
    std::lock_guard<std::mutex> lk(mu_);
    return owned_;
}

void ProcessManager::pruneDead() {
    std::lock_guard<std::mutex> lk(mu_);
    owned_.erase(std::remove_if(owned_.begin(), owned_.end(),
        [](const OwnedProcess& p) { return !ProcessDetector::isSameProcess(p.pid, p.creationTime); }),
        owned_.end());
}

size_t ProcessManager::count() const {
    std::lock_guard<std::mutex> lk(mu_);
    return owned_.size();
}

} // namespace hl
