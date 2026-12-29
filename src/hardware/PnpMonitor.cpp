#include "PnpMonitor.h"
#include "Utils.h"
#include "DeviceRegistry.h"
#include <setupapi.h>
#include <algorithm>

#ifndef MAX_DEVICE_ID_LEN
#define MAX_DEVICE_ID_LEN 200
#endif

namespace hl {

namespace {

// 按 SetupAPI 设备类 + 名称细分外设类型：
//   Mouse / Keyboard / Camera(含 Image) 类直接对应；
//   AudioEndpoint 类里名称含 Mic/麦 克斯的识别为麦克风（其余是扬声器等，保持 PnP）。
DeviceType ClassifyPnpClass(const std::wstring& cls, const std::wstring& name) {
    if (cls == L"Mouse") return DeviceType::Mouse;
    if (cls == L"Keyboard") return DeviceType::Keyboard;
    if (cls == L"Camera") return DeviceType::Camera;
    if (cls == L"Image") {
        // Image 类同时包含扫描仪/打印机：仅名称明确是相机/摄像头的才归摄像头
        std::wstring lower = utils::ToLower(name);
        if (lower.find(L"cam") != std::wstring::npos ||
            lower.find(L"摄像") != std::wstring::npos) {
            return DeviceType::Camera;
        }
        return DeviceType::PnP;
    }
    if (cls == L"AudioEndpoint") {
        std::wstring lower = utils::ToLower(name);
        if (lower.find(L"mic") != std::wstring::npos ||
            lower.find(L"麦") != std::wstring::npos ||
            lower.find(L"克风") != std::wstring::npos) {
            return DeviceType::Microphone;
        }
    }
    return DeviceType::PnP;
}

} // namespace

// 注意：SWD\MMDEVAPI（本机音频端点）等正常软件设备刻意不在名单里——
// 只过滤「随网络发现状态成批进出」的投屏/媒体渲染设备，避免误伤本机实体外设。
bool IsNetworkDiscoveryDeviceId(const std::wstring& id) {
    if (id.empty()) return false;
    const std::wstring lower = utils::ToLower(id);
    static const wchar_t* kMarkers[] = {
        L"swd\\dafupnpprovider",   // DLNA/UPnP 发现设备（DLNA媒体中心、电视投屏端点）
        L"swd\\dafwsdprovider",    // WSD（WS-Discovery）发现设备
        L"msmir",                  // Miracast 无线投屏虚拟设备栈
        L"miradis",                // Miracast 远程显示
    };
    for (auto* m : kMarkers) {
        if (lower.find(m) != std::wstring::npos) return true;
    }
    return false;
}

HDEVNOTIFY PnpMonitor::registerNotification(HWND hwnd) {
    // 监听所有设备接口（含自定义类），用于音频/摄像头/HID/游戏控制器/扩展坞等
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    return RegisterDeviceNotificationW(hwnd, &filter,
                                       DEVICE_NOTIFY_WINDOW_HANDLE | DEVICE_NOTIFY_ALL_INTERFACE_CLASSES);
}

void PnpMonitor::unregisterNotification(HDEVNOTIFY h) {
    if (h) UnregisterDeviceNotification(h);
}

bool PnpMonitor::processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out) {
    if (!hdr || hdr->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) return false;
    auto* iface = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(hdr);
    std::wstring path = iface->dbcc_name;
    if (path.empty()) return false;
    // 过滤投屏/网络发现软件设备（DLNA媒体中心、电视投屏端点等）：
    // 网络一抖它们就成批进出事件流，不是用户可配置规则的实体硬件。
    // 必须在写 DeviceRegistry 之前拦下，否则设备列表会留下幽灵条目。
    if (filterCastDevices_ && IsNetworkDiscoveryDeviceId(path)) return false;
    bool arrival = (eventType == DBT_DEVICEARRIVAL);
    bool remove = (eventType == DBT_DEVICEREMOVECOMPLETE);
    if (!arrival && !remove) return false;

    // 通过 SetupAPI 查询设备描述
    DeviceInfo info;
    info.identity.type = DeviceType::PnP;
    info.identity.interfacePath = path;
    info.identity.instanceId = path;
    info.state = arrival ? DeviceState::Connected : DeviceState::Disconnected;
    info.lastSeen = utils::Now();
    std::wstring pnpClass;

    HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        if (SetupDiOpenDeviceInterfaceW(set, path.c_str(), 0, &ifData)) {
            // 两阶段调用：先取所需大小再分配，否则 devData 不会被填充，
            // 后续系统显示名（FriendlyName/DeviceDesc）查询全部落空。
            DWORD detailBytes = 0;
            SetupDiGetDeviceInterfaceDetailW(set, &ifData, nullptr, 0, &detailBytes, nullptr);
            if (detailBytes >= sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) {
                std::vector<BYTE> detailBuf(detailBytes);
                auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detailBuf.data());
                detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
                SP_DEVINFO_DATA devData{};
                devData.cbSize = sizeof(devData);
                if (SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, detailBytes, nullptr, &devData)) {
                    wchar_t buf[1024]{};
                    if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_FRIENDLYNAME, nullptr,
                            (PBYTE)buf, sizeof(buf), nullptr))
                        info.identity.friendlyName = buf;
                    else if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_DEVICEDESC, nullptr,
                            (PBYTE)buf, sizeof(buf), nullptr))
                        info.identity.friendlyName = buf;
                    if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_HARDWAREID, nullptr,
                            (PBYTE)buf, sizeof(buf), nullptr))
                        info.identity.hardwareId = buf;
                    if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_CLASS, nullptr,
                            (PBYTE)buf, sizeof(buf), nullptr))
                        pnpClass = buf;   // 类名暂存，函数末尾统一细分类型
                    wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
                    if (SetupDiGetDeviceInstanceIdW(set, &devData, instBuf, MAX_DEVICE_ID_LEN, nullptr))
                        info.identity.instanceId = instBuf;
                }
            }
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    uint16_t vid = 0, pid = 0;
    std::wstring serial;
    utils::ParseInstanceId(info.identity.instanceId, vid, pid, serial);
    info.identity.vid = vid;
    info.identity.pid = pid;
    info.identity.serial = serial;
    utils::EnsureFriendlyName(info.identity);
    info.identity.id = L"PNP\\" + info.identity.instanceId;
    info.identity.physicalId = vid && pid
        ? utils::MakeVidPid(vid, pid) + L"\\" + serial
        : info.identity.instanceId;

    // 细分外设类型（鼠标/键盘/摄像头/麦克风），其余保持 PnP
    info.identity.type = ClassifyPnpClass(pnpClass, info.identity.friendlyName);
    info.identity.description = pnpClass;

    DeviceRegistry::instance().setConnected(info.identity, arrival);
    out.type = arrival ? EventType::PnpArrival : EventType::PnpRemove;
    out.deviceId = info.identity.id;
    out.physicalId = info.identity.physicalId;
    out.deviceType = info.identity.type;
    out.connected = arrival;
    out.timestamp = utils::Now();
    return true;
}

