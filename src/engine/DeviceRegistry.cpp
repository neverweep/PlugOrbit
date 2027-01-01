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

// 身份字段择优补全：已有记录优先，空缺处用新到广播补齐（不覆盖更完整的值）。
void mergeIdentityFields(DeviceIdentity& dst, const DeviceIdentity& src) {
    if (dst.physicalId.empty()) dst.physicalId = src.physicalId;
    if (dst.instanceId.empty()) dst.instanceId = src.instanceId;
    if (dst.hardwareId.empty()) dst.hardwareId = src.hardwareId;
    if (dst.interfacePath.empty()) dst.interfacePath = src.interfacePath;
    if (dst.friendlyName.empty()) dst.friendlyName = src.friendlyName;
    if (dst.serial.empty()) dst.serial = src.serial;
    if (dst.vid == 0) dst.vid = src.vid;
    if (dst.pid == 0) dst.pid = src.pid;
    if (dst.description.empty()) dst.description = src.description;
    if (dst.type == DeviceType::Unknown) dst.type = src.type;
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
    // 只切换连接状态，绝不抹掉设备名称、VID/PID、类别属性与忽略标记。
    // 历史实现构造最小 DeviceInfo 后直接 upsert，导致广播到达/移除路径把
    // describe() 刚采集的 friendlyName、attributes 整包覆盖为空：
    //   - UI 设备列表名称变空；
    //   - 断开侧规则条件（如 media=volume / drive_letter / vid_pid）因属性缺失而漏判；
    //   - verifyUsbPnpStates 因设备已是 Connected 不再补全描述，空名长期残留。
    std::function<void(const DeviceInfo&)> cb;
    DeviceInfo result;
    const DeviceState state = connected ? DeviceState::Connected : DeviceState::Disconnected;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = devices_.find(identity.id);
        if (it != devices_.end()) {
            const bool notify = it->second.state != state;
            result = it->second;
            mergeIdentityFields(result.identity, identity);
            result.state = state;
            result.stableCount = it->second.state == state ? it->second.stableCount + 1 : 1;
            it->second = result;
            if (notify) cb = onChanged_;
        } else {
            // 首次出现：按最小身份入库（调用方随后可 upsert 补全），不丢忽略语义
            result.identity = identity;
            result.state = state;
            result.stableCount = 1;
            devices_[result.identity.id] = result;
            cb = onChanged_;
        }
    }
    if (cb) cb(result);
    return result;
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
