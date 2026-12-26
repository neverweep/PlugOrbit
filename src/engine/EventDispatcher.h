#pragma once
// 事件分发器：接收设备事件，做防抖与重复抑制后交给规则引擎。
// 硬件监听层通过它把事件交给规则引擎，二者解耦。
#include "Types.h"
#include <functional>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace hl {

class EventDispatcher {
public:
    static EventDispatcher& instance();

    // 设置最终事件处理器（通常是 RuleEngine::onDeviceEvent）
    void setHandler(std::function<void(const DeviceEvent&)> handler) { handler_ = handler; }

    // 派发设备事件：应用防抖（延时后重新读取真实状态）与重复抑制。
    void dispatch(const DeviceEvent& e);

    // 暂停监控（与 dispatch 中的读取共用 mu_，避免数据竞争）
    void setPaused(bool p) { std::lock_guard<std::mutex> lk(mu_); paused_ = p; }

private:
    EventDispatcher() = default;
    EventDispatcher(const EventDispatcher&) = delete;
    EventDispatcher& operator=(const EventDispatcher&) = delete;

    mutable std::mutex mu_;
    std::function<void(const DeviceEvent&)> handler_;
    bool paused_ = false;
    // 重复事件抑制：deviceId -> (上次处理时间, 上次状态)。
    // 必须把状态纳入键：同一设备在防抖窗口内先连接再断开时，
    // 反向事件不能被当作"重复"吞掉，否则规则状态会永久卡在 Active。
    struct LastProcessed {
        TimePoint time{};
        bool connected = false;
    };
    std::unordered_map<std::wstring, LastProcessed> lastProcessed_;
};

} // namespace hl
