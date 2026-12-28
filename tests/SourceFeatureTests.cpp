// v3 新功能纯逻辑测试：事件源条件（进程/窗口/定时）、动作链 JSON、
// 场景 JSON 与配置迁移。
// 只依赖 ConditionEval / ModelJson / ConfigManager，不依赖 daemon。
#include "TestCommon.h"
#include "ConditionEval.h"
#include "ModelJson.h"
#include "ConfigManager.h"
#include "MatchPattern.h"
#include "Utils.h"
#include <ctime>
#include <string>

using namespace hl;

namespace {

// 构造指定本地时间的 time_t（用于 Schedule 条件测试，避免依赖「此刻」）。
std::time_t localTime(int year, int mon, int day, int hour, int minute) {
    std::tm t{};
    t.tm_year = year - 1900;
    t.tm_mon = mon - 1;
    t.tm_mday = day;
    t.tm_hour = hour;
    t.tm_min = minute;
    t.tm_isdst = -1;
    return std::mktime(&t);
}

// 构造一个包含单个事件源叶子的 Include 规则。
RuleConfig makeSourceRule(const EventSourceCondition& src) {
    RuleConfig r;
    r.id = L"src_rule";
    r.name = L"事件源规则";
    ConditionNode n;
    n.source = src;
    r.conditions.children.push_back(n);
    return r;
}

} // namespace

// ---------------------------------------------------------------- 事件源求值

TTEST(source_process_running_by_name) {
    RuleConfig r;
    EventSourceCondition src;
    src.type = EventSourceType::Process;
    src.process.mode = MatchMode::Contains;
    src.process.pattern = L"chrome.exe";
    src.processEvent = ProcessEventKind::Running;
    r = makeSourceRule(src);

    SourceContext ctx;
    ctx.processes.push_back({ L"chrome.exe", L"c:\\program files\\chrome\\chrome.exe" });
    ctx.processes.push_back({ L"explorer.exe", L"c:\\windows\\explorer.exe" });
    SourceContext empty;

    EXPECT(EvaluateRuleConditions(r, {}, {}, ctx));
    EXPECT(!EvaluateRuleConditions(r, {}, {}, empty));
    // 空 SourceContext 时事件源叶子按未满足处理
    EXPECT(!EvaluateRuleConditions(r, {}, {}));
    return true;
}

TTEST(source_process_not_running) {
    EventSourceCondition src;
    src.type = EventSourceType::Process;
    src.process.mode = MatchMode::Exact;
    src.process.pattern = L"notepad.exe";
    src.processEvent = ProcessEventKind::NotRunning;
    RuleConfig r = makeSourceRule(src);

    SourceContext ctx;
    ctx.processes.push_back({ L"explorer.exe", L"c:\\windows\\explorer.exe" });
    EXPECT(EvaluateRuleConditions(r, {}, {}, ctx));   // 未运行 → 满足

    ctx.processes.push_back({ L"notepad.exe", L"c:\\windows\\system32\\notepad.exe" });
    EXPECT(!EvaluateRuleConditions(r, {}, {}, ctx));  // 运行中 → 不满足
    return true;
}

TTEST(source_process_matches_full_path_and_empty_pattern) {
    // 空 pattern = 任意进程（Running 时有任一进程即满足）
    EventSourceCondition any;
    any.type = EventSourceType::Process;
    any.processEvent = ProcessEventKind::Running;
    RuleConfig r = makeSourceRule(any);
    SourceContext ctx;
    ctx.processes.push_back({ L"a.exe", L"c:\\a.exe" });
    EXPECT(EvaluateRuleConditions(r, {}, {}, ctx));
    EXPECT(!EvaluateRuleConditions(r, {}, {}, SourceContext{}));

    // 完整路径匹配（通配符模式）
    EventSourceCondition byPath;
    byPath.type = EventSourceType::Process;
    byPath.process.mode = MatchMode::Wildcard;
    byPath.process.pattern = L"*\\steam.exe";
    byPath.processEvent = ProcessEventKind::Running;
    RuleConfig r2 = makeSourceRule(byPath);
    SourceContext c2;
    c2.processes.push_back({ L"steam.exe", L"d:\\games\\steam\\steam.exe" });
    EXPECT(EvaluateRuleConditions(r2, {}, {}, c2));
    return true;
}

