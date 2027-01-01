#include "EventDispatcher.h"
#include "Debouncer.h"
#include "DeviceRegistry.h"
#include "ConfigManager.h"
#include "Utils.h"
#include <algorithm>

namespace hl {

EventDispatcher& EventDispatcher::instance() {
    static EventDispatcher inst;
    return inst;
}

void EventDispatcher::dispatch(const DeviceEvent& e) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (paused_ || !handler_) return;
    }

    // 快照读取：本函数在硬件监视线程上执行，config_ 会被 IPC 线程原地修改，
    // 直接引用不加锁的 config() 会与之竞争（读到 realloc 中途的 vector/wstring）。
    // 第 6 轮 A：只取 settings（结构体拷贝），不再深拷贝整份配置。
    const Settings s = ConfigManager::instance().settingsSnapshot();
    int debounceMs = 0;
    switch (e.deviceType) {
    case DeviceType::USB: debounceMs = s.usbDebounceMs; break;
    case DeviceType::Bluetooth: debounceMs = s.bluetoothDebounceMs; break;
    case DeviceType::Display: debounceMs = s.displayDebounceMs; break;
    case DeviceType::PnP: debounceMs = s.pnpDebounceMs; break;
    // 存储与外设细分复用 PnP 防抖；网络/SSID 走独立配置（SSID 切换需要更稳的窗口）
    case DeviceType::WiredNetwork:
    case DeviceType::WirelessNetwork:
        debounceMs = s.networkDebounceMs; break;
    case DeviceType::UsbFlashDrive:
    case DeviceType::PortableHardDrive:
    case DeviceType::SdCard:
    case DeviceType::Volume:
        debounceMs = s.pnpDebounceMs; break;
    case DeviceType::Mouse:
    case DeviceType::Keyboard:
    case DeviceType::Camera:
    case DeviceType::Microphone:
        debounceMs = s.pnpDebounceMs; break;
    case DeviceType::Speaker:
    case DeviceType::AudioInput:
        debounceMs = s.pnpDebounceMs; break;
    default: debounceMs = 200; break;
    }

    // 防抖：延时后重新读取真实设备状态，避免快速插拔误触发。
    // 捕获设备 id 与期望状态，延迟结束后以真实状态为准。
    std::wstring id = e.deviceId;
    std::wstring physical = e.physicalId;
    DeviceType type = e.deviceType;
    EventType evType = e.type;
    const bool synthetic = e.synthetic;
    int suppressMs = s.duplicateSuppressMs;
    Debouncer::instance().schedule(debounceMs, [this, id, physical, type, evType, suppressMs, synthetic] {
        // 卷事件（VOL\...）必须按卷实体自身判活，绝不能按物理盘判活：
        // 物理盘在线但其上卷已卸载（多分区卷卸载、重插失效化补发 VolumeUnmounted）
        // 时 isPhysicalConnected 恒为 true，会把 false 边沿改写成 true，规则漏触发。
        const bool isVolumeEvent = evType == EventType::VolumeMounted ||
                                   evType == EventType::VolumeUnmounted;
        // 防抖后重新读取真实状态：快速插拔时以最终状态为准，而非原始事件。
        bool realConnected = false;
        if (!isVolumeEvent && !physical.empty()) {
            realConnected = DeviceRegistry::instance().isPhysicalConnected(physical);
        } else {
            realConnected = DeviceRegistry::instance().isConnected(id);
        }

        // 事件类型必须跟随真实状态修正。原来这里是一个两分支相同的无效三元表达式，
        // 导致"插入后立即拔出"仍被标记为 DeviceArrival，日志与规则判断都会失真。
        EventType finalType = evType;
        if (isVolumeEvent) {
            // 卷状态修正后仍保持卷事件形态，避免退化成物理盘到达/移除事件
            finalType = realConnected ? EventType::VolumeMounted : EventType::VolumeUnmounted;
        } else if (realConnected) {
            if (evType == EventType::DeviceRemove || evType == EventType::PnpRemove ||
                evType == EventType::BluetoothDisconnected ||
                evType == EventType::NetworkDisconnected ||
                evType == EventType::AudioOutputRemoved ||
                evType == EventType::AudioInputRemoved)
                finalType = EventType::DeviceArrival;
        } else {
            if (evType == EventType::DeviceArrival || evType == EventType::PnpArrival ||
                evType == EventType::BluetoothConnected ||
                evType == EventType::NetworkConnected ||
                evType == EventType::AudioOutputArrived ||
                evType == EventType::AudioInputArrived)
                finalType = EventType::DeviceRemove;
        }

        // SSID 变化是属性级事件（连接状态不变），不做到达/移除形态修正：
        // 防抖确认已在 NetworkMonitor 完成（连续两轮一致），这里直接放行。
        if (evType == EventType::SsidChanged) finalType = EventType::SsidChanged;

        DeviceEvent confirmed;
        confirmed.type = finalType;
        confirmed.deviceId = id;
        confirmed.physicalId = physical;
        confirmed.deviceType = type;
        confirmed.connected = realConnected;
        confirmed.timestamp = utils::Now();
        confirmed.synthetic = synthetic;

        // 重复事件抑制：键 = 设备 Id + 事件形态 + 状态。仅当
        // "同一设备 + 同一形态 + 同一状态"在窗口内重复上报时才丢弃。
        // （键里带事件形态的原因：SSIDChanged 与 NetworkConnected 的 connected
        //   都是 true，若只用 Id+状态去重，SSID 切换会被连接事件吞掉。）
        // 状态变化的事件永远放行，否则快速插拔的反向事件被吞掉会让规则状态卡死。
        {
            std::lock_guard<std::mutex> lk(mu_);
            auto now = confirmed.timestamp;
            const std::wstring key = id + L"|" + std::to_wstring(static_cast<int>(finalType));
            auto it = lastProcessed_.find(key);
            if (it != lastProcessed_.end() &&
                it->second.connected == realConnected && now >= it->second.time &&
                std::chrono::duration_cast<std::chrono::milliseconds>(now - it->second.time).count() < suppressMs) {
                return; // 抑制同状态重复
            }
            // 长期驻留内存上界：设备实例 id 常含随机后缀，反复插拔会不断产生新键。
            // 仅当键数触顶时清理 60 秒前的旧记录（远大于任何重复抑制窗口，不影响
            // 去重语义）；极端情况下仍超限则淘汰最旧的一半，避免 map 无界增长。
            constexpr size_t kMaxTrackedKeys = 2048;
            if (lastProcessed_.size() >= kMaxTrackedKeys) {
                const auto cutoff = now - std::chrono::seconds(60);
                for (auto cleanIt = lastProcessed_.begin(); cleanIt != lastProcessed_.end(); ) {
                    if (cleanIt->second.time < cutoff) cleanIt = lastProcessed_.erase(cleanIt);
                    else ++cleanIt;
                }
                if (lastProcessed_.size() >= kMaxTrackedKeys) {
                    std::vector<std::pair<TimePoint, std::wstring>> aged;
                    aged.reserve(lastProcessed_.size());
                    for (const auto& kv : lastProcessed_) aged.emplace_back(kv.second.time, kv.first);
                    std::sort(aged.begin(), aged.end());
                    const size_t drop = aged.size() / 2;
                    for (size_t i = 0; i < drop; ++i) lastProcessed_.erase(aged[i].second);
                }
            }
            lastProcessed_[key] = { now, realConnected };
        }

        std::function<void(const DeviceEvent&)> h;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (paused_) return;
            h = handler_;
        }
        if (h) h(confirmed);
    });
}

} // namespace hl
