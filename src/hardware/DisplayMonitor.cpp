#include "DisplayMonitor.h"
#include "Utils.h"
#include "DeviceRegistry.h"
#include <algorithm>
#include <vector>

namespace hl {

namespace {

// 归一化设备标识：去掉设备接口前缀 "\\?\"，并把 '#' 还原为注册表路径中的 '\'。
// 不同系统上 EnumDisplayDevices 返回的 DeviceID 可能是 "DISPLAY\XXX\..." 形式，
// 也可能是设备接口名 "\\?\DISPLAY#XXX#..." 形式，两者指向同一个物理设备。
std::wstring normalizeDevicePath(const std::wstring& raw) {
    std::wstring s = raw;
    if (s.rfind(L"\\\\?\\", 0) == 0) s = s.substr(4);
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) out.push_back(ch == L'#' ? L'\\' : ch);
    return out;
}

// 由实例 ID 构造 Enum 注册表路径：SYSTEM\CurrentControlSet\Enum\DISPLAY\<硬件ID>\<实例ID>
// 实例 ID 的最后两段分别是硬件 ID 与实例 ID；结构不符时返回空串（跳过 EDID 读取）。
std::wstring buildEnumRegistryPath(const std::wstring& rawInstanceId) {
    std::wstring inst = normalizeDevicePath(rawInstanceId);
    size_t last = inst.find_last_of(L'\\');
    if (last == std::wstring::npos) return L"";
    std::wstring instance = inst.substr(last + 1);
    std::wstring head = inst.substr(0, last);
    size_t prev = head.find_last_of(L'\\');
    std::wstring hardware = (prev == std::wstring::npos) ? head : head.substr(prev + 1);
    if (hardware.empty() || instance.empty()) return L"";
    return L"SYSTEM\\CurrentControlSet\\Enum\\DISPLAY\\" + hardware + L"\\" + instance;
}

} // namespace

std::wstring DisplayMonitor::MonitorKey::id() const {
    if (!devicePath.empty()) return L"DISPLAY\\" + normalizeDevicePath(devicePath);
    if (!instanceId.empty()) return L"DISPLAY\\" + normalizeDevicePath(instanceId);
    return L"DISPLAY\\" + edidManufacturer + edidProduct + edidSerial;
}

// 从 EDID 块解析制造商/产品/序列号
static void parseEdid(const BYTE* edid, DWORD size, std::wstring& manuf, std::wstring& product, std::wstring& serial) {
    if (!edid || size < 20) return;
    // 制造商 ID: 2 字节，bit 10-6/5-0 为 3 个大写字母
    unsigned m = ((unsigned)edid[8] << 8) | edid[9];
    wchar_t letters[4]{};
    letters[0] = (wchar_t)(((m >> 10) & 0x1F) + L'A' - 1);
    letters[1] = (wchar_t)(((m >> 5) & 0x1F) + L'A' - 1);
    letters[2] = (wchar_t)((m & 0x1F) + L'A' - 1);
    manuf = letters;
    // 产品代码（小端）
    unsigned p = ((unsigned)edid[10]) | ((unsigned)edid[11] << 8);
    wchar_t buf[16];
    swprintf_s(buf, L"%04X", p);
    product = buf;
    // 序列号
    DWORD sn = *(DWORD*)(edid + 12);
    swprintf_s(buf, L"%08u", sn);
    serial = buf;
}

std::vector<DisplayMonitor::MonitorKey> DisplayMonitor::querySnapshot() {
    std::vector<MonitorKey> result;
    // 1) 通过 EnumDisplayDevices 获取活动显示器的设备名与 EDID
    for (DWORD i = 0; ; ++i) {
        DISPLAY_DEVICEW dd{};
        dd.cb = sizeof(dd);
        if (!EnumDisplayDevicesW(nullptr, i, &dd, 0)) break;
        // 跳过非活动显示器
        if (!(dd.StateFlags & DISPLAY_DEVICE_ACTIVE)) continue;

        MonitorKey key;
        key.devicePath = dd.DeviceName;
        key.active = true;

        // 获取子设备（显示器）以拿 EDID 与实例 ID
        DISPLAY_DEVICEW child{};
        child.cb = sizeof(child);
        if (EnumDisplayDevicesW(dd.DeviceName, 0, &child, EDD_GET_DEVICE_INTERFACE_NAME)) {
            key.instanceId = child.DeviceID;
            key.devicePath = child.DeviceName;
            // DeviceString 是 Windows 在设备管理器/显示设置里显示的型号名。
            // 优先用它，才能和用户在系统里看到的名字一致；EDID 解析仅作兜底。
            key.displayName = child.DeviceString;
        }

        // 通过注册表读取 EDID
        HKEY hKey = nullptr;
        // 实例 ID 的结构在不同系统上可能是 "DISPLAY\硬件ID\实例ID"，
        // 也可能是设备接口名 "\\?\DISPLAY#硬件ID#实例ID"；两者归一化后一致。
        std::wstring full = buildEnumRegistryPath(key.instanceId);
        if (!full.empty()) {
            if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, full.c_str(), 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
                BYTE edid[256]{};
                DWORD len = sizeof(edid);
                if (RegQueryValueExW(hKey, L"EDID", nullptr, nullptr, edid, &len) == ERROR_SUCCESS) {
                    parseEdid(edid, len, key.edidManufacturer, key.edidProduct, key.edidSerial);
                }
                RegCloseKey(hKey);
            }
        }
        result.push_back(key);
    }
    return result;
}

