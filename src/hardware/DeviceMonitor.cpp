#include "DeviceMonitor.h"
#include <algorithm>
#include "DeviceRegistry.h"
#include "UsbMonitor.h"
#include "PnpMonitor.h"
#include "BluetoothMonitor.h"
#include "DisplayMonitor.h"
#include "NetworkMonitor.h"
#include "StorageMonitor.h"
#include "AudioMonitor.h"
#include "Logger.h"
#include "Utils.h"
#include <dbt.h>
#include <set>
#include <unordered_map>

namespace hl {

DeviceMonitor::DeviceMonitor()
    : usb_(std::make_unique<UsbMonitor>()),
      pnp_(std::make_unique<PnpMonitor>()),
      bluetooth_(std::make_unique<BluetoothMonitor>()),
      display_(std::make_unique<DisplayMonitor>()),
      network_(std::make_unique<NetworkMonitor>()),
      storage_(std::make_unique<StorageMonitor>()),
      audio_(std::make_unique<AudioMonitor>()) {}

DeviceMonitor::~DeviceMonitor() = default;

DeviceMonitor& DeviceMonitor::instance() {
    static DeviceMonitor inst;
    return inst;
}

bool DeviceMonitor::initialize(HWND hwnd, const Settings& settings, DeviceEventCallback cb) {
    if (initialized_.load()) return true;
    hwnd_ = hwnd;
    settings_ = settings;
    callback_ = cb;

    // 注册通知（每个模块独立注册，某模块失败不影响其他模块）
    usbNotify_ = usb_->registerNotification(hwnd);
    pnpNotify_ = pnp_->registerNotification(hwnd);
    btNotify_ = bluetooth_->registerNotification(hwnd);
    StorageMonitor::NotificationHandles storageHandles;
    storage_->registerNotification(hwnd, storageHandles);
    storageDiskNotify_ = storageHandles.disk;
    storageVolumeNotify_ = storageHandles.volume;
    // 投屏/网络发现设备过滤开关随设置注入（默认开，见 Settings.filterCastDevices）
    pnp_->setFilterCastDevices(settings_.filterCastDevices);
    // 状态稳定次数：网络是纯轮询通道，稳定阈值在 NetworkMonitor 轮询差分层生效
    network_->setStableCountThreshold(settings_.stateStableCount);

    usb_->setCallback([this](const DeviceEvent& e) { emit(e); });
    pnp_->setCallback([this](const DeviceEvent& e) { emit(e); });
    bluetooth_->setCallback([this](const DeviceEvent& e) { emit(e); });
    display_->setCallback([this](const DeviceEvent& e) { emit(e); });
    network_->setCallback([this](const DeviceEvent& e) { emit(e); });
    storage_->setCallback([this](const DeviceEvent& e) { emit(e); });
    audio_->setCallback([this](const DeviceEvent& e) { emit(e); });

    initialized_.store(true);
    return true;
}

void DeviceMonitor::applySettings(const Settings& settings) {
    settings_ = settings;
    pnp_->setFilterCastDevices(settings_.filterCastDevices);
    network_->setStableCountThreshold(settings_.stateStableCount);
}

void DeviceMonitor::shutdown() {
    if (!initialized_.exchange(false)) return;
    usb_->unregisterNotification(usbNotify_);
    pnp_->unregisterNotification(pnpNotify_);
    bluetooth_->unregisterNotification(btNotify_);
    storage_->unregisterNotification({storageDiskNotify_, storageVolumeNotify_});
    usbNotify_ = pnpNotify_ = btNotify_ = storageDiskNotify_ = storageVolumeNotify_ = nullptr;
}

bool DeviceMonitor::handleWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)hwnd;
    if (!initialized_.load() || paused_.load()) return false;

    if (msg == WM_DEVICECHANGE) {
        DWORD eventType = (DWORD)wParam;
        // 仅处理到达/移除完成事件
        if (eventType != DBT_DEVICEARRIVAL && eventType != DBT_DEVICEREMOVECOMPLETE)
            return false;
        DEV_BROADCAST_HDR* hdr = reinterpret_cast<DEV_BROADCAST_HDR*>(lParam);
        if (!hdr) return false;

        DeviceEvent out;
        // 广播处理顺序：蓝牙 -> 存储（磁盘/卷） -> USB -> 通用 PnP。
        // 存储模块只吸收磁盘/卷接口广播，其余广播穿透到后续模块。
        if (bluetooth_->processBroadcast(eventType, hdr, out) ||
            storage_->processBroadcast(eventType, hdr, out) ||
            usb_->processBroadcast(eventType, hdr, out) ||
            pnp_->processBroadcast(eventType, hdr, out)) {
            emit(out);
            return true;
        }
        return false;
    }

    if (msg == WM_DISPLAYCHANGE) {
        auto changes = display_->onDisplayChange();
        for (const auto& e : changes) {
            emit(e);
        }
        return !changes.empty();
    }
    return false;
}

