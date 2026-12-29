#include "UsbMonitor.h"
#include "Utils.h"
#include "DeviceRegistry.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <algorithm>

#ifndef MAX_DEVICE_ID_LEN
#define MAX_DEVICE_ID_LEN 200
#endif

// USB 设备接口类 GUID: {A5DCBF10-6530-11D2-901F-00C04FB951ED}
static const GUID USB_DEVICE_INTERFACE_GUID =
    {0xA5DCBF10, 0x6530, 0x11D2, {0x90, 0x1F, 0x00, 0xC0, 0x4F, 0xB9, 0x51, 0xED}};

namespace hl {

HDEVNOTIFY UsbMonitor::registerNotification(HWND hwnd) {
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = USB_DEVICE_INTERFACE_GUID;
    return RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
}

void UsbMonitor::unregisterNotification(HDEVNOTIFY h) {
    if (h) UnregisterDeviceNotification(h);
}

bool UsbMonitor::processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out) {
    if (!hdr || hdr->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) return false;
    auto* iface = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(hdr);
    std::wstring path = iface->dbcc_name;
    if (path.empty()) return false;

    bool arrival = (eventType == DBT_DEVICEARRIVAL);
    bool remove = (eventType == DBT_DEVICEREMOVECOMPLETE);
    if (!arrival && !remove) return false;

    DeviceInfo info = describe(path, arrival);
    if (info.identity.id.empty()) return false;

    // 更新注册表快照
    auto updated = DeviceRegistry::instance().setConnected(info.identity, arrival);

    out.type = arrival ? EventType::DeviceArrival : EventType::DeviceRemove;
    out.deviceId = info.identity.id;
    out.physicalId = info.identity.physicalId;
    out.deviceType = DeviceType::USB;
    out.connected = arrival;
    out.timestamp = utils::Now();
    return true;
}

// 从设备接口路径提取设备实例 ID 部分（路径中的 # 替换为 \）
static std::wstring instanceIdFromPath(const std::wstring& path) {
    std::wstring s = path;
    std::replace(s.begin(), s.end(), L'#', L'\\');
    // 接口路径通常形如 \\?\usb#vid_xxxx&pid_xxxx#serial#{guid}
    // 去掉开头的 \\?\ 与结尾的 {guid}
    size_t guid = s.find_last_of(L'{');
    if (guid != std::wstring::npos) s = s.substr(0, guid);
    if (s.size() >= 4 && s.substr(0, 4) == L"\\\\?\\") s = s.substr(4);
    // 取 usb\... 之后的部分作为实例 ID
    size_t usb = utils::ToLower(s).find(L"usb\\");
    if (usb != std::wstring::npos) s = s.substr(usb);
    return s;
}

// 通过 SetupAPI 获取设备的父设备实例 ID（物理设备分组键）
static std::wstring parentInstanceId(const std::wstring& instanceId) {
    DEVINST devInst = 0;
    if (CM_Locate_DevNodeW(&devInst, (DEVINSTID_W)instanceId.c_str(), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
        return {};
    DEVINST parent = 0;
    if (CM_Get_Parent(&parent, devInst, 0) != CR_SUCCESS) return instanceId;
    wchar_t buf[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Device_IDW(parent, buf, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS)
        return instanceId;
    // 向上再找一级，跳过 USB 根集线器/端口，尽量定位到物理设备
    DEVINST grand = 0;
    wchar_t grandBuf[MAX_DEVICE_ID_LEN]{};
    if (CM_Get_Parent(&grand, parent, 0) == CR_SUCCESS &&
        CM_Get_Device_IDW(grand, grandBuf, MAX_DEVICE_ID_LEN, 0) == CR_SUCCESS) {
        std::wstring g = grandBuf;
        if (g.find(L"USB\\ROOT_HUB") == std::wstring::npos &&
            utils::ToLower(g).find(L"usb\\root") == std::wstring::npos &&
            g.find(L"HUB") == std::wstring::npos) {
            return g;
        }
    }
    return buf;
}

DeviceInfo UsbMonitor::describe(const std::wstring& interfacePath, bool connected) {
    DeviceInfo info;
    info.identity.type = DeviceType::USB;
    info.identity.interfacePath = interfacePath;
    info.state = connected ? DeviceState::Connected : DeviceState::Disconnected;
    info.lastSeen = utils::Now();

    std::wstring instanceId = instanceIdFromPath(interfacePath);
    info.identity.instanceId = instanceId;

    // 解析 VID/PID/序列号
    uint16_t vid = 0, pid = 0;
    std::wstring serial;
    utils::ParseInstanceId(instanceId, vid, pid, serial);
    info.identity.vid = vid;
    info.identity.pid = pid;
    info.identity.serial = serial;

    // 通过 SetupAPI 查询友好名称与硬件 ID。
    // 关键：SetupDiGetDeviceInterfaceDetailW 必须两阶段调用——先用 NULL 取所需字节数，
    // 再分配缓冲区重调，devData 才会被真正填充。此前传 nullptr 大小 0 会失败，
    // 导致 devData 全空、所有 DEVICEDESC/FRIENDLYNAME 查询落空，设备名只能退回 VID/PID 机器码。
    HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        if (SetupDiOpenDeviceInterfaceW(set, interfacePath.c_str(), 0, &ifData)) {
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
                        info.identity.description = buf;

                    wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
                    if (SetupDiGetDeviceInstanceIdW(set, &devData, instBuf, MAX_DEVICE_ID_LEN, nullptr))
                        info.identity.instanceId = instBuf;
                }
            }
        }
        SetupDiDestroyDeviceInfoList(set);
    }

    // SetupAPI 常常拿不到 FRIENDLYNAME，直接显示 VID/PID 或接口路径难以辨认。
    // 统一在这里把机器码改写成「厂商 + 类别」的可读名称。
    utils::EnsureFriendlyName(info.identity);

    // 物理分组键：优先父设备实例 ID，否则用 VID+PID+序列号
    info.identity.physicalId = parentInstanceId(info.identity.instanceId);
    if (info.identity.physicalId.empty()) {
        info.identity.physicalId = vid && pid ? utils::MakeVidPid(vid, pid) + L"\\" + serial : info.identity.instanceId;
    }

    // 规范化唯一键：优先完整实例 ID
    info.identity.id = info.identity.instanceId.empty()
        ? interfacePath
        : L"USB\\" + info.identity.instanceId;
    return info;
}