TTEST(source_window_foreground_title_and_class) {
    EventSourceCondition src;
    src.type = EventSourceType::Window;
    src.windowTitle.mode = MatchMode::Contains;
    src.windowTitle.pattern = L"记事本";
    RuleConfig r = makeSourceRule(src);

    SourceContext ctx;
    WindowEntry w;
    w.title = L"未命名 - 记事本";
    w.className = L"Notepad";
    ctx.windows.push_back(w);
    EXPECT(EvaluateRuleConditions(r, {}, {}, ctx));

    // 标题不匹配 → 不满足
    ctx.windows[0].title = L"Chrome";
    EXPECT(!EvaluateRuleConditions(r, {}, {}, ctx));

    // 标题 + 类名都要求匹配
    src.windowClass.mode = MatchMode::Exact;
    src.windowClass.pattern = L"Notepad";
    RuleConfig r3 = makeSourceRule(src);
    ctx.windows[0].title = L"未命名 - 记事本";
    EXPECT(EvaluateRuleConditions(r3, {}, {}, ctx));
    ctx.windows[0].className = L"OtherClass";
    EXPECT(!EvaluateRuleConditions(r3, {}, {}, ctx));

    // 标题与类名都不填 → 恒不成立（避免无窗口误触发）
    EventSourceCondition blank;
    blank.type = EventSourceType::Window;
    RuleConfig r4 = makeSourceRule(blank);
    EXPECT(!EvaluateRuleConditions(r4, {}, {}, ctx));
    return true;
}

TTEST(source_schedule_minute_and_days_mask) {
    EventSourceCondition src;
    src.type = EventSourceType::Schedule;
    src.scheduleMinute = 8 * 60 + 30;   // 08:30
    src.scheduleDaysMask = 0x7F;        // 每天
    RuleConfig r = makeSourceRule(src);

    // 2026-12-28 是周一（weekday 0）
    SourceContext hit;
    hit.now = localTime(2026, 12, 28, 8, 30);
    EXPECT(EvaluateRuleConditions(r, {}, {}, hit));

    SourceContext missMin;
    missMin.now = localTime(2026, 12, 28, 8, 31);
    EXPECT(!EvaluateRuleConditions(r, {}, {}, missMin));

    // 只允许周一（bit0）：周一命中，周二不命中
    src.scheduleDaysMask = 0x01;
    RuleConfig rMon = makeSourceRule(src);
    EXPECT(EvaluateRuleConditions(rMon, {}, {}, hit));
    SourceContext tue;
    tue.now = localTime(2026, 12, 29, 8, 30);
    EXPECT(!EvaluateRuleConditions(rMon, {}, {}, tue));
    return true;
}

TTEST(source_leaf_in_exclusions) {
    // 排除组里的事件源条件：Include 满足 + Exclude 命中 → 整体否决
    RuleConfig r;
    r.id = L"src_excl";
    r.name = L"事件源排除";
    ConditionNode include;
    include.deviceId = L"SIM-USB-1";
    include.state = ConditionState::Connected;
    r.conditions.children.push_back(include);
    EventSourceCondition ex;
    ex.type = EventSourceType::Process;
    ex.process.mode = MatchMode::Exact;
    ex.process.pattern = L"game.exe";
    ex.processEvent = ProcessEventKind::Running;
    ConditionNode exNode;
    exNode.source = ex;
    r.exclusions.children.push_back(exNode);

    std::vector<DeviceInfo> devices;
    DeviceInfo d;
    d.identity.id = L"SIM-USB-1";
    d.state = DeviceState::Connected;
    devices.push_back(d);

    SourceContext idle;   // game.exe 未运行 → 排除不命中 → 规则成立
    EXPECT(EvaluateRuleConditions(r, devices, {}, idle));
    SourceContext gaming;
    gaming.processes.push_back({ L"game.exe", L"c:\\game\\game.exe" });
    EXPECT(!EvaluateRuleConditions(r, devices, {}, gaming));   // 排除命中 → 否决
    return true;
}

TTEST(source_leaf_not_misread_as_attribute_leaf) {
    ConditionNode n;
    n.source.type = EventSourceType::Process;
    EXPECT(IsSourceLeaf(n));
    EXPECT(!IsAttributeLeaf(n));
    EXPECT(!IsGroupTarget(n.deviceId));

    ConditionNode attr;
    attr.category = DeviceCategory::Peripheral;
    EXPECT(IsAttributeLeaf(attr));
    EXPECT(!IsSourceLeaf(attr));
    return true;
}

