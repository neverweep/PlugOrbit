#pragma once
// 存储设备监控：U盘 / 移动硬盘 / SD/TF 卡。
// 数据源：SetupAPI（枚举磁盘设备）+ Volume API（FindFirstVolume/挂载点）+
//         IOCTL_STORAGE_QUERY_PROPERTY（总线类型/可移动介质）+ IOCTL_STORAGE_GET_DEVICE_NUMBER
//         （把逻辑卷归属到物理磁盘）。
// 核心设计：
//  - 物理设备与逻辑卷是两级实体：
//      物理盘 id = "DISK\\<device_number>"，卷 id = "VOL\\<volume_guid>"；
//      卷的 physicalId 指向所属物理盘，类型与物理盘一致（U盘/移动硬盘/SD卡），
//      因此「U盘 + 卷标」条件直接在卷实体上命中；
//  - 物理盘到达后卷挂载通常有数百毫秒到数秒延迟：启动重试轮询
//    （默认 15 次 x 600ms），发现新卷立即产出 VolumeMounted，超时写日志放弃；
//  - 容量/卷标/盘符在卷挂载完成后才有效，属性只从挂载成功的卷上取。
#include "Types.h"
#include <dbt.h>
#include <functional>
#include <set>
#include <map>

namespace hl {

// ---- 纯函数（供单测）----
// 按总线类型 + 可移动介质分类存储设备：
//   USB 且介质可移动  -> U盘（SD 经 USB 读卡器走 USB 总线，同样归入 U盘，见文档）
//   USB 且介质固定    -> 移动硬盘（USB 外置盘）
//   SD/MMC 总线       -> SD/TF 卡（内置读卡器）
//   其余（SATA/NVMe 等固定盘）返回 Unknown，调用方跳过（不做内部盘监控）
DeviceType ClassifyStorageDevice(int busType, bool removable);

// 字节数 -> 标称容量文本（"64GB" / "1TB" / "512MB"），向上取整到整数。
std::wstring FormatCapacityText(uint64_t bytes);

class StorageMonitor {
public:
    using EventCallback = std::function<void(const DeviceEvent&)>;

    void setCallback(EventCallback cb) { callback_ = std::move(cb); }

    // 注册 DBT_DEVTYP_DEVICEINTERFACE 通知（磁盘 + 卷接口各一个句柄）。
    // 历史实现只返回第一个句柄，卷接口句柄永久泄漏；监控 stop/start 后
    // 同一窗口会叠加多份卷广播，故改为成对保存/注销。
    struct NotificationHandles {
        HDEVNOTIFY disk = nullptr;
        HDEVNOTIFY volume = nullptr;
    };
    void registerNotification(HWND hwnd, NotificationHandles& handles);
    static void unregisterNotification(const NotificationHandles& handles);

    // 处理 WM_DEVICECHANGE 广播。命中存储类设备返回 true 并填充事件；
    // 不属于存储类的广播返回 false 交由后续模块处理。
    bool processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out);

    // 全量枚举当前存储设备（物理盘 + 已挂载卷），建立快照。启动扫描用，不发事件。
    std::vector<DeviceInfo> enumerate();

    // 物理盘到达后的卷挂载等待：轮询该盘的卷，发现即产出 VolumeMounted。
    // 由 Debouncer 调度（异步补全设备属性）；重试超时后放弃并写日志。
    void waitForVolumes(DWORD deviceNumber);

    // 处理卷接口广播（分区上线）：对该盘启动一次卷挂载等待。
    void onVolumeInterfaceArrival(DWORD deviceNumber);

private:
    void emit(const DeviceEvent& e);
    void emitVolumeEvents(const std::vector<DeviceInfo>& newVolumes);

    EventCallback callback_;

    // 已知卷集合：卷实体 id（"VOL\\H:" 盘符形态）-> 挂载状态；用于卷上线的差分判断。
    // 注：卷枚举按盘符驱动（部分环境 \\?\Volume{guid} 符号链接无法解析），见 cpp。
    std::set<std::wstring> knownVolumes_;

    // 卷挂载等待中的物理盘：deviceNumber -> 已重试次数。
    std::map<DWORD, int> pendingDiskWaits_;
};

} // namespace hl
