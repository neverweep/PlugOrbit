#include "StorageMonitor.h"
#include "DeviceRegistry.h"
#include "Debouncer.h"
#include "Logger.h"
#include "Utils.h"

#include <setupapi.h>
#include <winioctl.h>
#include <dbt.h>
#include <algorithm>

#ifndef MAX_DEVICE_ID_LEN
#define MAX_DEVICE_ID_LEN 200
#endif

namespace hl {

// ---------------------------------------------------------------- 纯函数（可单测）

// 按总线类型 + 可移动介质分类存储设备：
//   USB 且介质可移动  -> U盘（SD 经 USB 读卡器走 USB 总线，同样归入 U盘，见文档）
//   USB 且介质固定    -> 移动硬盘（USB 外置盘）
//   SD/MMC 总线       -> SD/TF 卡（内置读卡器）
//   其余（SATA/NVMe 等固定盘）返回 Unknown，调用方跳过（不做内部盘监控）
DeviceType ClassifyStorageDevice(int busType, bool removable) {
    switch (busType) {
    case BusTypeUsb:
        return removable ? DeviceType::UsbFlashDrive : DeviceType::PortableHardDrive;
    case BusTypeSd:
    case BusTypeMmc:
        return DeviceType::SdCard;
    default:
        return DeviceType::Unknown;
    }
}

// 字节数 -> 标称容量文本（"64GB" / "1TB" / "512MB"），向上取整到整数。
std::wstring FormatCapacityText(uint64_t bytes) {
    wchar_t buf[32]{};
    if (bytes >= 1024ull * 1024 * 1024 * 1024) {
        swprintf(buf, 32, L"%lluTB",
                 (bytes + (1024ull * 1024 * 1024 * 1024) - 1) / (1024ull * 1024 * 1024 * 1024));
    } else if (bytes >= 1024ull * 1024 * 1024) {
        swprintf(buf, 32, L"%lluGB", (bytes + (1024ull * 1024 * 1024) - 1) / (1024ull * 1024 * 1024));
    } else if (bytes >= 1024ull * 1024) {
        swprintf(buf, 32, L"%lluMB", (bytes + (1024ull * 1024) - 1) / (1024ull * 1024));
    } else {
        swprintf(buf, 32, L"%lluB", bytes);
    }
    return buf;
}

namespace {

// 从 STORAGE_DEVICE_DESCRIPTOR 按偏移提取字符串字段
std::wstring DescString(const STORAGE_DEVICE_DESCRIPTOR* d, DWORD offset, DWORD totalSize) {
    if (offset == 0 || offset >= totalSize) return {};
    const char* s = reinterpret_cast<const char*>(d) + offset;
    return utils::Trim(utils::Utf8ToWide(std::string(s)));
}

// 打开设备句柄（读写访问不需要，查询属性用 0 访问权即可）
HANDLE OpenDevice(const std::wstring& path) {
    return ::CreateFileW(path.c_str(), 0,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
}

struct DiskProps {
    std::wstring vendor;
    std::wstring product;
    std::wstring serial;
    int busType = 0;
    bool removable = false;
    DWORD deviceNumber = DWORD(-1);
    uint64_t capacityBytes = 0;
    bool ok = false;
};

// 查询磁盘/卷的属性。path 可以是磁盘接口路径或 "\\.\X:" 卷路径。
DiskProps QueryDiskProps(const std::wstring& path) {
    DiskProps out;
    HANDLE h = OpenDevice(path);
    if (h == INVALID_HANDLE_VALUE) return out;

    // 1) 设备号：把卷/分区归属到物理盘的关键
    STORAGE_DEVICE_NUMBER number{};
    DWORD ret = 0;
    if (::DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, nullptr, 0,
                          &number, sizeof(number), &ret, nullptr)) {
        out.deviceNumber = number.DeviceNumber;
    }

    // 2) 设备描述符：厂商/产品/序列号/总线/可移动介质
    std::vector<BYTE> buf(4096);
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    if (::DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query),
                          buf.data(), static_cast<DWORD>(buf.size()), &ret, nullptr)) {
        auto* d = reinterpret_cast<STORAGE_DEVICE_DESCRIPTOR*>(buf.data());
        out.vendor = DescString(d, d->VendorIdOffset, ret);
        out.product = DescString(d, d->ProductIdOffset, ret);
        out.serial = DescString(d, d->SerialNumberOffset, ret);
        out.busType = d->BusType;
        out.removable = d->RemovableMedia != FALSE;
        out.ok = true;
    }

