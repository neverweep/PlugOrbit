#pragma once
// USB 设备监听：解析 WM_DEVICECHANGE 的 DEV_BROADCAST_DEVICEINTERFACE，
// 通过 SetupAPI / 注册表提取 VID/PID/序列号/友好名称/物理设备分组。
#include "Types.h"
#include <dbt.h>
#include <functional>
#include <vector>

namespace hl {

class UsbMonitor {
public:
    // 注册 USB 设备接口通知，返回通知句柄（需在关闭时 UnregisterDeviceNotification）。
    HDEVNOTIFY registerNotification(HWND hwnd);
    void unregisterNotification(HDEVNOTIFY h);

    // 处理 DBT_DEVICEARRIVAL / DBT_DEVICEREMOVECOMPLETE。返回是否处理了该消息。
    bool processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out);

    // 全量枚举 USB 设备（初始化快照）。
    std::vector<DeviceInfo> enumerate();

    // 由接口路径构造完整设备信息（含物理分组键）。
    static DeviceInfo describe(const std::wstring& interfacePath, bool connected);

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

private:
    std::function<void(const DeviceEvent&)> cb_;
};

} // namespace hl
