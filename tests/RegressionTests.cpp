// 回归测试：覆盖优化/修复过程中发现的关键缺陷
#include "TestCommon.h"
#include "Debouncer.h"
#include "RuleEngine.h"
#include "RuleStateMachine.h"
#include <chrono>
#include <thread>
#include <atomic>

using namespace hl;

void registerRegressionTests();

// ---------------------------------------------------------------- 防抖调度器

TTEST(reg_debouncer_fires_task) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    d.schedule(20, [&] { ++count; });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    bool ok = (count.load() == 1);
    d.stop();
    return ok;
}

TTEST(reg_debouncer_cancel_prevents_execution) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    auto token = d.schedule(60, [&] { ++count; });
    d.cancel(token);
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    bool ok = (count.load() == 0);
    d.stop();
    return ok;
}

// 关键回归：退出时存在未到期任务，stop() 必须及时返回（原实现 100% CPU 空转 + join 卡死）。
TTEST(reg_debouncer_stop_with_pending_tasks) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    for (int i = 0; i < 8; ++i)
        d.schedule(5000 + i * 100, [&] { ++count; }); // 远未来任务

    auto t0 = std::chrono::steady_clock::now();
    d.stop();                                          // 必须立即返回
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    return elapsed < 1000 && count.load() == 0;
}

TTEST(reg_debouncer_negative_delay_clamped) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    d.schedule(-100, [&] { ++count; });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    bool ok = (count.load() == 1);
    d.stop();
    return ok;
}

// ---------------------------------------------------------------- 状态机

TTEST(reg_sm_no_stale_token_execution) {
    // 延迟 token 被清空后，过期 token 不得触发执行
    RuleStateMachine sm(L"test");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    sm.setDelayToken(42);
    sm.setDelayToken(0); // 条件失效：清空 token
    EXPECT(!sm.beginExecute(42));
    return true;
}

TTEST(reg_sm_no_repeated_execution) {
    // 已进入 Delaying 后不得再次 tryBeginExecution
    RuleStateMachine sm(L"test");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    EXPECT(!sm.tryBeginExecution());
    return true;
}

// ---------------------------------------------------------------- 执行策略

TTEST(reg_trigger_delay_ignores_disabled_app) {
    // 禁用的程序条目不会启动，其 startupDelayMs 不得拖慢整条规则的触发延迟。
    RuleConfig r;
    r.execution.triggerDelayMs = 100;
    ApplicationConfig active;
    active.enabled = true;
    active.startupDelayMs = 300;
    ApplicationConfig inactive;
    inactive.enabled = false;
    inactive.startupDelayMs = 5000;
    r.applications = { active, inactive };
    EXPECT(ComputeTriggerDelayMs(r) == 300);

    inactive.enabled = true;
    r.applications[1] = inactive;
    EXPECT(ComputeTriggerDelayMs(r) == 5000);

    r.execution.triggerDelayMs = 9000;
    EXPECT(ComputeTriggerDelayMs(r) == 9000);
    return true;
}

void registerRegressionTests() {}