    // 3) 磁盘容量（卷上调用会失败，失败即忽略）
    DISK_GEOMETRY geo{};
    if (::DeviceIoControl(h, IOCTL_DISK_GET_DRIVE_GEOMETRY, nullptr, 0,
                          &geo, sizeof(geo), &ret, nullptr)) {
        const LONG longPerCyl = geo.SectorsPerTrack * geo.BytesPerSector;
        out.capacityBytes = static_cast<uint64_t>(geo.Cylinders.QuadPart) *
                            geo.TracksPerCylinder * static_cast<uint64_t>(longPerCyl);
    }

    ::CloseHandle(h);
    return out;
}

// 组装物理盘实体
DeviceInfo MakePhysicalDisk(const DiskProps& p, const std::wstring& interfacePath,
                            const std::wstring& instanceId) {
    DeviceInfo info;
    const DeviceType type = ClassifyStorageDevice(p.busType, p.removable);
    info.identity.type = type;
    info.identity.instanceId = instanceId;
    info.identity.interfacePath = interfacePath;
    info.identity.friendlyName = (p.vendor + L" " + p.product);
    utils::Trim(info.identity.friendlyName);
    if (info.identity.friendlyName.empty())
        info.identity.friendlyName = DeviceTypeText(type);
    info.identity.description = L"Storage device";
    info.identity.serial = p.serial;
    info.identity.id = L"DISK\\" + std::to_wstring(p.deviceNumber);
    info.identity.physicalId = info.identity.id;
    info.state = DeviceState::Connected;
    info.lastSeen = utils::Now();

    info.attributes[L"device_number"] = std::to_wstring(p.deviceNumber);
    info.attributes[L"bus_type"] = std::to_wstring(p.busType);
    info.attributes[L"media"] = L"physical";
    info.attributes[L"interface_path"] = interfacePath;
    if (!p.vendor.empty()) info.attributes[L"vendor"] = p.vendor;
    if (!p.product.empty()) info.attributes[L"product"] = p.product;
    if (p.capacityBytes > 0) {
        info.attributes[L"capacity_bytes"] = std::to_wstring(p.capacityBytes);
        info.attributes[L"capacity_text"] = FormatCapacityText(p.capacityBytes);
    }
    return info;
}

// 枚举所有已挂载卷，返回 (guid, props, letters) 列表；filterDisk 为 -1 时不筛
struct VolumeEntry {
    std::wstring guid;              // 形如 \\?\Volume{...}（不含末尾反斜杠）
    DiskProps props;
    std::wstring letters;           // "D:F:" 风格盘符串
};

std::vector<VolumeEntry> EnumerateVolumes(int filterDiskNumber) {
    std::vector<VolumeEntry> out;
    wchar_t volName[MAX_PATH]{};
    HANDLE find = ::FindFirstVolumeW(volName, MAX_PATH);
    if (find == INVALID_HANDLE_VALUE) return out;
    do {
        std::wstring guid = volName;
        VolumeEntry e;
        e.guid = guid;
        e.props = QueryDiskProps(guid);
        if (filterDiskNumber >= 0 &&
            (e.props.deviceNumber == DWORD(-1) ||
             static_cast<int>(e.props.deviceNumber) != filterDiskNumber)) {
            continue;
        }

        // 挂载点（盘符）
        DWORD letterBytes = 0;
        ::GetVolumePathNamesForVolumeNameW(guid.c_str(), nullptr, 0, &letterBytes);
        std::vector<wchar_t> letters(letterBytes > 0 ? letterBytes : 4, L'\0');
        if (::GetVolumePathNamesForVolumeNameW(guid.c_str(), letters.data(),
                                               letterBytes, &letterBytes)) {
            for (const wchar_t* p = letters.data(); p && *p; p += wcslen(p) + 1) {
                if (!e.letters.empty()) e.letters += L";";
                e.letters += p;
            }
        }
        out.push_back(std::move(e));
    } while (::FindNextVolumeW(find, volName, MAX_PATH));
    ::FindVolumeClose(find);
    return out;
}

} // namespace

// ---------------------------------------------------------------- 通知注册

