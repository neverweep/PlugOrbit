#include "StorageMonitor.h"
#include "DeviceRegistry.h"
#include "Debouncer.h"
#include "Logger.h"
#include "Utils.h"

#include <setupapi.h>
#include <winioctl.h>
#include <dbt.h>
#include <algorithm>
#include <atomic>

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
    bool opened = false;   // CreateFileW 是否成功（区分「打不开」与「IOCTL 失败」）
    DWORD openErr = 0;     // 打开失败时的 GetLastError（诊断用）
};

// 查询磁盘/卷的属性。path 可以是磁盘接口路径或 "\\.\X:" 卷路径。
DiskProps QueryDiskProps(const std::wstring& path) {
    DiskProps out;
    HANDLE h = OpenDevice(path);
    if (h == INVALID_HANDLE_VALUE) {
        out.openErr = ::GetLastError();
        return out;
    }
    out.opened = true;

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

// 枚举已挂载卷（按盘符驱动），返回 (盘符根, props) 列表；filterDisk 为 -1 时不筛。
// 实测部分系统环境 \\?\Volume{...} 卷 GUID 符号链接无法解析（CreateFileW err=3，
// 挂载管理器符号链接缺失），而 \\.\X: 盘符设备路径稳定可开且
// IOCTL_STORAGE_GET_DEVICE_NUMBER 盘号正确 —— 因此卷枚举一律走盘符路径。
// 附带收益：无介质的空读卡器槽位（err=21 NOT_READY）天然被 opened 过滤掉。
struct VolumeEntry {
    std::wstring letterRoot;        // 形如 "H:"（文件系统根 = letterRoot + "\\"）
    DiskProps props;
    bool mounted = false;           // 盘符下有文件系统（卷标或容量至少一项可查询）
};

std::vector<VolumeEntry> EnumerateVolumes(int filterDiskNumber) {
    std::vector<VolumeEntry> out;
    const DWORD mask = ::GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        VolumeEntry e;
        e.letterRoot = std::wstring(1, static_cast<wchar_t>(L'A' + i)) + L":";
        e.props = QueryDiskProps(L"\\\\.\\" + e.letterRoot);
        if (!e.props.opened) continue;   // 打不开 = 无介质/未就绪/网络断开，跳过
        // 盘符存在但无文件系统 = 空读卡器槽位/BitLocker 锁定盘：不算已挂载卷，
        // 否则会伪装成 mounted=1 实体干扰「已挂载」类条件的真假边沿。
        const std::wstring rootProbe = e.letterRoot + L"\\";
        wchar_t probeLabel[64]{};
        ULARGE_INTEGER probeTotal{};
        e.mounted = ::GetVolumeInformationW(rootProbe.c_str(), probeLabel, 64,
                                            nullptr, nullptr, nullptr, nullptr, 0) ||
                    ::GetDiskFreeSpaceExW(rootProbe.c_str(), nullptr, &probeTotal, nullptr);
        if (!e.mounted) continue;
        if (filterDiskNumber >= 0 &&
            (e.props.deviceNumber == DWORD(-1) ||
             static_cast<int>(e.props.deviceNumber) != filterDiskNumber)) {
            continue;
        }
        out.push_back(std::move(e));
    }
    return out;
}

} // namespace

// ---------------------------------------------------------------- 通知注册

void StorageMonitor::registerNotification(HWND hwnd, NotificationHandles& handles) {
    // 只过滤磁盘与卷接口，避免所有接口广播都进本模块；两个句柄分别保存以便完整注销。
    auto reg = [hwnd](const GUID& guid) {
        DEV_BROADCAST_DEVICEINTERFACE_W filter{};
        filter.dbcc_size = sizeof(filter);
        filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
        filter.dbcc_classguid = guid;
        return ::RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
    };
    handles.disk = reg(GUID_DEVINTERFACE_DISK);
    handles.volume = reg(GUID_DEVINTERFACE_VOLUME);
}