void DeviceMonitor::scanInitialDevices() {
    // 初始化扫描：建立快照，但不触发普通插入逻辑（不 emit 事件）
    auto usb = usb_->enumerate();
    for (auto& d : usb) DeviceRegistry::instance().upsert(d);
    auto pnp = pnp_->enumerate();
    for (auto& d : pnp) {
        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(d.identity.id, existing))
            DeviceRegistry::instance().upsert(d);
    }
    auto bt = bluetooth_->enumeratePaired();
    for (auto& d : bt) {
        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(d.identity.id, existing))
            DeviceRegistry::instance().upsert(d);
    }
    // 关键修正：配对不等于连接。enumeratePaired 一律按「未连接」入库，
    // 必须立即用 BluetoothGetDeviceInfo 校正真实连接状态，
    // 否则「daemon 启动前就已连接」的蓝牙设备（如鼠标）会永远显示未连接。
    // verifyConnectionStates 首轮只建基线不发事件，不会凭虚假连接事件触发规则。
    verifyBluetoothStates();
    auto disp = display_->enumerate();
    for (auto& d : disp) DeviceRegistry::instance().upsert(d);

    // 网络：首轮轮询只建立基线快照（不发事件），下一轮开始差分
    verifyNetworkStates();

    // 音频端点：首轮只建基线（不发事件）；之后 verifyAudioStates 差分
    verifyAudioStates();

    // 存储：物理盘 + 已挂载卷入库（可移动盘才算，见 ClassifyStorageDevice）
    auto storage = storage_->enumerate();
    for (auto& d : storage) {
        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(d.identity.id, existing))
            DeviceRegistry::instance().upsert(d);
    }
    // 启动扫描已经建立了存储基线，后续低频校验不再把启动前已有设备当新插入
    {
        std::lock_guard<std::mutex> lk(storageBaselineMu_);
        storageBaselineDone_ = true;
    }
    // 建立显示器基线快照，用于后续变化检测
    display_->onDisplayChange();
}

