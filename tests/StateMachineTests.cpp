#include "TestCommon.h"
#include "RuleStateMachine.h"

using namespace hl;

void registerStateMachineTests();

TTEST(sm_initial_waiting) {
    RuleStateMachine sm(L"r1");
    EXPECT(sm.status() == RuleStatus::Waiting);
    return true;
}

TTEST(sm_full_flow) {
    RuleStateMachine sm(L"r1");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.status() == RuleStatus::Matched);
    EXPECT(sm.beginDelay());
    EXPECT(sm.status() == RuleStatus::Delaying);
    sm.setDelayToken(42);
    EXPECT(sm.beginExecute(42));
    EXPECT(sm.status() == RuleStatus::Executing);
    sm.markActive();
    EXPECT(sm.status() == RuleStatus::Active);
    return true;
}

TTEST(sm_no_duplicate_trigger) {
    RuleStateMachine sm(L"r1");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.status() == RuleStatus::Matched);
    EXPECT(!sm.tryBeginExecution()); // 重复触发被拒绝
    return true;
}

TTEST(sm_stale_token_rejected) {
    RuleStateMachine sm(L"r1");
    sm.tryBeginExecution();
    sm.beginDelay();
    sm.setDelayToken(10);
    // 条件变化取消了任务：token 被清空
    sm.setDelayToken(0);
    EXPECT(!sm.beginExecute(10)); // 旧 token 无效
    return true;
}

TTEST(sm_cancel_via_wrong_token) {
    RuleStateMachine sm(L"r1");
    sm.tryBeginExecution();
    sm.beginDelay();
    sm.setDelayToken(99);
    EXPECT(!sm.beginExecute(100)); // token 不匹配
    EXPECT(sm.status() == RuleStatus::Delaying);
    return true;
}

TTEST(sm_disable_enable) {
    RuleStateMachine sm(L"r1");
    sm.disable();
    EXPECT(sm.status() == RuleStatus::Disabled);
    EXPECT(!sm.tryBeginExecution());
    sm.enable();
    EXPECT(sm.status() == RuleStatus::Waiting);
    EXPECT(sm.tryBeginExecution());
    return true;
}

TTEST(sm_unmatched_returns_waiting) {
    RuleStateMachine sm(L"r1");
    sm.tryBeginExecution();
    sm.beginDelay();
    sm.markUnmatched();
    EXPECT(sm.status() == RuleStatus::Waiting);
    return true;
}

TTEST(sm_error_recovers_on_unmatched_or_enable) {
    RuleStateMachine sm(L"r1");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    sm.setDelayToken(7);
    EXPECT(sm.beginExecute(7));
    sm.markError();
    EXPECT(sm.status() == RuleStatus::Error);
    sm.markUnmatched();
    EXPECT(sm.status() == RuleStatus::Waiting);
    EXPECT(sm.tryBeginExecution());
    sm.markError();
    sm.enable();
    EXPECT(sm.status() == RuleStatus::Waiting);
    return true;
}

TTEST(sm_disabled_not_overwritten_by_error) {
    RuleStateMachine sm(L"r1");
    sm.disable();
    sm.markError();
    EXPECT(sm.status() == RuleStatus::Disabled);
    sm.markUnmatched();
    EXPECT(sm.status() == RuleStatus::Disabled);
    return true;
}

void registerStateMachineTests() {}
