// 试运行与设备分组的纯逻辑断言。
// 关键点：全部断言走 ConditionEval / DryRun 的真实函数，不复制求值逻辑；
// 进程状态由测试注入，避免"真机恰好不触发"掩盖缺陷。
#include "TestCommon.h"
#include "DryRun.h"
#include "ConditionEval.h"
#include "ConfigManager.h"
#include "ModelJson.h"
#include <algorithm>

using namespace hl;

namespace {

DeviceInfo Dev(const std::wstring& id, DeviceState state, bool ignored = false,
               const std::wstring& name = L"") {
    DeviceInfo d;
    d.identity.id = id;
    d.identity.friendlyName = name.empty() ? id : name;
    d.state = state;
    d.ignored = ignored;
    return d;
}

DeviceMeta Meta(const std::wstring& id, const std::wstring& group) {
    DeviceMeta m;
    m.deviceId = id;
    m.group = group;
    return m;
}

ConditionNode Leaf(const std::wstring& target, ConditionState state = ConditionState::Connected) {
    ConditionNode n;
    n.deviceId = target;
    n.state = state;
    return n;
}

ApplicationConfig App(const std::wstring& name, const std::wstring& path,
                      InstancePolicy policy = InstancePolicy::Skip, int delay = 0) {
    ApplicationConfig a;
    a.id = name;
    a.name = name;
    a.path = path;
    a.instancePolicy = policy;
    a.startupDelayMs = delay;
    return a;
}

} // namespace

TTEST(dryrun_condition_explains_nested_logic) {
    ConditionGroup inner;
    inner.logic = LogicOp::And;
    inner.children.push_back(Leaf(L"a"));
    inner.children.push_back(Leaf(L"b"));

    ConditionGroup root;
    root.logic = LogicOp::Or;
    ConditionNode g;
    g.isGroup = true;
    g.group = inner;
    root.children.push_back(g);
    root.children.push_back(Leaf(L"c"));

    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected), Dev(L"b", DeviceState::Disconnected),
                    Dev(L"c", DeviceState::Connected) };
    auto eval = EvaluateConditionGroupDetailed(root, MakeDeviceStateGetter(ctx.devices, ctx.metas));
    EXPECT(eval.met);                                   // 左组不满足，右叶满足 → OR 成立
    EXPECT(eval.isGroup);
    EXPECT(eval.logic == LogicOp::Or);
    EXPECT(eval.children.size() == 2);
    EXPECT(!eval.children[0].met);
    EXPECT(eval.children[0].isGroup);
    EXPECT(eval.children[0].children.size() == 2);
    EXPECT(eval.children[0].children[0].met);
    EXPECT(!eval.children[0].children[1].met);
    EXPECT(!eval.children[0].detail.empty());
    return true;
}

TTEST(dryrun_group_any_connected) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected), Dev(L"b", DeviceState::Disconnected) };
    ctx.metas = { Meta(L"a", L"办公"), Meta(L"b", L"办公") };
    auto get = MakeDeviceStateGetter(ctx.devices, ctx.metas);
    EXPECT(get(L"group:办公", ConditionState::AnyConnected));
    EXPECT(get(L"group:办公", ConditionState::Connected));
    EXPECT(!get(L"group:办公", ConditionState::AllConnected));
    EXPECT(get(L"group:办公", ConditionState::Disconnected));
    EXPECT(!get(L"group:办公", ConditionState::AllDisconnected));
    return true;
}

TTEST(dryrun_group_all_connected) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected), Dev(L"b", DeviceState::Connected) };
    ctx.metas = { Meta(L"a", L"办公"), Meta(L"b", L"办公") };
    auto get = MakeDeviceStateGetter(ctx.devices, ctx.metas);
    EXPECT(get(L"group:办公", ConditionState::AllConnected));
    EXPECT(!get(L"group:办公", ConditionState::AllDisconnected));
    return true;
}

TTEST(dryrun_group_empty_never_matches) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Disconnected) };
    ctx.metas = { Meta(L"a", L"其它") };
    auto get = MakeDeviceStateGetter(ctx.devices, ctx.metas);
    // 空组不能因为 AllDisconnected 的" vacuous truth "而误触发规则。
    EXPECT(!get(L"group:不存在", ConditionState::AllDisconnected));
    EXPECT(!get(L"group:不存在", ConditionState::Disconnected));
    return true;
}

TTEST(dryrun_group_ignored_excluded) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected, true), Dev(L"b", DeviceState::Disconnected) };
    ctx.metas = { Meta(L"a", L"办公"), Meta(L"b", L"办公") };
    auto get = MakeDeviceStateGetter(ctx.devices, ctx.metas);
    EXPECT(!get(L"group:办公", ConditionState::AnyConnected));
    EXPECT(get(L"group:办公", ConditionState::AllDisconnected)); // 只剩 b，确实全未连接
    return true;
}

TTEST(dryrun_group_target_parsing) {
    EXPECT(IsGroupTarget(L"group:直播设备"));
    EXPECT(!IsGroupTarget(L"046D:C52B"));
    EXPECT(!IsGroupTarget(L"group:"));
    EXPECT(GroupNameOf(L"group:直播设备") == L"直播设备");
    EXPECT(GroupNameOf(L"046D:C52B").empty());
    return true;
}

TTEST(dryrun_action_launch_when_not_running) {
    DryRunContext ctx;
    RuleConfig r;
    r.name = L"规则";
    r.applications.push_back(App(L"记事本", L"C:\\notepad.exe"));
    Config cfg;
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(plans.size() == 1);
    EXPECT(plans[0].actions.size() == 1);
    EXPECT(plans[0].actions[0].action == PlannedAction::Launch);
    EXPECT(!plans[0].actions[0].reason.empty());
    return true;
}

