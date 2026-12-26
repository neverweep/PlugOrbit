#pragma once
// 显示器监听：WM_DISPLAYCHANGE + DisplayConfig API。
// 区分物理断开与逻辑禁用；显示器休眠/锁屏/睡眠不判定为物理拔出。
#include "Types.h"
#include <functional>
#include <vector>

namespace hl {

class DisplayMonitor {
public:
    // 处理 WM_DISPLAYCHANGE：重新查询 DisplayConfig，与上次快照对比，产出变化事件。
    std::vector<DeviceEvent> onDisplayChange();

    // 全量枚举当前有效显示拓扑中的显示器。
    std::vector<DeviceInfo> enumerate();

    void setCallback(std::function<void(const DeviceEvent&)> cb) { cb_ = cb; }

private:
    // 单台显示器的识别信息
    struct MonitorKey {
        std::wstring edidManufacturer;
        std::wstring edidProduct;
        std::wstring edidSerial;
        std::wstring devicePath;
        std::wstring instanceId;
        std::wstring displayName;     // 系统显示名（DISPLAY_DEVICEW.DeviceString），如 "Dell U2723QE"
        bool active = false;
        std::wstring id() const;
    };

    // 查询当前显示器快照（内部使用）
    std::vector<MonitorKey> querySnapshot();

    std::vector<MonitorKey> lastSnapshot_;
    std::function<void(const DeviceEvent&)> cb_;
};

} // namespace hl