// ---------------------------------------------------------------- JSON 往返

TTEST(source_condition_json_roundtrip) {
    RuleConfig r;
    r.id = L"json_src";
    r.name = L"JSON 事件源";
    EventSourceCondition src;
    src.type = EventSourceType::Process;
    src.process.mode = MatchMode::Wildcard;
    src.process.pattern = L"chrome*";
    src.processEvent = ProcessEventKind::NotRunning;
    ConditionNode n;
    n.source = src;
    r.conditions.children.push_back(n);

    EventSourceCondition w;
    w.type = EventSourceType::Window;
    w.windowTitle.mode = MatchMode::Contains;
    w.windowTitle.pattern = L"记事本";
    w.windowClass.mode = MatchMode::Exact;
    w.windowClass.pattern = L"Notepad";
    ConditionNode wn;
    wn.source = w;
    r.conditions.children.push_back(wn);

    EventSourceCondition sc;
    sc.type = EventSourceType::Schedule;
    sc.scheduleMinute = 21 * 60 + 15;
    sc.scheduleDaysMask = 0x55;
    ConditionNode sn;
    sn.source = sc;
    r.conditions.children.push_back(sn);

    const json::Json j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.conditions.children.size() == 3);
    const auto& c0 = back.conditions.children[0];
    EXPECT(c0.source.type == EventSourceType::Process);
    EXPECT(c0.source.process.mode == MatchMode::Wildcard);
    EXPECT(c0.source.process.pattern == L"chrome*");
    EXPECT(c0.source.processEvent == ProcessEventKind::NotRunning);
    EXPECT(c0.deviceId.empty());
    const auto& c1 = back.conditions.children[1];
    EXPECT(c1.source.type == EventSourceType::Window);
    EXPECT(c1.source.windowTitle.pattern == L"记事本");
    EXPECT(c1.source.windowClass.pattern == L"Notepad");
    const auto& c2 = back.conditions.children[2];
    EXPECT(c2.source.type == EventSourceType::Schedule);
    EXPECT(c2.source.scheduleMinute == 21 * 60 + 15);
    EXPECT(c2.source.scheduleDaysMask == 0x55);
    return true;
}

TTEST(action_steps_json_roundtrip) {
    RuleConfig r;
    r.id = L"json_steps";
    r.name = L"动作链";
    auto add = [&](ActionStep s) { r.actionSteps.push_back(s); };
    ActionStep wait;
    wait.kind = ActionStepKind::Wait;
    wait.delayMs = 1500;
    add(wait);
    ActionStep app;
    app.kind = ActionStepKind::RunApplication;
    app.targetApplicationId = L"app_1";
    add(app);
    ActionStep svc;
    svc.kind = ActionStepKind::RunService;
    svc.targetServiceName = L"Spooler";
    svc.serviceStart = false;
    svc.askUser = true;
    add(svc);
    ActionStep trig;
    trig.kind = ActionStepKind::TriggerRule;
    trig.targetRuleId = L"rule_other";
    trig.enabled = false;
    add(trig);
    ActionStep cmd;
    cmd.kind = ActionStepKind::RunCommand;
    cmd.commandLine = L"echo hello > out.txt";
    cmd.workingDirectory = L"C:\\Temp";
    add(cmd);

    const json::Json j = modeljson::ruleToJson(r);
    EXPECT(j.contains("action_steps"));
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionSteps.size() == 5);
    EXPECT(back.actionSteps[0].kind == ActionStepKind::Wait);
    EXPECT(back.actionSteps[0].delayMs == 1500);
    EXPECT(back.actionSteps[1].kind == ActionStepKind::RunApplication);
    EXPECT(back.actionSteps[1].targetApplicationId == L"app_1");
    EXPECT(back.actionSteps[2].kind == ActionStepKind::RunService);
    EXPECT(back.actionSteps[2].targetServiceName == L"Spooler");
    EXPECT(!back.actionSteps[2].serviceStart);
    EXPECT(back.actionSteps[2].askUser);
    EXPECT(back.actionSteps[3].kind == ActionStepKind::TriggerRule);
    EXPECT(back.actionSteps[3].targetRuleId == L"rule_other");
    EXPECT(!back.actionSteps[3].enabled);
    EXPECT(back.actionSteps[4].kind == ActionStepKind::RunCommand);
    EXPECT(back.actionSteps[4].commandLine == L"echo hello > out.txt");
    EXPECT(back.actionSteps[4].workingDirectory == L"C:\\Temp");
    return true;
}