std::vector<DeviceInfo> PnpMonitor::enumerate() {
    // 按设备类枚举：音频端点（含麦克风）、摄像头、图像、鼠标、键盘。
    // 注意：SetupDiGetClassDevsW 的第二参数是 Enumerator（如 USB/ACPI），不是类名——
    // 旧实现把类名当 Enumerator 传入，MEDIA/Camera 等类名不是 enumerator，
    // 导致 PnP 枚举恒为空（历史遗留缺陷）。正确做法是先转类 GUID 再枚举。
    static const wchar_t* classes[] = {
        L"MEDIA", L"AudioEndpoint", L"Camera", L"Image",
        L"Mouse", L"Keyboard",
    };
    std::vector<DeviceInfo> out;
    for (auto* cls : classes) {
        GUID classGuids[8]{};
        DWORD guidCount = 0;
        if (!SetupDiClassGuidsFromNameW(cls, classGuids, 8, &guidCount)) continue;
        for (DWORD g = 0; g < guidCount; ++g) {
            HDEVINFO set = SetupDiGetClassDevsW(&classGuids[g], nullptr, nullptr, DIGCF_PRESENT);
            if (set == INVALID_HANDLE_VALUE) continue;
            SP_DEVINFO_DATA devData{};
            devData.cbSize = sizeof(devData);
            for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &devData); ++i) {
                wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
                wchar_t buf[1024]{};
                DeviceInfo info;
                info.identity.type = DeviceType::PnP;
                info.state = DeviceState::Connected;
                info.lastSeen = utils::Now();
                if (SetupDiGetDeviceInstanceIdW(set, &devData, instBuf, MAX_DEVICE_ID_LEN, nullptr))
                    info.identity.instanceId = instBuf;
                if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_FRIENDLYNAME, nullptr,
                        (PBYTE)buf, sizeof(buf), nullptr))
                    info.identity.friendlyName = buf;
                else if (SetupDiGetDeviceRegistryPropertyW(set, &devData, SPDRP_DEVICEDESC, nullptr,
                        (PBYTE)buf, sizeof(buf), nullptr))
                    info.identity.friendlyName = buf;
                info.identity.description = cls;
                // 细分：Mouse/Keyboard/Camera/Image/AudioEndpoint(麦克风) → 对应外设类型
                info.identity.type = ClassifyPnpClass(cls, info.identity.friendlyName);
                utils::EnsureFriendlyName(info.identity);
                if (info.identity.instanceId.empty()) continue;
                // 过滤投屏/网络发现软件设备，与 processBroadcast 口径一致
                if (filterCastDevices_ && IsNetworkDiscoveryDeviceId(info.identity.instanceId)) continue;
                info.identity.id = L"PNP\\" + info.identity.instanceId;
                info.identity.physicalId = info.identity.instanceId;
                uint16_t vid = 0, pid = 0;
                std::wstring serial;
                utils::ParseInstanceId(info.identity.instanceId, vid, pid, serial);
                info.identity.vid = vid;
                info.identity.pid = pid;
                info.identity.serial = serial;
                out.push_back(info);
            }
            SetupDiDestroyDeviceInfoList(set);
        }
    }
    return out;
}

