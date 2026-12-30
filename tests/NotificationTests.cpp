// Windows 通知决策 / 结果聚合 / 配置往返单测（审计 1.11）。
#include "TestCommon.h"
#include "NotificationPolicy.h"
#include "RunResultAggregator.h"
#include "ModelJson.h"
#include "Json.h"

using namespace hl;
using json::Json;

TTEST(notification_master_and_rule_switch) {
    Settings s;
    RunOutcome ok{2, 0};
    // 默认总开关关闭、规则开关关闭 -> 一律不发
    EXPECT(!DecideRunNotification(s, false, ok).shouldSend);
    EXPECT(!DecideRunNotification(s, true, ok).shouldSend);

    s.notificationsEnabled = true;
    EXPECT(!DecideRunNotification(s, false, ok).shouldSend);   // 规则开关独立生效
    const auto d = DecideRunNotification(s, true, ok);
    EXPECT(d.shouldSend);
    EXPECT(d.kind == RunNotificationKind::Success);
    return true;
}

TTEST(notification_category_switches_and_partial_failure) {
    Settings s;
    s.notificationsEnabled = true;
    const RunOutcome allOk{3, 0};
    const RunOutcome allFail{0, 2};
    const RunOutcome partial{2, 1};

    // 分项开关：成功 / 失败各自独立
    s.notifyOnSuccess = false;
    EXPECT(!DecideRunNotification(s, true, allOk).shouldSend);
    s.notifyOnSuccess = true;
    EXPECT(DecideRunNotification(s, true, allOk).kind == RunNotificationKind::Success);

    s.notifyOnFailure = false;
    EXPECT(!DecideRunNotification(s, true, allFail).shouldSend);
    EXPECT(!DecideRunNotification(s, true, partial).shouldSend);
    s.notifyOnFailure = true;
    EXPECT(DecideRunNotification(s, true, allFail).kind == RunNotificationKind::Failure);
    EXPECT(DecideRunNotification(s, true, partial).kind == RunNotificationKind::PartialFailure);

    // 无动作结果不发通知
    EXPECT(!DecideRunNotification(s, true, RunOutcome{}).shouldSend);
    return true;
}

TTEST(notification_text_bilingual) {
    const auto zh = BuildRunNotificationText(L"插入耳机", RunNotificationKind::PartialFailure, false);
    EXPECT(zh.title.find(L"部分失败") != std::wstring::npos);
    EXPECT(zh.body.find(L"插入耳机") != std::wstring::npos);
    const auto en = BuildRunNotificationText(L"Headset", RunNotificationKind::Success, true);
    EXPECT(en.title.find(L"Run succeeded") != std::wstring::npos);
    EXPECT(en.body.find(L"Headset") != std::wstring::npos);
    const auto fail = BuildRunNotificationText(L"", RunNotificationKind::Failure, false);
    EXPECT(fail.title.find(L"运行失败") != std::wstring::npos);
    EXPECT(fail.body.find(L"未命名规则") != std::wstring::npos);
    return true;
}

TTEST(notification_run_result_aggregator) {
    auto& a = RunResultAggregator::instance();
    EXPECT(!a.finish(L"never_started").anySuccess());
    a.begin(L"rule_a");
    a.begin(L"rule_b");
    a.record(L"rule_a", true);
    a.record(L"rule_a", false);
    a.record(L"rule_a", true);
    a.record(L"rule_b", false);
    const auto ra = a.finish(L"rule_a");
    EXPECT(ra.successCount == 2 && ra.failureCount == 1);
    const auto rb = a.finish(L"rule_b");
    EXPECT(rb.successCount == 0 && rb.failureCount == 1);
    // finish 后再次 begin 干净重置
    a.begin(L"rule_a");
    const auto ra2 = a.finish(L"rule_a");
    EXPECT(ra2.successCount == 0 && ra2.failureCount == 0);
    return true;
}

TTEST(notification_json_roundtrip) {
    Settings s;
    s.notificationsEnabled = true;
    s.notifyOnSuccess = false;
    s.notifyOnFailure = true;
    const Json sj = modeljson::settingsToJson(s);
    EXPECT(sj["notifications_enabled"].asBool(false));
    EXPECT(!sj["notify_on_success"].asBool(true));
    EXPECT(sj["notify_on_failure"].asBool(false));
    Settings back;
    modeljson::settingsFromJson(sj, back);
    EXPECT(back.notificationsEnabled);
    EXPECT(!back.notifyOnSuccess);
    EXPECT(back.notifyOnFailure);

    // 增量覆盖：缺键保留现值
    Json partial = Json::object();
    partial["notifications_enabled"] = false;
    modeljson::settingsFromJson(partial, back);
    EXPECT(!back.notificationsEnabled);
    EXPECT(!back.notifyOnSuccess);
    EXPECT(back.notifyOnFailure);

    RuleConfig r;
    r.id = L"notify_rule";
    r.notifyOnExecution = true;
    const Json rj = modeljson::ruleToJson(r);
    EXPECT(rj["notify_on_execution"].asBool(false));
    RuleConfig rback;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(rj, rback, err));
    EXPECT(rback.notifyOnExecution);
    return true;
}
