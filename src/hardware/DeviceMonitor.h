#pragma once
// 统一硬件监控器：注册系统事件通知，协调 USB/PnP/蓝牙/显示器/网络/存储监听。
// 只负责发现设备与上报 DeviceEvent，不直接调用规则或进程层。
#include "Types.h"
#include <functional>
#include <vector>
#include <mutex>
#include <atomic>
#include <memory>

namespace hl {

class UsbMonitor;
class PnpMonitor;
class BluetoothMonitor;
class DisplayMonitor;
class NetworkMonitor;
class StorageMonitor;
class AudioMonitor;

// 设备变更回调（在 UI 线程消息循环所在的线程触发）
using DeviceEventCallback = std::function<void(const DeviceEvent&)>;

class DeviceMonitor {
public:
    static DeviceMonitor& instance();

    // 初始化各子监听模块并注册通知。hwnd 用于接收 WM_DEVICECHANGE/WM_DISPLAYCHANGE。
    bool initialize(HWND hwnd, const Settings& settings, DeviceEventCallback cb);
    void shutdown();

    // 由窗口过程调用，分发系统消息到子模块。
    bool handleWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    // 设置热更新：settings.update / 配置导入后即时生效，无需重启 daemon。
    // 目前只需要同步投屏设备过滤开关（后续防抖等若要热更也走这里）。
    void applySettings(const Settings& settings);

    // 全量枚举当前设备，建立快照（初始化阶段调用，不触发普通插入逻辑）。
    void scanInitialDevices();

    // 启动策略 Normal：把启动扫描时已存在且已连接的设备按「到达事件」
    // 重放一遍，走完整的事件防抖/去重/规则链路（不绕过 EventDispatcher）。
    // onlyIds 非空时仅重放这些设备（按设备策略逐台分派）；空表示重放全部。
    void replayStartupArrivals(const std::vector<std::wstring>& onlyIds = {});

    // 手动重新扫描（UI 触发，会按正常事件处理）。
    void rescan();

    // 蓝牙真实连接状态校验：配对≠连接，WM_DEVICECHANGE 又可能漏报，
    // 用 BluetoothGetDeviceInfo 周期性确认（开销低，仅对已配对设备调用）。
    // 返回发生状态变化的设备事件（已同步进 DeviceRegistry）。
    std::vector<DeviceEvent> verifyBluetoothStates();

    // 网络状态轮询校验（daemon 定时器驱动，3 秒一轮）：
    // 差分产出 NetworkConnected/Disconnected/SsidChanged；睡眠唤醒后自动重新同步。
    std::vector<DeviceEvent> verifyNetworkStates();

    // 存储状态校验（低频，随蓝牙校验定时器一起跑）：
    // 重新枚举物理盘与卷，补齐漏报的移除/挂载（睡眠唤醒、手动弹出等场景）。
    std::vector<DeviceEvent> verifyStorageStates();

    // USB/PnP 状态兜底校验（10 秒一轮）：差分枚举 USB 接口设备与通用 PnP 设备，
    // 与 DeviceRegistry 快照不一致时补发到达/移除事件，保证 WM_DEVICECHANGE
    // 漏报场景（集线器、快速插拔、休眠唤醒）下插拔状态最终一致。
    std::vector<DeviceEvent> verifyUsbPnpStates();

    // 音频端点状态校验（第 4 轮续，审计 1.3）：Core Audio MMDevice 枚举 +
    // 差分，产出音频端点到达/移除事件（3 秒一轮，与网络轮询同车）。
    std::vector<DeviceEvent> verifyAudioStates();

    // 查询当前所有已知设备（来自 DeviceRegistry 快照）。
    std::vector<DeviceInfo> knownDevices() const;

    // 暂停/恢复监控
    void setPaused(bool paused) { paused_.store(paused); }
    bool isPaused() const { return paused_.load(); }

    UsbMonitor& usb() { return *usb_; }
    PnpMonitor& pnp() { return *pnp_; }
    BluetoothMonitor& bluetooth() { return *bluetooth_; }
    DisplayMonitor& display() { return *display_; }
    NetworkMonitor& network() { return *network_; }
    StorageMonitor& storage() { return *storage_; }
    AudioMonitor& audio() { return *audio_; }

private:
    DeviceMonitor();
    ~DeviceMonitor();
    DeviceMonitor(const DeviceMonitor&) = delete;
    DeviceMonitor& operator=(const DeviceMonitor&) = delete;

    void emit(const DeviceEvent& e);

    HWND hwnd_ = nullptr;
    Settings settings_;
    DeviceEventCallback callback_;
    std::atomic<bool> initialized_{false};
    std::atomic<bool> paused_{false};
    // 存储低频校验的首轮基线标志：首轮只入库不发到达事件
    std::mutex storageBaselineMu_;
    bool storageBaselineDone_ = false;
    HDEVNOTIFY usbNotify_ = nullptr;
    HDEVNOTIFY pnpNotify_ = nullptr;
    HDEVNOTIFY btNotify_ = nullptr;
    HDEVNOTIFY storageDiskNotify_ = nullptr;
    HDEVNOTIFY storageVolumeNotify_ = nullptr;
    std::unique_ptr<UsbMonitor> usb_;
    std::unique_ptr<PnpMonitor> pnp_;
    std::unique_ptr<BluetoothMonitor> bluetooth_;
    std::unique_ptr<DisplayMonitor> display_;
    std::unique_ptr<NetworkMonitor> network_;
    std::unique_ptr<StorageMonitor> storage_;
    std::unique_ptr<AudioMonitor> audio_;
};

} // namespace hl
