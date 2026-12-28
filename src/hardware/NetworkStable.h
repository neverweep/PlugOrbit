#pragma once
// 连接状态稳定确认决策（纯函数，无系统依赖，可单测）。
// 状态稳定次数（settings.stateStableCount）在 NetworkMonitor 轮询差分层消费：
// 网络是纯轮询通道（无 WM_DEVICECHANGE 主通道），变化需连续 N 轮一致才发
// NetworkConnected/Disconnected 事件；N=1 等价旧行为（即变即报）。
// USB/蓝牙有广播主通道兜底，不适用按 stableCount 拦截（会被永久吞事件）。

#include <string>

namespace hl {

/// <summary>
/// 连接状态稳定确认的一轮决策。
/// 输入：本轮观测 obs、已采信状态 confirmed；pendingValid=false 表示无候选；
///       pendingConnected/pendingHits 为候选取向与已累计命中轮数；n 为阈值（<1 按 1）。
/// 输出：confirm=true 表示本轮应发出状态事件（调用方随后更新已采信状态并清空候选）；
///       否则若 newPendingValid 为真则建立/更新候选 (obs, hits)。
/// 语义：
///   obs == confirmed        -> 不发事件，清空候选（抖动回摆）；
///   obs != confirmed, n<=1  -> 立即确认（即变即报，等价旧行为）；
///   obs != confirmed, n>1   -> 同方向候选计数 +1，达到 n 确认；不同方向或无候选
///                              则建立候选 (obs, 1)。
/// </summary>
struct StableConnDecision {
    bool confirm = false;
    bool newPendingValid = false;     // false = 清空候选
    bool newPendingConnected = false;
    int  newPendingHits = 0;
};

inline StableConnDecision DecideStableConn(bool obs, bool confirmed,
                                           bool pendingValid, bool pendingConnected,
                                           int pendingHits, int n) {
    StableConnDecision d;
    const int threshold = n < 1 ? 1 : n;
    if (obs == confirmed) {
        // 回到了已采信状态：丢弃未完成的候选（抖动回摆）
        return d;
    }
    if (threshold <= 1) {
        d.confirm = true;
        return d;
    }
    if (pendingValid && pendingConnected == obs) {
        const int hits = pendingHits + 1;
        if (hits >= threshold) {
            d.confirm = true;
            return d;
        }
        d.newPendingValid = true;
        d.newPendingConnected = obs;
        d.newPendingHits = hits;
        return d;
    }
    // 新候选（或候选方向翻转）：从 1 重新计数
    d.newPendingValid = true;
    d.newPendingConnected = obs;
    d.newPendingHits = 1;
    return d;
}

} // namespace hl