HDEVNOTIFY StorageMonitor::registerNotification(HWND hwnd) {
    // 只过滤磁盘与卷接口，避免所有接口广播都进本模块
    static const GUID guids[] = {
        GUID_DEVINTERFACE_DISK,
        GUID_DEVINTERFACE_VOLUME,
    };
    HDEVNOTIFY first = nullptr;
    for (const auto& g : guids) {
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = g;
        HDEVNOTIFY h = ::RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
        if (first == nullptr) first = h;
    }
    return first;
}

void StorageMonitor::unregisterNotification(HDEVNOTIFY h) {
    if (h) ::UnregisterDeviceNotification(h);
}

// ---------------------------------------------------------------- 广播处理

bool StorageMonitor::processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out) {
    if (!hdr || hdr->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) return false;
    auto* iface = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(hdr);
    const bool arrival = eventType == DBT_DEVICEARRIVAL;
    const bool remove = eventType == DBT_DEVICEREMOVECOMPLETE;
    if (!arrival && !remove) return false;

    const bool isDisk = iface->dbcc_classguid == GUID_DEVINTERFACE_DISK;
    const bool isVolume = iface->dbcc_classguid == GUID_DEVINTERFACE_VOLUME;
    if (!isDisk && !isVolume) return false;

    const std::wstring path = iface->dbcc_name;
    if (path.empty()) return false;

    if (isDisk && arrival) {
        // 物理盘到达：查询属性 -> 入库 -> 触发卷挂载等待
        const DiskProps props = QueryDiskProps(path);
        const DeviceType type = ClassifyStorageDevice(props.busType, props.removable);
        if (type == DeviceType::Unknown || props.deviceNumber == DWORD(-1)) return false;

        DeviceInfo disk = MakePhysicalDisk(props, path, L"");
        DeviceRegistry::instance().setConnected(disk.identity, true);
        DeviceRegistry::instance().upsert(disk);

        out.type = EventType::DeviceArrival;
        out.deviceId = disk.identity.id;
        out.physicalId = disk.identity.physicalId;
        out.deviceType = disk.identity.type;
        out.connected = true;
        out.timestamp = utils::Now();

        HL_LOG(2, EventType::DeviceArrival, disk.identity.friendlyName, L"", L"Storage device arrival",
               DeviceTypeText(disk.identity.type));

        waitForVolumes(props.deviceNumber);
        return true;
    }

    if (isDisk && remove) {
        // 移除时设备已不在，无法查询设备号：按接口路径反查注册表里的物理盘
        for (const auto& d : DeviceRegistry::instance().list()) {
            if (d.identity.type == DeviceType::Volume) continue;
            auto it = d.attributes.find(L"interface_path");
            if (it == d.attributes.end() || it->second != path) continue;

            DeviceRegistry::instance().setConnected(d.identity, false);
            out.type = EventType::DeviceRemove;
            out.deviceId = d.identity.id;
            out.physicalId = d.identity.physicalId;
            out.deviceType = d.identity.type;
            out.connected = false;
            out.timestamp = utils::Now();

            // 该盘的所有卷一起标记卸载
            const std::wstring diskId = d.identity.id;
            for (const auto& v : DeviceRegistry::instance().list()) {
                if (v.identity.physicalId != diskId || v.identity.type != DeviceType::Volume) continue;
                DeviceRegistry::instance().setConnected(v.identity, false);
                DeviceEvent ev;
                ev.type = EventType::VolumeUnmounted;
                ev.deviceId = v.identity.id;
                ev.physicalId = v.identity.physicalId;
                ev.deviceType = v.identity.type;
                ev.connected = false;
                ev.timestamp = utils::Now();
                emit(ev);
            }
            return true;
        }
        return false;
    }

    if (isVolume && arrival) {
        // 分区/卷上线：解析设备号后启动一次卷挂载等待（物理盘可能早已在位）。
        // 设备号查不到对应盘时 waitForVolumes 会自行放弃，此处无需过滤。
        const DiskProps props = QueryDiskProps(path);
        if (props.deviceNumber != DWORD(-1)) {
            onVolumeInterfaceArrival(props.deviceNumber);
        }
        return true;   // 卷广播被吸收，不产生独立事件（由 waitForVolumes 统一产出）
    }
    return false;
}

// ---------------------------------------------------------------- 卷挂载等待

void StorageMonitor::onVolumeInterfaceArrival(DWORD deviceNumber) {
    // 卷接口到达视为挂载推进信号：启动一轮等待（计数保留，避免无限重试叠加）
    pendingDiskWaits_.try_emplace(deviceNumber, 0);
    waitForVolumes(deviceNumber);
}