std::vector<DeviceInfo> DisplayMonitor::enumerate() {
    std::vector<DeviceInfo> out;
    auto snapshot = querySnapshot();
    for (const auto& k : snapshot) {
        if (!k.active) continue;
        DeviceInfo info;
        info.identity.type = DeviceType::Display;
        info.identity.instanceId = k.instanceId;
        info.identity.interfacePath = k.devicePath;
        info.identity.serial = k.edidSerial;
        info.identity.id = k.id();
        info.identity.physicalId = k.id();
        // 优先系统显示名，与设备管理器/任务管理器保持一致；缺失时回退 EDID 解析。
        if (!k.displayName.empty()) {
            info.identity.friendlyName = k.displayName;
        } else {
            info.identity.friendlyName = L"Display " + k.edidManufacturer + k.edidProduct +
                                         (k.edidSerial.empty() ? L"" : L" (#" + k.edidSerial + L")");
        }
        info.identity.description = k.devicePath;
        info.state = DeviceState::Connected;
        info.lastSeen = utils::Now();
        out.push_back(info);
    }
    return out;
}

std::vector<DeviceEvent> DisplayMonitor::onDisplayChange() {
    auto current = querySnapshot();
    std::vector<DeviceEvent> changes;

    // 构建上一次快照的索引（key -> active）
    auto keyOf = [](const MonitorKey& k) { return k.id(); };
    for (const auto& k : current) {
        std::wstring id = keyOf(k);
        bool wasActive = false;
        auto it = std::find_if(lastSnapshot_.begin(), lastSnapshot_.end(),
                               [&](const MonitorKey& old) { return keyOf(old) == id && old.active; });
        if (it != lastSnapshot_.end()) wasActive = it->active;
        if (k.active && !wasActive) {
            DeviceInfo d;
            d.identity.type = DeviceType::Display;
            d.identity.instanceId = k.instanceId;
            d.identity.interfacePath = k.devicePath;
            d.identity.serial = k.edidSerial;
            d.identity.id = id;
            d.identity.physicalId = id;
            d.identity.friendlyName = k.displayName.empty()
                ? (L"Display " + k.edidManufacturer + k.edidProduct) : k.displayName;
            d.state = DeviceState::Connected;
            d.lastSeen = utils::Now();
            DeviceRegistry::instance().setConnected(d.identity, true);
            DeviceEvent e;
            e.type = EventType::DisplayChanged;
            e.deviceId = id;
            e.physicalId = id;
            e.deviceType = DeviceType::Display;
            e.connected = true;
            e.timestamp = utils::Now();
            changes.push_back(e);
        }
    }
    for (const auto& k : lastSnapshot_) {
        std::wstring id = keyOf(k);
        bool stillActive = false;
        auto it = std::find_if(current.begin(), current.end(),
                               [&](const MonitorKey& now) { return keyOf(now) == id && now.active; });
        if (it != current.end()) stillActive = it->active;
        if (k.active && !stillActive) {
            DeviceInfo d;
            d.identity.type = DeviceType::Display;
            d.identity.id = id;
            d.identity.physicalId = id;
            d.state = DeviceState::Disconnected;
            d.lastSeen = utils::Now();
            DeviceRegistry::instance().setConnected(d.identity, false);
            DeviceEvent e;
            e.type = EventType::DisplayChanged;
            e.deviceId = id;
            e.physicalId = id;
            e.deviceType = DeviceType::Display;
            e.connected = false;
            e.timestamp = utils::Now();
            changes.push_back(e);
        }
    }
    lastSnapshot_ = current;
    return changes;
}

} // namespace hl
