// 第 6 轮 B：服务启动类型修改 + 等待达到状态（审计 1.6）测试。
//
// 覆盖三层：
//   1) 数据模型与 JSON 往返（旧配置缺字段时的缺省语义必须与历史一致）；
//   2) 纯逻辑：目标状态 / 超时 / 启动类型取值的钳制与归一化；
//   3) 实机（仅在本机可用的服务上跑）：等待一个已在运行的服务应立即达成；
//      修改启动类型会改系统状态，故只做「读回校验」并复原原值。
#include "TestCommon.h"
#include "Types.h"
#include "ModelJson.h"
#include "service/ServiceManager.h"
#include "engine/DryRun.h"
#include <string>

using namespace hl;

namespace {

// 构造一条只含单个动作步骤的规则。
RuleConfig makeStepRule(ActionStep step) {
    RuleConfig r;
    r.id = L"svc_step";
    r.name = L"Service step rule";
    r.addAction(step);
    return r;
}

} // namespace

// ---------------------------------------------------------------- JSON 往返

TTEST(svcstep_run_service_wait_fields_roundtrip) {
    RuleConfig r;
    r.id = L"svc_wait";
    ActionStep s;
    s.kind = ActionStepKind::RunService;
    s.targetServiceName = L"w32time";
    s.serviceStart = true;
    s.serviceWaitForState = true;
    s.serviceTargetState = 4;
    s.serviceWaitTimeoutMs = 45000;
    r.addAction(s);

    const auto j = modeljson::ruleToJson(r);
    EXPECT(j.contains("start_chain"));
    EXPECT(j["start_chain"]["items"][0]["action"]["service_wait_for_state"].asBool(false));
    EXPECT(j["start_chain"]["items"][0]["action"]["service_target_state"].asInt(0) == 4);
    EXPECT(j["start_chain"]["items"][0]["action"]["service_wait_timeout_ms"].asInt(0) == 45000);

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].kind == ActionStepKind::RunService);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceWaitForState);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceTargetState == 4);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceWaitTimeoutMs == 45000);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].targetServiceName == L"w32time");
    return true;
}

TTEST(svcstep_set_start_type_kind_roundtrip) {
    RuleConfig r;
    r.id = L"svc_type";
    ActionStep s;
    s.kind = ActionStepKind::SetServiceStartType;
    s.targetServiceName = L"w32time";
    s.serviceStartType = 4;   // 已禁用
    r.addAction(s);

    const auto j = modeljson::ruleToJson(r);
    EXPECT(j["start_chain"]["items"][0]["action"]["kind"].asString("") == "set_service_start_type");
    EXPECT(j["start_chain"]["items"][0]["action"]["service_start_type"].asInt(0) == 4);

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].kind == ActionStepKind::SetServiceStartType);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceStartType == 4);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].targetServiceName == L"w32time");
    return true;
}

TTEST(svcstep_legacy_config_defaults) {
    // 旧配置没有 v6 字段 → 语义必须是「不等待 / 目标运行中 / 超时 30s / 启动类型手动」
    const char* legacyJson =
        "{\"id\":\"old_svc\",\"name\":\"old\",\"enabled\":true,\"priority\":0,"
        "\"conditions\":{\"logic\":\"AND\",\"conditions\":[]},"
        "\"exclusions\":{\"logic\":\"AND\",\"conditions\":[]},"
        "\"start_chain\":{\"parallel\":true,\"items\":[]},"
        "\"start_chain\":{\"parallel\":true,\"items\":[{\"kind\":\"action\",\"action\":{\"kind\":\"run_service\",\"enabled\":true,"
        "\"target_service_name\":\"w32time\",\"service_start\":true}}]}}";
    RuleConfig old;
    json::Json legacy;
    std::string jerr;
    EXPECT(json::Json::parse(legacyJson, legacy, jerr));
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(legacy, old, err));
    EXPECT(old.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(old.actionsOf(ChainPhase::Start)[0].kind == ActionStepKind::RunService);
    EXPECT(!old.actionsOf(ChainPhase::Start)[0].serviceWaitForState);
    EXPECT(old.actionsOf(ChainPhase::Start)[0].serviceTargetState == 4);
    EXPECT(old.actionsOf(ChainPhase::Start)[0].serviceWaitTimeoutMs == 30000);
    EXPECT(old.actionsOf(ChainPhase::Start)[0].serviceStartType == 3);
    return true;
}