void StorageMonitor::waitForVolumes(DWORD deviceNumber) {
    const std::wstring diskId = L"DISK\\" + std::to_wstring(deviceNumber);
    DeviceInfo disk;
    const bool diskKnown = DeviceRegistry::instance().get(diskId, disk);
    if (!diskKnown) return;

    // 枚举该盘的卷，找尚未登记的
    std::vector<DeviceInfo> newVolumes;
    for (const auto& e : EnumerateVolumes(static_cast<int>(deviceNumber))) {
        std::wstring guid = e.guid;
        // 统一 GUID 形态：去掉 \\?\ 前缀与末尾反斜杠
        if (guid.compare(0, 4, L"\\\\?\\") == 0) guid = guid.substr(4);
        if (!guid.empty() && guid.back() == L'\\') guid.pop_back();

        DeviceInfo info;
        info.identity.type = disk.identity.type;    // 卷与物理盘同一二级分类
        info.identity.instanceId = guid;
        info.identity.friendlyName = disk.identity.friendlyName;
        info.identity.description = L"Logical volume";
        info.identity.serial = disk.identity.serial;
        info.identity.id = L"VOL\\" + guid;
        info.identity.physicalId = diskId;
        info.state = DeviceState::Connected;
        info.lastSeen = utils::Now();

        info.attributes[L"device_number"] = std::to_wstring(deviceNumber);
        info.attributes[L"media"] = L"volume";
        info.attributes[L"mounted"] = e.letters.empty() ? L"0" : L"1";
        if (!e.letters.empty()) {
            info.attributes[L"drive_letter"] = e.letters;
            // 卷标/容量只在有盘符时有效
            wchar_t label[256]{};
            wchar_t fs[64]{};
            DWORD serialNum = 0, flags = 0, maxLen = 0;
            const std::wstring root = e.letters.substr(0, e.letters.find(L';'));
            if (::GetVolumeInformationW(root.c_str(), label, 256, &serialNum,
                                        &maxLen, &flags, fs, 64)) {
                info.attributes[L"volume_label"] = label;
                if (wcslen(label) > 0) info.identity.friendlyName =
                    std::wstring(label) + L" (" + disk.identity.friendlyName + L")";
            }
            ULARGE_INTEGER total{}, freeBytes{};
            if (::GetDiskFreeSpaceExW(root.c_str(), nullptr, &total, &freeBytes)) {
                info.attributes[L"capacity_bytes"] = std::to_wstring(total.QuadPart);
                info.attributes[L"capacity_text"] = FormatCapacityText(total.QuadPart);
            }
        }

        DeviceInfo existing;
        if (!DeviceRegistry::instance().get(info.identity.id, existing) ||
            existing.state != DeviceState::Connected) {
            DeviceRegistry::instance().upsert(info);
            newVolumes.push_back(info);
        }
        knownVolumes_.insert(info.identity.id);
    }

    if (!newVolumes.empty()) {
        // 新卷上线：VolumeMounted 事件（属性已在实体上，规则立即可匹配）
        emitVolumeEvents(newVolumes);
        pendingDiskWaits_.erase(deviceNumber);
        return;
    }

    // 没等到卷：重试，最多 15 次 x 600ms ≈ 9 秒，超时放弃
    int& tries = pendingDiskWaits_[deviceNumber];
    if (++tries > 15) {
        HL_LOG(1, EventType::Warning, disk.identity.friendlyName, L"", L"Volume mount wait",
               L"Timeout: physical disk arrived but no volume mount detected");
        pendingDiskWaits_.erase(deviceNumber);
        return;
    }
    Debouncer::instance().schedule(600, [this, deviceNumber] {
        waitForVolumes(deviceNumber);
    });
}

void StorageMonitor::emitVolumeEvents(const std::vector<DeviceInfo>& volumes) {
    for (const auto& v : volumes) {
        DeviceEvent e;
        e.type = EventType::VolumeMounted;
        e.deviceId = v.identity.id;
        e.physicalId = v.identity.physicalId;
        e.deviceType = v.identity.type;
        e.connected = true;
        e.timestamp = utils::Now();
        emit(e);
    }
}

// ---------------------------------------------------------------- 全量枚举