void StorageMonitor::unregisterNotification(const NotificationHandles& handles) {
    if (handles.disk) ::UnregisterDeviceNotification(handles.disk);
    if (handles.volume) ::UnregisterDeviceNotification(handles.volume);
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

        // 重插失效化：盘重新到达即意味着其旧卷必经卸载。若 remove 广播丢失或
        // interface_path 匹配失败，旧卷会残留 Connected，导致两个后果：
        //   1) waitForVolumes 把重插的卷当「已存在」→ 超时且不产出 VolumeMounted；
        //   2) 规则引擎错过 false 边沿 → 重挂载的 true 无跳变，边沿触发失效。
        // 此处主动失效同盘号残留卷并补发 VolumeUnmounted，保证事件边沿完整。
        {
            int invalidated = 0;
            const std::wstring devNumAttr = std::to_wstring(props.deviceNumber);
            for (const auto& v : DeviceRegistry::instance().list()) {
                if (v.identity.type != DeviceType::Volume) continue;
                auto it = v.attributes.find(L"device_number");
                if (it == v.attributes.end() || it->second != devNumAttr) continue;
                if (v.state != DeviceState::Connected) continue;
                DeviceRegistry::instance().setConnected(v.identity, false);
                ++invalidated;
                DeviceEvent ev;
                ev.type = EventType::VolumeUnmounted;
                ev.deviceId = v.identity.id;
                ev.physicalId = v.identity.physicalId;
                ev.deviceType = v.identity.type;
                ev.connected = false;
                ev.timestamp = utils::Now();
                emit(ev);
            }
            if (invalidated > 0) {
                HL_LOG(1, EventType::Warning, disk.identity.friendlyName, L"", L"Storage re-arrival",
                       L"Invalidated " + std::to_wstring(invalidated) +
                       L" stale volume(s) before mount wait");
            }
        }

        // 新的物理盘到达 = 新一轮挂载等待，重置上一轮的补探计数
        pendingDiskWaits_.erase(props.deviceNumber);
        waitForVolumes(props.deviceNumber);
        return true;
    }

    if (isDisk && remove) {
        // 移除时设备已不在，无法查询设备号：按接口路径反查注册表里的物理盘。
        // 大小写不敏感比对：dbcc_name 与 SetupAPI DevicePath 的大小写不保证一致。
        bool matched = false;
        for (const auto& d : DeviceRegistry::instance().list()) {
            if (d.identity.type == DeviceType::Volume) continue;
            auto it = d.attributes.find(L"interface_path");
            if (it == d.attributes.end() || _wcsicmp(it->second.c_str(), path.c_str()) != 0) continue;
            matched = true;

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
        if (!matched) {
            // 诊断：remove 广播未匹配到任何注册盘。卷失效化由到达侧兜底，
            // 此日志用于确认 remove 路径是否真的失配（路径形态/大小写问题）。
            HL_LOG(1, EventType::Warning, L"", L"", L"Disk remove unmatched",
                   L"remove broadcast len=" + std::to_wstring(path.size()) +
                   L", no registry disk with matching interface_path");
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
    // 盘已拔出/断开时终止残留的延迟补探，避免旧定时器在盘号被系统复用后误注册卷
    if (!diskKnown || disk.state != DeviceState::Connected) {
        pendingDiskWaits_.erase(deviceNumber);
        return;
    }

    // 枚举该盘的卷，找尚未登记的
    std::vector<DeviceInfo> newVolumes;
    for (const auto& e : EnumerateVolumes(static_cast<int>(deviceNumber))) {
        DeviceInfo info;
        info.identity.type = disk.identity.type;    // 卷与物理盘同一二级分类
        info.identity.instanceId = e.letterRoot;
        info.identity.friendlyName = disk.identity.friendlyName;
        info.identity.description = L"Logical volume";
        info.identity.serial = disk.identity.serial;
        info.identity.id = L"VOL\\" + e.letterRoot;
        info.identity.physicalId = diskId;
        info.state = DeviceState::Connected;
        info.lastSeen = utils::Now();

        info.attributes[L"device_number"] = std::to_wstring(deviceNumber);
        info.attributes[L"media"] = L"volume";
        info.attributes[L"mounted"] = L"1";
        info.attributes[L"drive_letter"] = e.letterRoot;
        // 卷标/容量在挂载完成后查询（盘符存在即已挂载）
        {
            wchar_t label[256]{};
            wchar_t fs[64]{};
            DWORD serialNum = 0, flags = 0, maxLen = 0;
            const std::wstring root = e.letterRoot + L"\\";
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
                // 剩余空间阈值（审计 1.10）：freeBytes 此前弃用，现存为属性供条件消费
                info.attributes[L"free_bytes"] = std::to_wstring(freeBytes.QuadPart);
                info.attributes[L"free_text"] = FormatCapacityText(freeBytes.QuadPart);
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

    // 没等到卷：重试，最多 15 次 x 600ms ≈ 9 秒。部分设备（安全软件扫描、
    // 慢速挂载管理器）挂载可能远超 9 秒：超时后再以 5 秒间隔补探 3 次，
    // 仍无卷才放弃，避免「挂载晚于放弃点」导致卷永远不注册。
    int& tries = pendingDiskWaits_[deviceNumber];
    if (++tries > 15) {
        if (tries <= 18) {   // 迟挂载补探：5s x 3
            Debouncer::instance().schedule(5000, [this, deviceNumber] {
                waitForVolumes(deviceNumber);
            });
            return;
        }
        // 终止诊断：全量枚举当前可见卷（不过滤盘号），输出盘符清单辅助定位。
        const auto probe = EnumerateVolumes(-1);
        std::wstring devs;
        for (size_t i = 0; i < probe.size() && i < 12; ++i) {
            if (i) devs += L",";
            devs += probe[i].letterRoot;
        }
        HL_LOG(1, EventType::Warning, disk.identity.friendlyName, L"", L"Volume mount wait",
               L"Timeout: physical disk arrived but no volume mount detected");
        HL_LOG(1, EventType::Warning, disk.identity.friendlyName, L"", L"Volume mount wait",
               L"Probe: " + std::to_wstring(probe.size()) + L" volumes, dev=[" + devs + L"]");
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

    // 2) 卷：按设备号挂到对应物理盘下（盘符驱动，见 EnumerateVolumes 注释）
    std::map<std::wstring, DeviceInfo> diskById;
    for (const auto& d : out) diskById[d.identity.id] = d;
    for (const auto& e : EnumerateVolumes(-1)) {
        if (e.props.deviceNumber == DWORD(-1)) continue;
        const std::wstring diskId = L"DISK\\" + std::to_wstring(e.props.deviceNumber);
        auto it = diskById.find(diskId);
        if (it == diskById.end()) continue;   // 不是我们跟踪的可移动盘

        DeviceInfo info;
        info.identity.type = it->second.identity.type;
        info.identity.instanceId = e.letterRoot;
        info.identity.friendlyName = it->second.identity.friendlyName;
        info.identity.description = L"Logical volume";
        info.identity.serial = it->second.identity.serial;
        info.identity.id = L"VOL\\" + e.letterRoot;
        info.identity.physicalId = diskId;
        info.state = DeviceState::Connected;
        info.lastSeen = utils::Now();
        info.attributes[L"device_number"] = std::to_wstring(e.props.deviceNumber);
        info.attributes[L"media"] = L"volume";
        info.attributes[L"mounted"] = L"1";
        info.attributes[L"drive_letter"] = e.letterRoot;
        const std::wstring root = e.letterRoot + L"\\";
        {
            wchar_t label[256]{};
            DWORD serialNum = 0, flags = 0, maxLen = 0;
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
                // 剩余空间阈值（审计 1.10）：freeBytes 此前弃用，现存为属性供条件消费
                info.attributes[L"free_bytes"] = std::to_wstring(freeBytes.QuadPart);
                info.attributes[L"free_text"] = FormatCapacityText(freeBytes.QuadPart);
            }
        }
        knownVolumes_.insert(info.identity.id);
        out.push_back(std::move(info));
    }

    // 一次性诊断（每次会话仅首轮）：卷枚举概览（盘符驱动）。dev=-1 或缺号 =
    // IOCTL 查盘号失败，无法归属物理盘；正常应显示各盘符与其物理盘号。
    static std::atomic<bool> volumeDiagLogged{ false };
    if (!volumeDiagLogged.exchange(true)) {
        const auto probe = EnumerateVolumes(-1);
        std::wstring detail;
        for (size_t i = 0; i < probe.size() && i < 16; ++i) {
            if (i) detail += L";";
            detail += probe[i].letterRoot +
                      L",dev=" + std::to_wstring(probe[i].props.deviceNumber) +
                      L",ok=" + std::to_wstring(probe[i].props.ok ? 1 : 0);
        }
        HL_LOG(1, EventType::Warning, L"", L"", L"Volume enumerate",
               L"count=" + std::to_wstring(probe.size()) + (detail.empty() ? L"" : L" [" + detail + L"]"));
    }
    return out;
}

// ---------------------------------------------------------------- 事件

void StorageMonitor::emit(const DeviceEvent& e) {
    if (callback_) callback_(e);
}

} // namespace hl