void DeviceMonitor::replayStartupArrivals(const std::vector<std::wstring>& onlyIds) {
    // 启动策略 Normal：把已存在且已连接的设备按「到达事件」重放。
    // 只针对能产生到达类事件的类型（USB/PnP/存储/蓝牙/网络/显示器），
    // 事件镜像真实广播处理时产生的形态，后续统一走 EventDispatcher 的
    // 防抖 + 复测 + 去重 + 规则求值链路，避免绕过任何一层。
    const auto devices = DeviceRegistry::instance().list();
    for (const auto& d : devices) {
        if (d.state != DeviceState::Connected || d.ignored) continue;
        if (!onlyIds.empty() &&
            std::find(onlyIds.begin(), onlyIds.end(), d.identity.id) == onlyIds.end()) continue;
        DeviceEvent e;
        e.deviceId = d.identity.id;
        e.physicalId = d.identity.physicalId;
        e.deviceType = d.identity.type;
        e.connected = true;
        e.timestamp = utils::Now();
        e.synthetic = true;   // 启动重放：规则引擎只放行给「该设备设为 Normal」的规则
        switch (d.identity.type) {
        case DeviceType::USB:
            e.type = EventType::DeviceArrival;
            break;
        case DeviceType::PnP:
        case DeviceType::Mouse:
        case DeviceType::Keyboard:
        case DeviceType::Camera:
        case DeviceType::Microphone:
            e.type = EventType::PnpArrival;
            break;
        case DeviceType::Bluetooth:
            e.type = EventType::BluetoothConnected;
            break;
        case DeviceType::WiredNetwork:
        case DeviceType::WirelessNetwork:
            e.type = EventType::NetworkConnected;
            break;
        case DeviceType::UsbFlashDrive:
        case DeviceType::PortableHardDrive:
        case DeviceType::SdCard:
            e.type = EventType::DeviceArrival;
            break;
        case DeviceType::Volume:
            e.type = EventType::VolumeMounted;
            break;
        case DeviceType::Display:
            e.type = EventType::DisplayChanged;
            break;
        default:
            continue;   // 未知类型没有对应的到达事件，跳过
        }
        emit(e);
    }
}

void DeviceMonitor::rescan() {
    // 手动重扫：只负责重建快照；规则重算由调用方（IPC 层）触发。
    scanInitialDevices();
    // 带上结果数量，日志才有可读内容（此前只有 "rescan completed"）
    const size_t count = DeviceRegistry::instance().list().size();
    HL_LOG(2, EventType::Info, L"", L"", L"Device rescan",
           L"Complete: " + std::to_wstring(count) + L" device(s)");
}

std::vector<DeviceEvent> DeviceMonitor::verifyBluetoothStates() {
    if (!initialized_.load() || paused_.load()) return {};
    // verifyConnectionStates 只对状态有变化的设备产出事件，正常情况下为空
    auto changes = bluetooth_->verifyConnectionStates();
    for (const auto& e : changes) emit(e);
    return changes;
}

std::vector<DeviceEvent> DeviceMonitor::verifyNetworkStates() {
    if (!initialized_.load() || paused_.load()) return {};
    auto changes = network_->verifyNetworkStates();
    for (const auto& e : changes) emit(e);
    return changes;
}

std::vector<DeviceEvent> DeviceMonitor::verifyAudioStates() {
    if (!initialized_.load() || paused_.load()) return {};
    auto changes = audio_->verifyAudioStates();
    for (const auto& e : changes) emit(e);
    return changes;
}

