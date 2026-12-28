#pragma once
// 网络设备监控：有线网卡 / 无线网卡。
// 数据源：IP Helper（GetAdaptersAddresses / GetIfEntry2）+ WLAN API（当前连接 SSID）。
// 设计要点：
//  - 轮询式（daemon 定时器每 3 秒调用 verifyNetworkStates），不依赖 WM_DEVICECHANGE——
//    网卡插拔、Wi-Fi 关联/断开、睡眠唤醒后状态都会被下一轮轮询纠正；
//  - 状态区分三级：网卡存在（注册表内实体）/ 物理连接（MediaConnectState）/ 网络可用（OperStatus）；
//    条件匹配的「已连接」= 物理连接且接口运行状态 Up；
//  - SSID 只读「当前连接」的 WLAN_CONNECTION_ATTRIBUTES，绝不把附近扫描到的网络当作已连接；
//  - SSID 变化防抖：候选 SSID 需在下一次轮询中重复出现才确认，防抖由 daemon 侧 EventDispatcher 再兜一层；
//  - 状态稳定次数（settings.stateStableCount）：连接状态变化需连续 N 轮轮询一致才采信
//    （N=1 等价旧行为即变即报）。网络是纯轮询通道（无广播主通道），这是该设置
//    唯一正确的接线点——USB/蓝牙有 WM_DEVICECHANGE 主通道兜底，按计数拦截会永久吞事件。
#include "Types.h"
#include "NetworkStable.h"
#include <functional>
#include <map>
#include <memory>

namespace hl {

class NetworkMonitor {
public:
    using EventCallback = std::function<void(const DeviceEvent&)>;

    NetworkMonitor() = default;
    // WlanSession 是不完整类型（定义在 .cpp 匿名命名空间），析构必须放到 .cpp
    // 里，否则这里无法生成 unique_ptr 的删除代码。
    ~NetworkMonitor();

    void setCallback(EventCallback cb) { callback_ = std::move(cb); }

    // 状态稳定阈值（连续 N 轮一致才发状态事件；<=1 恢复即变即报）。设置热更新时调用。
    void setStableCountThreshold(int n) { stableCount_ = n < 1 ? 1 : n; }

    // 全量枚举当前网卡（含有线/无线），建立/刷新注册表快照。启动扫描用，不发事件。
    std::vector<DeviceInfo> enumerate();

    // 轮询校验：与上一轮快照比对，产出 NetworkConnected/Disconnected/SsidChanged 事件。
    // 返回发生变化的设备事件（已同步进 DeviceRegistry）。
    std::vector<DeviceEvent> verifyNetworkStates();

    // 查询指定无线网卡的当前 SSID（仅已连接时非空）。供轮询与测试。
    std::wstring currentSsid(const std::wstring& adapterGuid);

private:
    void emit(const DeviceEvent& e);

    // WlanSession 定义在 .cpp（不暴露 wlanapi.h 给其它翻译单元）。
    // 这里用不完整类型 + unique_ptr 延迟构造，析构函数在 .cpp 里完成。
    struct WlanSessionImpl;
    struct WlanDeleter {
        void operator()(WlanSessionImpl* p) const;
    };
    std::unique_ptr<WlanSessionImpl, WlanDeleter> wlan_;

    EventCallback callback_;

    // 上一轮轮询快照：网卡 id -> (connected, ssid)。用于差分。
    struct LastState {
        bool connected = false;
        std::wstring ssid;
    };
    std::map<std::wstring, LastState> lastStates_;

    // SSID 防抖候选：连续 N 轮一致才确认（防抖间隔 = 轮询间隔 3 秒）
    std::map<std::wstring, std::wstring> pendingSsid_;

    // 连接状态稳定候选：变化后连续 N 轮一致才确认（含计数）
    struct PendingConn {
        bool connected = false;
        int hits = 0;
    };
    std::map<std::wstring, PendingConn> pendingConn_;

    int stableCount_ = 1;             // 状态稳定阈值（settings.stateStableCount）

    bool initialized_ = false;        // 首次轮询只建基线，不发事件
};

} // namespace hl
