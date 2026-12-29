#include "DeviceRegistry.h"
#include <algorithm>
#include <unordered_set>

namespace hl {

namespace {

// 实质变化判定：身份字段、连接状态、忽略标记或属性快照发生变化才需要通知订阅者。
// lastSeen 与 stableCount 属于周期性心跳数据，单独变化不触发广播，避免上层每轮全量刷新。
bool sameIdentity(const DeviceIdentity& a, const DeviceIdentity& b) {
    return a.id == b.id && a.physicalId == b.physicalId && a.instanceId == b.instanceId &&
           a.hardwareId == b.hardwareId && a.interfacePath == b.interfacePath &&
           a.friendlyName == b.friendlyName && a.serial == b.serial &&
           a.vid == b.vid && a.pid == b.pid && a.type == b.type &&
           a.description == b.description;
}

bool substantiveChange(const DeviceInfo& a, const DeviceInfo& b) {
    return !sameIdentity(a.identity, b.identity) || a.state != b.state ||
           a.ignored != b.ignored || a.attributes != b.attributes;
}

} // namespace

DeviceRegistry& DeviceRegistry::instance() {
    static DeviceRegistry inst;
    return inst;
}

DeviceInfo DeviceRegistry::upsert(const DeviceInfo& device) {
    std::function<void(const DeviceInfo&)> cb;
    DeviceInfo result = device;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = devices_.find(device.identity.id);
        bool notify = false;
        if (it != devices_.end()) {
            // 保留已有的忽略标记与稳定计数
            result.ignored = it->second.ignored;
            if (device.state == it->second.state) {
                result.stableCount = it->second.stableCount + 1;
            } else {
                result.stableCount = 1;
            }
            notify = substantiveChange(it->second, result);
            it->second = result;
        } else {
            result.stableCount = 1;
            devices_[result.identity.id] = result;
            notify = true;   // 首次入库属于新增设备，需要通知
        }
        if (notify) cb = onChanged_;
    }
    if (cb) cb(result);
    return result;
}

DeviceInfo DeviceRegistry::setConnected(const DeviceIdentity& identity, bool connected) {
    DeviceInfo d;
    d.identity = identity;
    d.state = connected ? DeviceState::Connected : DeviceState::Disconnected;
    return upsert(d);
}

bool DeviceRegistry::get(const std::wstring& id, DeviceInfo& out) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = devices_.find(id);
    if (it == devices_.end()) return false;
    out = it->second;
    return true;
}

bool DeviceRegistry::isConnected(const std::wstring& id) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = devices_.find(id);
    return it != devices_.end() && it->second.state == DeviceState::Connected;
}

bool DeviceRegistry::isPhysicalConnected(const std::wstring& physicalId) const {
    if (physicalId.empty()) return false;
    std::lock_guard<std::mutex> lk(mu_);
    for (const auto& kv : devices_) {
        if (kv.second.identity.physicalId == physicalId &&
            kv.second.state == DeviceState::Connected) {
            return true;
        }
    }
    return false;
}

std::vector<DeviceInfo> DeviceRegistry::list(DeviceType type) const {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<DeviceInfo> out;
    for (const auto& kv : devices_) {
        if (type == DeviceType::Unknown || kv.second.identity.type == type) {
            out.push_back(kv.second);
        }
    }
    return out;
}

size_t DeviceRegistry::connectedCount() const {
    std::lock_guard<std::mutex> lk(mu_);
    std::unordered_set<std::wstring> seenPhysical;
    size_t count = 0;
    for (const auto& kv : devices_) {
        if (kv.second.state != DeviceState::Connected) continue;
        const auto& pid = kv.second.identity.physicalId;
        if (!pid.empty() && !seenPhysical.insert(pid).second) continue;
        ++count;
    }
    return count;
}

void DeviceRegistry::setIgnored(const std::wstring& id, bool ignored) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = devices_.find(id);
    if (it != devices_.end()) it->second.ignored = ignored;
}

void DeviceRegistry::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    devices_.clear();
}

size_t DeviceRegistry::removeIf(const std::function<bool(const DeviceInfo&)>& pred) {
    std::vector<DeviceInfo> gone;
    {
        std::lock_guard<std::mutex> lk(mu_);
        for (auto it = devices_.begin(); it != devices_.end();) {
            // 用户主动忽略的条目永不清理（保留用户的隐匿选择）
            if (it->second.ignored) { ++it; continue; }
            if (pred(it->second)) {
                gone.push_back(it->second);
                it = devices_.erase(it);
            } else {
                ++it;
            }
        }
    }
    // 通知在锁外逐条回调（删除前快照），避免回调内再进注册表死锁
    for (const auto& d : gone) { if (onChanged_) onChanged_(d); }
    return gone.size();
}

} // namespace hl
