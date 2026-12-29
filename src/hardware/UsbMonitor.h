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

    // v1.8.2.1 CPU 优化：轻量枚举——只填 identity.id/instanceId/type/state，
    // 不查友好名称/父设备/硬件 ID（describe 每设备 10+ 次注册表与 CFG 往返，
    // 69 台设备每 10 秒一轮实测 ~1.1% 单核；轻量版单设备仅 1-2 次往返）。
    // 用途：verifyUsbPnpStates 的差分存在性判定；新设备再走 describe 补全。
    std::vector<DeviceInfo> enumerateLight();

    // 由接口路径构造完整设备信息（含物理分组键）。
    static DeviceInfo describe(const std::wstring& interfacePath, bool connected);

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

private:
    std::function<void(const DeviceEvent&)> cb_;
};

} // namespace hl
