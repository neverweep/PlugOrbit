#pragma once
// 通用 PnP 设备监听：注册所有设备接口通知，用于非 USB 的音频/摄像头/HID/游戏控制器/扩展坞等。
#include "Types.h"
#include <dbt.h>
#include <functional>
#include <vector>

namespace hl {

/// <summary>
/// 判断设备 ID / 实例路径是否属于「网络发现软件设备」（投屏/媒体渲染类）：
///   SWD\DAFUPnPProvider  DLNA/UPnP 发现设备（DLNA媒体中心、电视投屏端点等）
///   SWD\DAFWSDProvider   WSD（WS-Discovery）发现设备
///   MSMIR / MIRADIS      Miracast 无线投屏虚拟设备栈
/// 这些设备随局域网/网络适配器状态成批进出（网络一抖就刷一串 connected/
/// disconnected），且不是用户可插拔的实体硬件，默认从设备列表与事件流里过滤。
/// 大小写不敏感；供 PnpMonitor 过滤与回归测试共用。
/// </summary>
bool IsNetworkDiscoveryDeviceId(const std::wstring& id);

class PnpMonitor {
public:
    HDEVNOTIFY registerNotification(HWND hwnd);
    void unregisterNotification(HDEVNOTIFY h);

    // 解析通用的 DEV_BROADCAST_DEVICEINTERFACE / DEV_BROADCAST_HDR。
    bool processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out);

    // 枚举所有 PnP 设备（基于 SetupAPI 设备信息集）。
    std::vector<DeviceInfo> enumerate();

    // v1.8.2.1 CPU 优化：轻量枚举——只填 identity.id/instanceId/type/state，
    // 跳过 FRIENDLYNAME/DEVICEDESC 注册表查询与 ClassifyPnpClass。
    // 用途：verifyUsbPnpStates 的差分存在性判定；新设备再走 enumerate 补全。
    std::vector<DeviceInfo> enumerateLight();

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

    // 过滤投屏/网络发现软件设备（默认开）。DeviceMonitor 初始化时按设置注入。
    void setFilterCastDevices(bool on) { filterCastDevices_ = on; }

private:
    std::function<void(const DeviceEvent&)> cb_;
    bool filterCastDevices_ = true;
};

} // namespace hl
