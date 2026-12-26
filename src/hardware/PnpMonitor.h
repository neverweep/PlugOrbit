#pragma once
// 通用 PnP 设备监听：注册所有设备接口通知，用于非 USB 的音频/摄像头/HID/游戏控制器/扩展坞等。
#include "Types.h"
#include <dbt.h>
#include <functional>
#include <vector>

namespace hl {

class PnpMonitor {
public:
    HDEVNOTIFY registerNotification(HWND hwnd);
    void unregisterNotification(HDEVNOTIFY h);

    // 解析通用的 DEV_BROADCAST_DEVICEINTERFACE / DEV_BROADCAST_HDR。
    bool processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out);

    // 枚举所有 PnP 设备（基于 SetupAPI 设备信息集）。
    std::vector<DeviceInfo> enumerate();

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

private:
    std::function<void(const DeviceEvent&)> cb_;
};

} // namespace hl