std::vector<DeviceEvent> DeviceMonitor::verifyStorageStates() {
    if (!initialized_.load() || paused_.load()) return {};
    // 首轮只建立基线：启动时已存在的盘/卷/网络位置不能被当作「新插入」发到达事件。
    bool firstRound = false;
    {
        std::lock_guard<std::mutex> lk(storageBaselineMu_);
        firstRound = !storageBaselineDone_;
        storageBaselineDone_ = true;
    }
    // 低频全量校验：重新枚举，登记新出现的卷（补齐广播漏报），
    // 并把已消失的卷/盘标记为断开（睡眠唤醒后的状态重新同步）。
    std::vector<DeviceEvent> changes;
    const auto current = storage_->enumerate();
    std::set<std::wstring> alive;
    for (const auto& d : current) {
        alive.insert(d.identity.id);
        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(d.identity.id, existing)) {
            // 新实体（如休眠期间插入的盘/卷）：入库之外补一条到达事件，
            // 否则睡眠期间插入的存储设备永远不会触发规则（广播已错过）。
            // 首轮只建基线，启动前已存在的设备不算「新插入」。
            DeviceRegistry::instance().upsert(d);
            if (!firstRound && d.state == DeviceState::Connected) {
                DeviceEvent e;
                e.type = d.identity.type == DeviceType::Volume
                             ? EventType::VolumeMounted : EventType::DeviceArrival;
                e.deviceId = d.identity.id;
                e.physicalId = d.identity.physicalId;
                e.deviceType = d.identity.type;
                e.connected = true;
                e.timestamp = utils::Now();
                changes.push_back(e);
            }
        } else if (existing.state != d.state) {
            DeviceRegistry::instance().upsert(d);
            // 卷从断开恢复为已连接（广播漏报场景）：补一条挂载事件
            if (d.identity.type == DeviceType::Volume && d.state == DeviceState::Connected) {
                DeviceEvent e;
                e.type = EventType::VolumeMounted;
                e.deviceId = d.identity.id;
                e.physicalId = d.identity.physicalId;
                e.deviceType = d.identity.type;
                e.connected = true;
                e.timestamp = utils::Now();
                changes.push_back(e);
            }
        }
    }
    // 已登记但本轮枚举不到的存储实体 -> 标记断开（卷先于盘：卷是盘的子实体）
    for (const auto& d : DeviceRegistry::instance().list()) {
        const bool isStorage = d.identity.type == DeviceType::Volume ||
            d.identity.type == DeviceType::UsbFlashDrive ||
            d.identity.type == DeviceType::PortableHardDrive ||
            d.identity.type == DeviceType::SdCard;
        if (!isStorage || d.state != DeviceState::Connected) continue;
        if (alive.count(d.identity.id)) continue;
        DeviceRegistry::instance().setConnected(d.identity, false);
        DeviceEvent e;
        e.type = d.identity.type == DeviceType::Volume
            ? EventType::VolumeUnmounted : EventType::DeviceRemove;
        e.deviceId = d.identity.id;
        e.physicalId = d.identity.physicalId;
        e.deviceType = d.identity.type;
        e.connected = false;
        e.timestamp = utils::Now();
        changes.push_back(e);
    }
    for (const auto& e : changes) emit(e);
    return changes;
}

