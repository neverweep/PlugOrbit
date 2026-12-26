#pragma once
// 蓝牙监听：Bluetooth Classic / BLE 设备连接状态。
// 通过 WM_DEVICECHANGE 的蓝牙设备接口通知感知连接/断开，
// 配合低频状态校验（Registry/Bluetooth API）确认真实连接，避免高频全量扫描。
#include "Types.h"
#include <dbt.h>
#include <functional>
#include <vector>
#include <mutex>
#include <unordered_map>

namespace hl {

class BluetoothMonitor {
public:
    HDEVNOTIFY registerNotification(HWND hwnd);
    void unregisterNotification(HDEVNOTIFY h);

    bool processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out);

    // 枚举已配对设备（区分 paired / connected）。
    std::vector<DeviceInfo> enumeratePaired();

    // 低频状态校验：对已知设备确认真实连接状态（供状态机按需调用）。
    // 返回发生状态变化的设备事件。
    std::vector<DeviceEvent> verifyConnectionStates();

    // 由接口路径或地址构造设备信息。
    static DeviceInfo describe(const std::wstring& interfacePath, bool connected);

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

private:
    std::function<void(const DeviceEvent&)> cb_;
    std::mutex mu_;
    bool initialized_ = false;                          // 是否已建立首轮连接状态基线
    std::unordered_map<std::wstring, bool> lastState_; // id -> connected
};

} // namespace hl