std::vector<DeviceInfo> UsbMonitor::enumerate() {
    std::vector<DeviceInfo> out;
    HDEVINFO set = SetupDiGetClassDevsW(&USB_DEVICE_INTERFACE_GUID, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &USB_DEVICE_INTERFACE_GUID, i, &ifData); ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifData, nullptr, 0, &needed, nullptr);
        if (needed == 0) continue;
        std::vector<BYTE> buf(needed);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devData{};
        devData.cbSize = sizeof(devData);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, needed, nullptr, &devData)) {
            out.push_back(describe(detail->DevicePath, true));
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

// v1.8.2.1 CPU 优化：轻量枚举。v1.8.2.2 修复：instanceId 必须来自
// SetupDiGetDeviceInstanceIdW（与 describe 相同的规范化来源），不能从
// interfacePath 字符串解析——字符串解析产物是小写、带 usb\ 前缀和尾反斜杠的
// 变体（USB\usb\vid_...\...\），与 describe 的规范 id（USB\USB\VID_...\...）
// 永不相等，导致 verifyUsbPnpStates 的差分把「已登记的规范设备」判为不存在，
// 同时把字符串变体当作新设备 upsert——设备列表出现大量空名设备且每 10 秒重建。
// SetupDiGetDeviceInterfaceDetailW（取得 DevicePath 的必要调用）之后再查一次
// InstanceId，每设备共 2 次 API 往返，仍远轻于 describe 的 10+ 次注册表/CFG 往返。
std::vector<DeviceInfo> UsbMonitor::enumerateLight() {
    std::vector<DeviceInfo> out;
    HDEVINFO set = SetupDiGetClassDevsW(&USB_DEVICE_INTERFACE_GUID, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return out;
    SP_DEVICE_INTERFACE_DATA ifData{};
    ifData.cbSize = sizeof(ifData);
    for (DWORD i = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &USB_DEVICE_INTERFACE_GUID, i, &ifData); ++i) {
        DWORD needed = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifData, nullptr, 0, &needed, nullptr);
        if (needed == 0) continue;
        std::vector<BYTE> buf(needed);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        SP_DEVINFO_DATA devData{};
        devData.cbSize = sizeof(devData);
        if (!SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, needed, nullptr, &devData)) continue;
        wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
        if (!SetupDiGetDeviceInstanceIdW(set, &devData, instBuf, MAX_DEVICE_ID_LEN, nullptr)) continue;
        DeviceInfo info;
        info.identity.type = DeviceType::USB;
        info.state = DeviceState::Connected;
        info.identity.interfacePath = detail->DevicePath;
        info.identity.instanceId = instBuf;
        if (info.identity.instanceId.empty()) continue;
        info.identity.id = L"USB\\" + info.identity.instanceId;
        out.push_back(info);
    }
    SetupDiDestroyDeviceInfoList(set);
    return out;
}

} // namespace hl