std::vector<DeviceInfo> StorageMonitor::enumerate() {
    std::vector<DeviceInfo> out;

    // 1) 物理盘：SetupAPI 枚举磁盘接口
    HDEVINFO set = ::SetupDiGetClassDevsW(&GUID_DEVINTERFACE_DISK, nullptr, nullptr,
                                          DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVICE_INTERFACE_DATA ifData{};
        ifData.cbSize = sizeof(ifData);
        for (DWORD i = 0; ::SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_DISK,
                                                        i, &ifData); ++i) {
            DWORD bytes = 0;
            ::SetupDiGetDeviceInterfaceDetailW(set, &ifData, nullptr, 0, &bytes, nullptr);
            if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
            std::vector<BYTE> buf(bytes);
            auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buf.data());
            detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
            SP_DEVINFO_DATA devData{};
            devData.cbSize = sizeof(devData);
            if (!::SetupDiGetDeviceInterfaceDetailW(set, &ifData, detail, bytes, nullptr, &devData))
                continue;

            wchar_t instId[MAX_DEVICE_ID_LEN]{};
            ::SetupDiGetDeviceInstanceIdW(set, &devData, instId, MAX_DEVICE_ID_LEN, nullptr);

            const DiskProps props = QueryDiskProps(detail->DevicePath);
            const DeviceType type = ClassifyStorageDevice(props.busType, props.removable);
            if (type == DeviceType::Unknown || props.deviceNumber == DWORD(-1)) continue;

            DeviceInfo disk = MakePhysicalDisk(props, detail->DevicePath, instId);
            out.push_back(std::move(disk));
        }
        ::SetupDiDestroyDeviceInfoList(set);
    }

    // 2) 卷：按设备号挂到对应物理盘下
    std::map<std::wstring, DeviceInfo> diskById;
    for (const auto& d : out) diskById[d.identity.id] = d;
    for (const auto& e : EnumerateVolumes(-1)) {
        if (e.props.deviceNumber == DWORD(-1)) continue;
        const std::wstring diskId = L"DISK\\" + std::to_wstring(e.props.deviceNumber);
        auto it = diskById.find(diskId);
        if (it == diskById.end()) continue;   // 不是我们跟踪的可移动盘

        std::wstring guid = e.guid;
        if (guid.compare(0, 4, L"\\\\?\\") == 0) guid = guid.substr(4);
        if (!guid.empty() && guid.back() == L'\\') guid.pop_back();
        DeviceInfo info;
        info.identity.type = it->second.identity.type;
        info.identity.instanceId = guid;
        info.identity.friendlyName = it->second.identity.friendlyName;
        info.identity.description = L"Logical volume";
        info.identity.serial = it->second.identity.serial;
        info.identity.id = L"VOL\\" + guid;
        info.identity.physicalId = diskId;
        info.state = e.letters.empty() ? DeviceState::Disconnected : DeviceState::Connected;
        info.lastSeen = utils::Now();
        info.attributes[L"device_number"] = std::to_wstring(e.props.deviceNumber);
        info.attributes[L"media"] = L"volume";
        info.attributes[L"mounted"] = e.letters.empty() ? L"0" : L"1";
        if (!e.letters.empty()) {
            info.attributes[L"drive_letter"] = e.letters;
            wchar_t label[256]{};
            DWORD serialNum = 0, flags = 0, maxLen = 0;
            const std::wstring root = e.letters.substr(0, e.letters.find(L';'));
            if (::GetVolumeInformationW(root.c_str(), label, 256, &serialNum,
                                        &maxLen, &flags, nullptr, 0)) {
                if (wcslen(label) > 0) {
                    info.attributes[L"volume_label"] = label;
                    info.identity.friendlyName =
                        std::wstring(label) + L" (" + it->second.identity.friendlyName + L")";
                }
            }
            ULARGE_INTEGER total{}, freeBytes{};
            if (::GetDiskFreeSpaceExW(root.c_str(), nullptr, &total, &freeBytes)) {
                info.attributes[L"capacity_bytes"] = std::to_wstring(total.QuadPart);
                info.attributes[L"capacity_text"] = FormatCapacityText(total.QuadPart);
            }
        }
        knownVolumes_.insert(info.identity.id);
        out.push_back(std::move(info));
    }
    return out;
}

// ---------------------------------------------------------------- 事件

void StorageMonitor::emit(const DeviceEvent& e) {
    if (callback_) callback_(e);
}

} // namespace hl
