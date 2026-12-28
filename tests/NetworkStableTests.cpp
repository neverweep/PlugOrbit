// 状态稳定次数（settings.stateStableCount）接线决策的单测：
// DecideStableConn 纯函数覆盖「N 轮一致才采信」的全部状态转移。
#include "TestCommon.h"
#include "NetworkStable.h"

using namespace hl;

// N=1（阈值<=1）：即变即报，等价旧行为——任意方向变化立即确认。
TTEST(stable_conn_n1_immediate) {
    // 断开->连接（obs=true, confirmed=false）
    auto d = DecideStableConn(true, false, false, false, 0, 1);
    EXPECT(d.confirm);
    EXPECT(!d.newPendingValid);
    // 连接->断开（obs=false, confirmed=true）
    d = DecideStableConn(false, true, false, false, 0, 1);
    EXPECT(d.confirm);
    // 未变化：永不确认
    EXPECT(!DecideStableConn(true, true, false, false, 0, 1).confirm);
    EXPECT(!DecideStableConn(false, false, false, false, 0, 1).confirm);
    return true;
}

// N=2：变后第 1 轮建立候选不确认，第 2 轮同方向确认。
TTEST(stable_conn_n2_requires_two_rounds) {
    // 第 1 轮观测到连接（confirmed=false）：建立候选，不确认
    auto d = DecideStableConn(true, false, false, false, 0, 2);
    EXPECT(!d.confirm);
    EXPECT(d.newPendingValid);
    EXPECT(d.newPendingConnected);
    EXPECT(d.newPendingHits == 1);
    // 第 2 轮同方向：命中 2 达到阈值 -> 确认
    d = DecideStableConn(true, false, true, true, 1, 2);
    EXPECT(d.confirm);
    EXPECT(!d.newPendingValid);
    return true;
}

// 抖动回摆：候选期间回到已采信状态 -> 清空候选，不确认。
TTEST(stable_conn_jitter_resets_candidate) {
    // 已采信 false，观测 true 建立候选
    auto d = DecideStableConn(true, false, false, false, 0, 2);
    EXPECT(d.newPendingValid);
    // 下一轮回到 false（== confirmed）-> 清空候选
    d = DecideStableConn(false, false, true, true, 1, 2);
    EXPECT(!d.confirm);
    EXPECT(!d.newPendingValid);
    return true;
}

// 候选方向翻转（true->false 来回抖）：从 1 重新计数。
TTEST(stable_conn_direction_flip_restarts_count) {
    // 已采信 true，观测 false 建立候选（hits=1）
    auto d = DecideStableConn(false, true, false, false, 0, 3);
    EXPECT(!d.confirm);
    EXPECT(d.newPendingValid);
    EXPECT(!d.newPendingConnected);
    EXPECT(d.newPendingHits == 1);
    // 下一轮观测翻回 true == confirmed -> 清空候选
    d = DecideStableConn(true, true, true, false, 1, 3);
    EXPECT(!d.confirm);
    EXPECT(!d.newPendingValid);
    // 再下一轮又观测 false -> 新候选从 1 重新开始
    d = DecideStableConn(false, true, false, false, 0, 3);
    EXPECT(d.newPendingValid);
    EXPECT(d.newPendingHits == 1);
    return true;
}

// N=3：第 3 轮才确认（阈值偏大时响应变慢但更稳）。
TTEST(stable_conn_n3_waits_third_round) {
    auto d = DecideStableConn(true, false, false, false, 0, 3);
    EXPECT(!d.confirm);
    EXPECT(d.newPendingHits == 1);
    d = DecideStableConn(true, false, true, true, 1, 3);
    EXPECT(!d.confirm);
    EXPECT(d.newPendingHits == 2);
    d = DecideStableConn(true, false, true, true, 2, 3);
    EXPECT(d.confirm);
    return true;
}

// 阈值防御：n=0 / 负数 按 1 处理（即变即报），不崩溃。
TTEST(stable_conn_threshold_guard) {
    EXPECT(DecideStableConn(true, false, false, false, 0, 0).confirm);
    EXPECT(DecideStableConn(true, false, false, false, 0, -5).confirm);
    return true;
}

// 候选期内 obs==confirmed 永不确认（闭合语义自检）。
TTEST(stable_conn_no_false_positive) {
    for (int n = 1; n <= 5; ++n) {
        EXPECT(!DecideStableConn(true, true, false, false, 0, n).confirm);
        EXPECT(!DecideStableConn(false, false, true, true, n - 1, n).newPendingValid);
    }
    return true;
}

void registerNetworkStableTests() {}
