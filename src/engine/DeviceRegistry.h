#pragma once
// 设备注册中心：维护当前设备状态快照，物理设备去重，供规则引擎与 UI 查询。
#include "Types.h"
#include <mutex>
#include <unordered_map>
#include <vector>
#include <functional>

namespace hl {

class DeviceRegistry {
public:
    static DeviceRegistry& instance();

    // 更新或插入设备。返回更新后的设备状态。
    DeviceInfo upsert(const DeviceInfo& device);

    // 标记设备连接状态（若不存在则创建）。
    DeviceInfo setConnected(const DeviceIdentity& identity, bool connected);

    // 查询设备；不存在返回 nullptr 语义（用可选布尔）。
    bool get(const std::wstring& id, DeviceInfo& out) const;

    // 按设备 ID 判断是否连接
    bool isConnected(const std::wstring& id) const;

    // 按物理分组 ID 判断是否任一接口连接（USB 复合设备）
    bool isPhysicalConnected(const std::wstring& physicalId) const;

    // 按类型筛选
    std::vector<DeviceInfo> list(DeviceType type = DeviceType::Unknown) const;

    // 已连接设备数量（按物理设备去重）
    size_t connectedCount() const;

    // 忽略/取消忽略设备
    void setIgnored(const std::wstring& id, bool ignored);

    // 清空
    void clear();

    // 按谓词删除设备（忽略标记为 true 的条目不动）。返回删除数量。
    // v1.8.2.2：清理历史缺陷产生的畸形条目（如字符串解析变体 id）用。
    size_t removeIf(const std::function<bool(const DeviceInfo&)>& pred);

    // 变更通知
    void setOnChanged(std::function<void(const DeviceInfo&)> cb) { onChanged_ = cb; }

private:
    DeviceRegistry() = default;
    DeviceRegistry(const DeviceRegistry&) = delete;
    DeviceRegistry& operator=(const DeviceRegistry&) = delete;

    mutable std::mutex mu_;
    std::unordered_map<std::wstring, DeviceInfo> devices_;  // id -> DeviceInfo
    std::function<void(const DeviceInfo&)> onChanged_;
};

} // namespace hl
