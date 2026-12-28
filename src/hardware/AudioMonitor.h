#pragma once
// 音频设备监控（第 4 轮续，审计 1.3）：Core Audio MMDevice 枚举 + 热插拔事件。
//
// 设计（只读事件+条件，先不做带恢复的切换动作）：
//  - 枚举 Render（扬声器/耳机/HDMI 输出）与 Capture（麦克风/线路输入）两类端点；
//  - 端点状态映射：DEVICE_STATE_ACTIVE -> Connected，其余 -> Disconnected。
//    这样「拔掉耳机」= 端点从 ACTIVE 变 NOTPRESENT/UNPLUGGED，差分即产出
//    断开事件；「插入耳机」反之。
//  - 设备 id：AUDIO\<MMDevice id>（稳定唯一，与 PnP 的 PNP\... 条目互不冲突）；
//  - 轮询差分（3 秒一轮，与网络轮询同车）：Core Audio 在端点变化时推
//    IMMNotificationClient 回调，但该回调需要独立 COM 线程/消息泵；本轮
//    先做轮询差分（与 NetworkMonitor 同构，简单可靠，无额外线程）。
//    后续可加 IMMNotificationClient 事件驱动。
#include "Types.h"
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace hl {

class AudioMonitor {
public:
    using EventCallback = std::function<void(const DeviceEvent&)>;

    AudioMonitor() = default;
    ~AudioMonitor() = default;

    void setCallback(EventCallback cb) { callback_ = std::move(cb); }

    // 全量枚举当前音频端点（Render + Capture）。启动扫描用：只建基线，不发事件。
    std::vector<DeviceInfo> enumerate();

    // 轮询校验：与上次快照差分，产出到达/移除事件（首次调用只建基线）。
    // 返回发生变化的设备事件（已同步进 DeviceRegistry）。
    std::vector<DeviceEvent> verifyAudioStates();

    // 当前是否有音频端点（供测试/诊断）。
    size_t endpointCount() const { return lastState_.size(); }

private:
    // 注意：IMMDeviceEnumerator 不能跳调用缓存——每次 enumerate() 都在自己
    // CoInitializeEx/CoUninitialize 成对内创建并释放 COM 对象，避免在已关闭公寓上使用。

    // 上次快照：设备 id -> connected
    std::map<std::wstring, bool> lastState_;
    bool initialized_ = false;
    EventCallback callback_;
};

} // namespace hl