std::vector<DeviceEvent> DeviceMonitor::verifyUsbPnpStates() {
    if (!initialized_.load() || paused_.load()) return {};
    // 差分枚举（v1.8.2.1 轻量化）：先只枚举 identity.id 判存在性（轻量版每设备
    // 仅 1-2 次 API 往返，替代 describe 的 10+ 次注册表/CFG 往返——69 台设备
    // 每 10 秒一轮实测占 ~1.1% 单核，是 daemon 空闲 CPU 的最大单项）。
    // 仅当发现「新出现或此前断开」的设备时，才对该设备做完整枚举补全名称等字段。
    // 键 = identity.id，与广播路径一致；广播路径共用同一套 describe/ID 规则。
    std::unordered_map<std::wstring, DeviceInfo> fresh;
    auto collectLight = [&fresh](std::vector<DeviceInfo> devices) {
        for (auto& d : devices) fresh.emplace(d.identity.id, std::move(d));
    };
    collectLight(usb_->enumerateLight());
    collectLight(pnp_->enumerateLight());

    // 需要补全描述的设备（新到达 / 此前断开）：
    std::vector<std::wstring> needDescribe;
    for (const auto& [id, d] : fresh) {
        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(id, existing) ||
            (existing.state != DeviceState::Connected && !existing.ignored))
            needDescribe.push_back(id);
    }

    std::vector<DeviceEvent> changes;
    // 1) 新出现或此前断开的设备 -> 完整枚举 + upsert + 补发到达事件
    if (!needDescribe.empty()) {
        // 完整枚举仅在确有新设备时执行（稳态零成本）
        std::unordered_map<std::wstring, DeviceInfo> full;
        auto collectFull = [&full](std::vector<DeviceInfo> devices) {
            for (auto& d : devices) full.emplace(d.identity.id, std::move(d));
        };
        collectFull(usb_->enumerate());
        collectFull(pnp_->enumerate());
        for (const auto& id : needDescribe) {
            auto it = fresh.find(id);
            if (it == fresh.end()) continue;   // 轻枚举与全枚举之间消失（瞬时设备）
            DeviceInfo d = it->second;
            auto fit = full.find(id);
            if (fit != full.end()) d = fit->second;   // 补全名称/父设备等
            else d.identity.type = it->second.identity.type;   // 全枚举未覆盖（瞬态），保留轻量信息
            if (d.ignored) continue;
            DeviceRegistry::instance().upsert(d);
            DeviceEvent e;
            e.type = d.identity.type == DeviceType::USB
                ? EventType::DeviceArrival : EventType::PnpArrival;
            e.deviceId = d.identity.id;
            e.physicalId = d.identity.physicalId;
            e.deviceType = d.identity.type;
            e.connected = true;
            e.timestamp = utils::Now();
            changes.push_back(e);
        }
    }
    // 2) 注册表中已连接但本轮枚举不到的 USB/PnP 实体 -> 补发移除事件
    for (const auto& d : DeviceRegistry::instance().list()) {
        bool relevant = false;
        switch (d.identity.type) {
        case DeviceType::USB:
        case DeviceType::PnP:
        case DeviceType::Mouse:
        case DeviceType::Keyboard:
        case DeviceType::Camera:
        case DeviceType::Microphone:
            relevant = true;
            break;
        default:
            break;
        }
        if (!relevant || d.ignored || d.state != DeviceState::Connected) continue;
        if (fresh.count(d.identity.id)) continue;
        DeviceRegistry::instance().setConnected(d.identity, false);
        DeviceEvent e;
        e.type = d.identity.type == DeviceType::USB
            ? EventType::DeviceRemove : EventType::PnpRemove;
        e.deviceId = d.identity.id;
        e.physicalId = d.identity.physicalId;
        e.deviceType = d.identity.type;
        e.connected = false;
        e.timestamp = utils::Now();
        changes.push_back(e);
    }
    for (const auto& e : changes) emit(e);

    // v1.8.2.2 修复清理：v1.8.2.1 轻量枚举曾用 interfacePath 字符串解析生成
    // 变体 id（USB\usb\vid_...\...\——小写、带 usb\ 前缀、尾反斜杠），被当作
    // 独立设备 upsert，注册表里留下大量空名僵尸条目。规范 id 由 SetupAPI
    // 产出，绝不含这些形态；按此判定一次性清除（忽略的条目不动）。
    const size_t removed = DeviceRegistry::instance().removeIf([](const DeviceInfo& d) {
        if (d.identity.type != DeviceType::USB) return false;
        const std::wstring& id = d.identity.id;
        if (id.length() < 4) return false;
        // 变体形态一：USB\usb\...（字符串解析把 usb\ 前缀并入了实例 ID）
        if (_wcsnicmp(id.c_str(), L"USB\\usb\\", 8) == 0) return true;
        // 变体形态二：尾反斜杠（接口路径原样拼接的残留）
        if (id.back() == L'\\') return true;
        return false;
    });
    if (removed > 0) {
        HL_LOG(2, EventType::Error, L"", L"", L"Device registry cleanup",
               L"removed " + std::to_wstring(removed) + L" malformed USB entries");
    }

    return changes;
}

std::vector<DeviceInfo> DeviceMonitor::knownDevices() const {
    return DeviceRegistry::instance().list();
}

void DeviceMonitor::emit(const DeviceEvent& e) {
    std::wstring name;
    DeviceInfo info;
    if (DeviceRegistry::instance().get(e.deviceId, info)) name = info.identity.friendlyName;
    HL_LOG(2, e.type, name, L"", L"Device event", e.connected ? L"connected" : L"disconnected");
    if (callback_) callback_(e);
}

} // namespace hl