TTEST(dryrun_action_skip_and_activate) {
    DryRunContext ctx;
    ctx.running[L"C:\\app.exe"] = 1234;
    Config cfg;
    RuleConfig r;
    r.applications.push_back(App(L"跳过", L"C:\\app.exe", InstancePolicy::Skip));
    r.applications.push_back(App(L"激活", L"C:\\app.exe", InstancePolicy::Activate));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(plans[0].actions[0].action == PlannedAction::SkipAlreadyRunning);
    EXPECT(plans[0].actions[1].action == PlannedAction::ActivateExisting);
    return true;
}

TTEST(dryrun_action_single_instance_and_new) {
    DryRunContext ctx;
    ctx.running[L"C:\\app.exe"] = 1234;
    OwnedProcess owned;
    owned.executablePath = L"C:\\app.exe";
    ctx.owned.push_back(owned);
    Config cfg;
    RuleConfig r;
    r.applications.push_back(App(L"单实例", L"C:\\app.exe", InstancePolicy::SingleInstance));
    r.applications.push_back(App(L"新实例", L"C:\\app.exe", InstancePolicy::NewInstance));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(plans[0].actions[0].action == PlannedAction::SingleInstanceSkip);
    EXPECT(plans[0].actions[1].action == PlannedAction::Launch);
    return true;
}

TTEST(dryrun_action_missing_path) {
    DryRunContext ctx;
    Config cfg;
    RuleConfig r;
    r.applications.push_back(App(L"空路径", L""));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(plans[0].actions[0].action == PlannedAction::MissingPath);
    EXPECT(PlannedActionText(PlannedAction::MissingPath) == L"Missing path");
    return true;
}

TTEST(dryrun_delay_is_max_of_applications) {
    DryRunContext ctx;
    Config cfg;
    RuleConfig r;
    r.applications.push_back(App(L"a", L"C:\\a.exe", InstancePolicy::Skip, 500));
    r.applications.push_back(App(L"b", L"C:\\b.exe", InstancePolicy::Skip, 3000));
    r.applications.push_back(App(L"c", L"C:\\c.exe", InstancePolicy::Skip, 1000));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(plans[0].delayMs == 3000);
    EXPECT(plans[0].actions[1].delayMs == 3000);
    return true;
}

TTEST(dryrun_disabled_rule_still_explains) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected) };
    Config cfg;
    RuleConfig r;
    r.enabled = false;
    r.conditions.children.push_back(Leaf(L"a"));
    r.applications.push_back(App(L"a", L"C:\\a.exe"));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);
    EXPECT(!plans[0].enabled);
    EXPECT(plans[0].matched);          // 条件成立与是否启用是两件事
    EXPECT(plans[0].actions.size() == 1);
    return true;
}

TTEST(dryrun_draft_rules_use_independent_metas) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected) };
    std::vector<DeviceMeta> metas = { Meta(L"a", L"草稿组") };
    RuleConfig draft;
    draft.name = L"草稿";
    draft.conditions.children.push_back(Leaf(L"group:草稿组"));
    draft.applications.push_back(App(L"a", L"C:\\a.exe"));
    auto plans = BuildDryRunForRules({ draft }, ctx, metas);
    EXPECT(plans.size() == 1);
    EXPECT(plans[0].matched);
    EXPECT(plans[0].conditions.children[0].met);
    return true;
}

TTEST(dryrun_json_fields_complete) {
    DryRunContext ctx;
    ctx.devices = { Dev(L"a", DeviceState::Connected) };
    ctx.running[L"C:\\notepad.exe"] = 42;   // 让 Activate 策略走"激活已有窗口"分支
    Config cfg;
    RuleConfig r;
    r.id = L"rule-1";
    r.name = L"试运行规则";
    r.conditions.children.push_back(Leaf(L"a"));
    r.applications.push_back(App(L"记事本", L"C:\\notepad.exe", InstancePolicy::Activate, 800));
    cfg.rules.push_back(r);
    auto plans = BuildDryRun(cfg, ctx);

    json::Json root = json::Json::object();
    json::Json arr = json::Json::array();
    for (const auto& p : plans) arr.push_back(modeljson::rulePlanToJson(p));
    root["rules"] = arr;
    std::string text;
    EXPECT(ConfigManager::serialize(cfg, text));

    json::Json parsed;
    std::string err;
    EXPECT(json::Json::parse(root.dump(), parsed, err));
    EXPECT(parsed["rules"].isArray());
    EXPECT(parsed["rules"].size() == 1);
    const auto& jr = parsed["rules"][0];
    EXPECT(jr["id"].asString() == "rule-1");
    EXPECT(jr["matched"].asBool(false));
    EXPECT(jr["delay_ms"].asInt(0) == 800);
    EXPECT(jr["conditions"]["children"].isArray());
    EXPECT(jr["conditions"]["children"].size() == 1);
    EXPECT(jr["conditions"]["children"][0]["met"].asBool(false));
    EXPECT(!jr["conditions"]["children"][0]["detail"].asString().empty());
    EXPECT(jr["actions"].size() == 1);
    EXPECT(jr["actions"][0]["action_text"].asString() == "Activate existing window");
    return true;
}

TTEST(dryrun_config_persists_device_meta) {
    Config cfg;
    cfg.version = 1;
    cfg.deviceMetas.push_back(Meta(L"a", L"直播设备"));
    std::string json;
    EXPECT(ConfigManager::serialize(cfg, json));
    Config back;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(json, back, err));
    EXPECT(back.deviceMetas.size() == 1);
    EXPECT(back.deviceMetas[0].deviceId == L"a");
    EXPECT(back.deviceMetas[0].group == L"直播设备");
    return true;
}