// v1.8.2.1 CPU 优化：轻量枚举。差分存在性判定只需要 identity.id（PNP\<instanceId>），
// 跳过 FRIENDLYNAME/DEVICEDESC 两次注册表查询、ClassifyPnpClass 与 EnsureFriendlyName
// （后者内部可能再读注册表补名称）。instanceId 查询（SetupDiGetDeviceInstanceIdW）
// 是取得 id 的唯一必要调用，保留。
std::vector<DeviceInfo> PnpMonitor::enumerateLight() {
    static const wchar_t* classes[] = {
        L"MEDIA", L"AudioEndpoint", L"Camera", L"Image",
        L"Mouse", L"Keyboard",
    };
    std::vector<DeviceInfo> out;
    for (auto* cls : classes) {
        GUID classGuids[8]{};
        DWORD guidCount = 0;
        if (!SetupDiClassGuidsFromNameW(cls, classGuids, 8, &guidCount)) continue;
        for (DWORD g = 0; g < guidCount; ++g) {
            HDEVINFO set = SetupDiGetClassDevsW(&classGuids[g], nullptr, nullptr, DIGCF_PRESENT);
            if (set == INVALID_HANDLE_VALUE) continue;
            SP_DEVINFO_DATA devData{};
            devData.cbSize = sizeof(devData);
            for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &devData); ++i) {
                wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
                DeviceInfo info;
                info.identity.type = DeviceType::PnP;
                info.state = DeviceState::Connected;
                info.lastSeen = utils::Now();
                if (!SetupDiGetDeviceInstanceIdW(set, &devData, instBuf, MAX_DEVICE_ID_LEN, nullptr))
                    continue;
                info.identity.instanceId = instBuf;
                if (info.identity.instanceId.empty()) continue;
                if (filterCastDevices_ && IsNetworkDiscoveryDeviceId(info.identity.instanceId)) continue;
                info.identity.id = L"PNP\\" + info.identity.instanceId;
                info.identity.physicalId = info.identity.instanceId;
                out.push_back(info);
            }
            SetupDiDestroyDeviceInfoList(set);
        }
    }
    return out;
}

} // namespace hl