TTEST(scene_json_roundtrip_and_config_persist) {
    Config cfg;
    cfg.version = 3;
    SceneConfig s;
    s.id = L"scene_work";
    s.name = L"工作";
    s.ruleIds = { L"rule_a", L"rule_b" };
    cfg.scenes.push_back(s);

    std::string json;
    EXPECT(ConfigManager::serialize(cfg, json));
    Config back;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(json, back, err));
    EXPECT(back.scenes.size() == 1);
    EXPECT(back.scenes[0].id == L"scene_work");
    EXPECT(back.scenes[0].name == L"工作");
    EXPECT(back.scenes[0].ruleIds.size() == 2);
    EXPECT(back.scenes[0].ruleIds[0] == L"rule_a");

    // sceneFromJson 的非法输入（非 object）
    SceneConfig bad;
    json::Json arr;
    std::string perr;
    EXPECT(json::Json::parse("[]", arr, perr));
    EXPECT(!modeljson::sceneFromJson(arr, bad, err));
    return true;
}

TTEST(v2_config_migrates_to_v3_without_source_fields) {
    // 旧 v2 配置（无 action_steps / scenes / source）：读取后迁移到 v3，规则内容不变
    const std::string v2 = R"JSON({
        "version": 2,
        "rules": [
            { "id": "r1", "name": "old", "enabled": true,
              "conditions": { "logic": "AND", "conditions": [
                  { "device": "USB\\VID_1", "state": "connected" } ] } }
        ],
        "device_meta": []
    })JSON";
    Config cfg;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(v2, cfg, err));
    EXPECT(cfg.version == 2);
    EXPECT(cfg.rules.size() == 1);
    EXPECT(cfg.rules[0].actionSteps.empty());
    EXPECT(cfg.scenes.empty());
    ConfigManager::ApplyMigrations(cfg);
    EXPECT(cfg.version == 3);
    EXPECT(cfg.rules[0].id == L"r1");
    EXPECT(cfg.rules[0].actionSteps.empty());
    EXPECT(cfg.rules[0].conditions.children[0].source.type == EventSourceType::None);
    return true;
}

// ---------------------------------------------------------------- 电源 / 会话（第 4 轮续，审计 1.7）

TTEST(source_power_on_ac_vs_battery) {
    RuleConfig r = makeSourceRule(EventSourceCondition{});
    r.conditions.children[0].source.type = EventSourceType::Power;
    r.conditions.children[0].source.powerCond = PowerConditionType::OnAcPower;

    SourceContext ac;
    ac.power.unknown = false;
    ac.power.onAcPower = true;
    EXPECT(EvaluateRuleConditions(r, {}, {}, ac));

    SourceContext bat;
    bat.power.unknown = false;
    bat.power.onAcPower = false;
    EXPECT(!EvaluateRuleConditions(r, {}, {}, bat));

    // 未知（采集失败）一律不满足
    SourceContext unk;
    unk.power.unknown = true;
    EXPECT(!EvaluateRuleConditions(r, {}, {}, unk));
    return true;
}

TTEST(source_power_battery_below_and_charging) {
    RuleConfig r = makeSourceRule(EventSourceCondition{});
    auto& src = r.conditions.children[0].source;
    src.type = EventSourceType::Power;
    src.powerCond = PowerConditionType::BatteryBelow;
    src.batteryPercent = 30;

    SourceContext low;
    low.power.unknown = false;
    low.power.hasBattery = true;
    low.power.batteryPercent = 15;
    EXPECT(EvaluateRuleConditions(r, {}, {}, low));

    SourceContext high;
    high.power.unknown = false;
    high.power.hasBattery = true;
    high.power.batteryPercent = 92;
    EXPECT(!EvaluateRuleConditions(r, {}, {}, high));

    src.powerCond = PowerConditionType::Charging;
    SourceContext ch;
    ch.power.unknown = false;
    ch.power.charging = true;
    EXPECT(EvaluateRuleConditions(r, {}, {}, ch));
    return true;
}