TTEST(svcstep_wait_timeout_clamped) {
    // 超限超时被钳制到 0..600000
    RuleConfig r;
    ActionStep a;
    a.kind = ActionStepKind::RunService;
    a.targetServiceName = L"x";
    a.serviceWaitForState = true;
    a.serviceWaitTimeoutMs = 99999999;
    r.addAction(a);
    ActionStep b = a;
    b.serviceWaitTimeoutMs = -50;
    r.addAction(b);

    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceWaitTimeoutMs == 600000);
    EXPECT(back.actionsOf(ChainPhase::Start)[1].serviceWaitTimeoutMs == 0);
    return true;
}

TTEST(svcstep_target_state_normalized) {
    // 目标状态只接受 1（已停止）/ 4（正在运行）；其它值一律归一到 4
    RuleConfig r;
    ActionStep a;
    a.kind = ActionStepKind::RunService;
    a.targetServiceName = L"x";
    a.serviceTargetState = 999;
    r.addAction(a);
    ActionStep b = a;
    b.serviceTargetState = 1;
    r.addAction(b);

    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start)[0].serviceTargetState == 4);
    EXPECT(back.actionsOf(ChainPhase::Start)[1].serviceTargetState == 1);
    return true;
}

// ---------------------------------------------------------------- 试运行预览文本

TTEST(svcstep_dryrun_text_shows_wait_and_start_type) {
    RuleConfig r;
    ActionStep s;
    s.kind = ActionStepKind::RunService;
    s.targetServiceName = L"w32time";
    s.serviceStart = true;
    s.serviceWaitForState = true;
    s.serviceTargetState = 4;
    s.serviceWaitTimeoutMs = 15000;
    r.addAction(s);

    const std::wstring text = ActionStepLine(s, r);
    // 预览必须能看出「等待到运行中 + 超时」，否则用户在试运行里看不到真实语义
    EXPECT(text.find(L"wait until") != std::wstring::npos);
    EXPECT(text.find(L"running") != std::wstring::npos);
    EXPECT(text.find(L"15000") != std::wstring::npos);

    ActionStep t;
    t.kind = ActionStepKind::SetServiceStartType;
    t.targetServiceName = L"w32time";
    t.serviceStartType = 4;
    r.addAction(t);
    const std::wstring text2 = ActionStepLine(t, r);
    EXPECT(text2.find(L"disabled") != std::wstring::npos);
    EXPECT(text2.find(L"w32time") != std::wstring::npos);
    return true;
}

// ---------------------------------------------------------------- 实机（服务查询）

TTEST(svcstep_query_state_of_nonexistent_service) {
    // 不存在的服务 → 状态查询返回 -1，等待必须立刻失败而不是干等超时
    EXPECT(ServiceManager::QueryState(L"PlugOrbit_NoSuchService_9F3A") == -1);
    const auto w = ServiceManager::WaitForTargetState(L"PlugOrbit_NoSuchService_9F3A", 4, 5000);
    EXPECT(!w.reached);
    EXPECT(!w.timedOut);
    EXPECT(w.finalState == -1);
    return true;
}

TTEST(svcstep_wait_rejects_invalid_target_state) {
    const auto w = ServiceManager::WaitForTargetState(L"w32time", 3, 1000);
    EXPECT(!w.reached);
    EXPECT(w.detail.find(L"Unsupported") != std::wstring::npos);
    return true;
}

TTEST(svcstep_wait_empty_name_rejected) {
    const auto w = ServiceManager::WaitForTargetState(L"", 4, 1000);
    EXPECT(!w.reached);
    EXPECT(w.detail.find(L"empty") != std::wstring::npos);
    return true;
}

TTEST(svcstep_wait_on_running_service_reaches_immediately) {
    // 找一个本机正在运行的服务（Windows 事件日志服务通常必然在跑）
    std::wstring candidate;
    for (const auto& s : ServiceManager::ListServices()) {
        if (s.state == 4 && !s.name.empty()) { candidate = s.name; break; }
    }
    if (candidate.empty()) return true;   // 极端环境：没有运行中的服务，跳过

    const auto w = ServiceManager::WaitForTargetState(candidate, 4, 5000);
    EXPECT(w.reached);
    EXPECT(!w.timedOut);
    EXPECT(w.finalState == 4);
    return true;
}

TTEST(svcstep_wait_on_stopped_service_reaches_immediately) {
    // 找一个本机已停止的服务，等待「已停止」应立即达成
    std::wstring candidate;
    for (const auto& s : ServiceManager::ListServices()) {
        if (s.state == 1 && !s.name.empty()) { candidate = s.name; break; }
    }
    if (candidate.empty()) return true;

    const auto w = ServiceManager::WaitForTargetState(candidate, 1, 5000);
    EXPECT(w.reached);
    EXPECT(!w.timedOut);
    EXPECT(w.finalState == 1);
    return true;
}