TTEST(source_session_locked_and_logged_off) {
    RuleConfig r = makeSourceRule(EventSourceCondition{});
    auto& src = r.conditions.children[0].source;
    src.type = EventSourceType::Session;
    src.sessionCond = SessionConditionType::Locked;

    SourceContext locked;
    locked.session.loggedOn = true;
    locked.session.locked = true;
    EXPECT(EvaluateRuleConditions(r, {}, {}, locked));

    SourceContext open;
    open.session.loggedOn = true;
    open.session.locked = false;
    EXPECT(!EvaluateRuleConditions(r, {}, {}, open));

    // 未登录时不满足「锁屏」（必须有登录会话）
    SourceContext none;
    none.session.loggedOn = false;
    EXPECT(!EvaluateRuleConditions(r, {}, {}, none));

    src.sessionCond = SessionConditionType::LoggedOff;
    EXPECT(EvaluateRuleConditions(r, {}, {}, none));
    return true;
}

TTEST(source_power_session_json_roundtrip) {
    RuleConfig r;
    r.id = L"pwr_rule";
    ConditionNode pw;
    pw.source.type = EventSourceType::Power;
    pw.source.powerCond = PowerConditionType::BatteryBelow;
    pw.source.batteryPercent = 25;
    r.conditions.children.push_back(pw);
    ConditionNode ss;
    ss.source.type = EventSourceType::Session;
    ss.source.sessionCond = SessionConditionType::Unlocked;
    r.conditions.children.push_back(ss);

    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.conditions.children.size() == 2);
    EXPECT(back.conditions.children[0].source.type == EventSourceType::Power);
    EXPECT(back.conditions.children[0].source.powerCond == PowerConditionType::BatteryBelow);
    EXPECT(back.conditions.children[0].source.batteryPercent == 25);
    EXPECT(back.conditions.children[1].source.type == EventSourceType::Session);
    EXPECT(back.conditions.children[1].source.sessionCond == SessionConditionType::Unlocked);
    return true;
}

// ---------------------------------------------------------------- 服务状态（第 5 轮续，审计 1.6）

TTEST(source_service_running_and_stopped) {
    RuleConfig r = makeSourceRule(EventSourceCondition{});
    auto& src = r.conditions.children[0].source;
    src.type = EventSourceType::Service;
    src.serviceName = L"w32time";
    src.serviceCond = ServiceConditionType::Running;

    SourceContext running;
    running.services.running = {{L"w32time", true}, {L"spooler", false}};
    EXPECT(EvaluateRuleConditions(r, {}, {}, running));

    // 服务停止时「运行中」不满足
    SourceContext stopped;
    stopped.services.running = {{L"w32time", false}};
    EXPECT(!EvaluateRuleConditions(r, {}, {}, stopped));

    // 服务名大小写不敏感
    src.serviceName = L"W32Time";
    EXPECT(EvaluateRuleConditions(r, {}, {}, running));

    // 「已停止」方向
    src.serviceCond = ServiceConditionType::Stopped;
    EXPECT(EvaluateRuleConditions(r, {}, {}, stopped));
    EXPECT(!EvaluateRuleConditions(r, {}, {}, running));

    // 快照里没有该服务（未采集/不存在）→ 一律不满足（避免 Running 误触发）
    SourceContext missing;
    missing.services.running = {{L"spooler", false}};
    src.serviceName = L"w32time";
    EXPECT(!EvaluateRuleConditions(r, {}, {}, missing));
    return true;
}

TTEST(source_service_json_roundtrip) {
    RuleConfig r;
    r.id = L"svc_rule";
    ConditionNode svc;
    svc.source.type = EventSourceType::Service;
    svc.source.serviceName = L"Spooler";
    svc.source.serviceCond = ServiceConditionType::Stopped;
    r.conditions.children.push_back(svc);

    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.conditions.children.size() == 1);
    EXPECT(back.conditions.children[0].source.type == EventSourceType::Service);
    EXPECT(back.conditions.children[0].source.serviceName == L"Spooler");
    EXPECT(back.conditions.children[0].source.serviceCond == ServiceConditionType::Stopped);

    // 线格式（与 C# IpcLauncherService 解析字段严格一致）：
    //   "type":"service" + "service_name" + "service_condition"
    const std::string dumped = j.dump();
    EXPECT(dumped.find("\"service\"") != std::string::npos);
    EXPECT(dumped.find("\"service_name\"") != std::string::npos);
    EXPECT(dumped.find("\"Spooler\"") != std::string::npos);
    EXPECT(dumped.find("\"service_condition\"") != std::string::npos);
    EXPECT(dumped.find("\"stopped\"") != std::string::npos);
    return true;
}
