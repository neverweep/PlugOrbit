#include "TestCommon.h"
#include "ConfigManager.h"
#include "ModelJson.h"
#include "Json.h"
#include "Utils.h"
#include "Logger.h"
#include <windows.h>
#include <iostream>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <string>

namespace fs = std::filesystem;
using namespace hl;
using hl::json::Json;

// 配置序列化 / 反序列化测试。
// 真机验收脚本使用同样的配置档案结构，这里保证两者不会脱节。

TTEST(config_roundtrip_preserves_rules) {
    Config cfg;
    cfg.version = 1;
    cfg.settings.theme = L"dark";
    cfg.settings.logLevel = 3;
    cfg.settings.usbDebounceMs = 250;

    RuleConfig rule;
    rule.id = L"rule_test";
    rule.name = L"测试规则";
    rule.enabled = true;
    ConditionNode node;
    node.deviceId = L"SIM-USB-1";
    node.state = ConditionState::Connected;
    rule.conditions.children.push_back(node);

    ApplicationConfig app;
    app.id = L"app_1";
    app.name = L"记事本";
    app.path = L"C:\\Windows\\System32\\notepad.exe";
    app.startupDelayMs = 0;
    app.instancePolicy = InstancePolicy::Skip;
    // v4：停止策略归属到每个程序（规则级 disconnect 仅用于旧配置迁移）
    app.disconnect.action = DisconnectAction::CloseApplication;
    app.disconnect.gracePeriodMs = 500;
    app.disconnect.forceTerminate = true;
    rule.addApplication(app);
    cfg.rules.push_back(rule);

    std::string json;
    EXPECT(ConfigManager::serialize(cfg, json));

    Config back;
    std::wstring err;
    if (!ConfigManager::deserialize(json, back, err)) {
        std::cerr << "    deserialize failed: " << utils::WideToUtf8(err) << "\n";
        return false;
    }
    EXPECT(back.rules.size() == 1);
    EXPECT(back.rules[0].id == L"rule_test");
    EXPECT(back.rules[0].applicationsOf(ChainPhase::Start).size() == 1);
    EXPECT(back.rules[0].applicationsOf(ChainPhase::Start)[0].path == L"C:\\Windows\\System32\\notepad.exe");
    EXPECT(back.rules[0].conditions.children.size() == 1);
    EXPECT(back.rules[0].conditions.children[0].deviceId == L"SIM-USB-1");
    EXPECT(back.rules[0].applicationsOf(ChainPhase::Start)[0].disconnect.action == DisconnectAction::CloseApplication);
    EXPECT(back.rules[0].applicationsOf(ChainPhase::Start)[0].disconnect.gracePeriodMs == 500);
    EXPECT(back.rules[0].applicationsOf(ChainPhase::Start)[0].disconnect.forceTerminate == true);
    EXPECT(back.settings.theme == L"dark");
    EXPECT(back.settings.logLevel == 3);
    EXPECT(back.settings.usbDebounceMs == 250);
    return true;
}

// 真机验收使用的配置档案结构（与 config/rules.default.json 保持兼容）。
TTEST(config_accepts_acceptance_profile) {
    const std::string json = R"JSON({
  "version": 1,
  "settings": {
    "start_with_windows": false, "minimize_to_tray": false, "close_to_tray": false,
    "theme": "system", "enable_logging": true,
    "log_level": 3, "log_retention_days": 7, "log_directory": "",
    "usb_debounce_ms": 100, "bluetooth_debounce_ms": 100, "display_debounce_ms": 100,
    "pnp_debounce_ms": 100, "state_stable_count": 1, "duplicate_suppress_ms": 0
  },
  "rules": [
    {
      "id": "acc_rule_notepad", "name": "验收-记事本", "enabled": true, "priority": 0,
      "conditions": { "logic": "AND", "conditions": [ { "device": "SIM-USB-ACC-1", "state": "connected" } ] },
      "start_chain": { "parallel": true, "items": [
        { "kind": "application", "stage": 0, "app": {
          "id": "acc_app_notepad", "name": "记事本", "path": "C:\\Windows\\System32\\notepad.exe",
          "working_directory": "", "arguments": "", "instance_policy": "skip",
          "startup_delay_ms": 0, "minimize": false, "hidden": false,
          "wait_for_process": false, "run_as_admin": false,
          "disconnect": { "action": "close_application", "grace_period_ms": 500,
                          "force_terminate": true, "custom_application_id": "", "custom_delay_ms": 0 }
        } }
      ] }
    }
  ]
})JSON";

    Config cfg;
    std::wstring err;
    if (!ConfigManager::deserialize(json, cfg, err)) {
        std::cerr << "    deserialize failed: " << utils::WideToUtf8(err) << "\n";
        return false;
    }
    EXPECT(cfg.rules.size() == 1);
    EXPECT(cfg.rules[0].id == L"acc_rule_notepad");
    EXPECT(cfg.rules[0].applicationsOf(ChainPhase::Start).size() == 1);
    EXPECT(cfg.rules[0].applicationsOf(ChainPhase::Start)[0].path == L"C:\\Windows\\System32\\notepad.exe");
    EXPECT(cfg.rules[0].conditions.children.size() == 1);
    EXPECT(cfg.rules[0].conditions.children[0].deviceId == L"SIM-USB-ACC-1");
    EXPECT(cfg.settings.logLevel == 3);
    EXPECT(cfg.settings.minimizeToTrayOnStart == false);
    return true;
}

// 非法配置必须被拒绝，避免损坏的配置文件覆盖可用配置。
TTEST(config_rejects_invalid_rule) {
    const std::string json = R"JSON({
  "version": 1,
  "rules": [
    { "id": "r1", "name": "缺少路径", "conditions": {"logic":"AND","conditions":[]},
      "start_chain": { "parallel": true, "items": [
        { "kind": "application", "app": { "id": "a1", "name": "x", "path": "" } }
      ] } }
  ]
})JSON";
    Config cfg;
    std::wstring err;
    EXPECT(!ConfigManager::deserialize(json, cfg, err));
    EXPECT(!err.empty());
    return true;
}

TTEST(config_rejects_future_version) {
    const std::string json = R"JSON({ "version": 99, "rules": [] })JSON";
    Config cfg;
    std::wstring err;
    EXPECT(!ConfigManager::deserialize(json, cfg, err));
    return true;
}

// 保存失败不得污染内存配置：否则 UI 报"保存失败"，读到的却是未落盘的新值。
TTEST(config_apply_settings_rolls_back_on_save_failure) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);

    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    std::wstring blocker = std::wstring(tmpDir) + L"HL_apply_settings_blocker_" +
                           std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(blocker.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    bool created = (h != INVALID_HANDLE_VALUE);
    if (created) CloseHandle(h);

    // 让配置目录指向一个普通文件，CreateDirectory 与临时文件写入都会失败。
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", blocker.c_str());

    ConfigManager& cm = ConfigManager::instance();
    Settings before = cm.config().settings;
    Settings changed = before;
    changed.theme = L"dark-not-persisted";
    std::wstring err;
    bool saveFailed = !cm.applySettings(changed, err);
    bool rolledBack = (cm.config().settings.theme == before.theme);

    // 先恢复环境，避免 EXPECT 提前返回时污染后续测试。
    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    if (created) DeleteFileW(blocker.c_str());

    EXPECT(created);
    EXPECT(saveFailed);
    EXPECT(!err.empty());
    EXPECT(rolledBack);
    return true;
}

// 条目级 enabled：条件 / 程序 / 服务三类条目都要能随配置往返，
// 且老配置（缺省 enabled）必须按启用解析，保证向后兼容。
TTEST(config_entry_enabled_roundtrip) {
    Config cfg;
    RuleConfig rule;
    rule.id = L"rule_enabled";
    rule.name = L"条目开关";

    ConditionNode cond;
    cond.deviceId = L"SIM-USB-1";
    cond.enabled = false;
    rule.conditions.children.push_back(cond);

    ConditionNode group;
    group.isGroup = true;
    group.enabled = false;
    rule.conditions.children.push_back(group);

    ApplicationConfig app;
    app.id = L"app_1";
    app.path = L"C:\\Windows\\System32\\notepad.exe";
    app.enabled = false;
    rule.addApplication(app);

    ServiceActionConfig svc;
    svc.name = L"Spooler";
    svc.enabled = false;
    rule.addService(svc);
    cfg.rules.push_back(rule);

    std::string json;
    EXPECT(ConfigManager::serialize(cfg, json));
    Config back;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(json, back, err));
    EXPECT(back.rules.size() == 1);
    const auto& r = back.rules[0];
    EXPECT(r.conditions.children.size() == 2);
    EXPECT(r.conditions.children[0].enabled == false);
    EXPECT(r.conditions.children[1].enabled == false);
    EXPECT(r.applicationsOf(ChainPhase::Start).size() == 1);
    EXPECT(r.applicationsOf(ChainPhase::Start)[0].enabled == false);
    EXPECT(r.servicesOf(ChainPhase::Start).size() == 1);
    EXPECT(r.servicesOf(ChainPhase::Start)[0].enabled == false);

    // 老配置省略 enabled 时默认启用
    const std::string legacy = R"JSON({
      "version": 1,
      "rules": [{
        "id": "legacy", "name": "老规则", "enabled": true,
        "conditions": {"logic": "AND", "conditions": [{"device": "SIM-USB-1", "state": "connected"}]},
        "start_chain": { "parallel": true, "items": [
          { "kind": "application", "app": {"id": "a1", "name": "n", "path": "C:\\Windows\\System32\\notepad.exe"} },
          { "kind": "service", "service": {"name": "Spooler", "connect_action": "start"} }
        ] }
      }]
    })JSON";
    Config oldCfg;
    EXPECT(ConfigManager::deserialize(legacy, oldCfg, err));
    EXPECT(oldCfg.rules.size() == 1);
    EXPECT(oldCfg.rules[0].conditions.children[0].enabled == true);
    EXPECT(oldCfg.rules[0].applicationsOf(ChainPhase::Start)[0].enabled == true);
    EXPECT(oldCfg.rules[0].servicesOf(ChainPhase::Start)[0].enabled == true);
    return true;
}

// 「已插入设备启动策略」配置：全局设置项已取消（只在规则编辑器里按设备/设备组设置）。
// 「启动时立即检查一次设备」开关也已取消：启动阶段始终扫描建基线，旧配置残留的
// settings.startup_device_policy 与 settings.check_devices_on_start 均被忽略
// （不报错、不影响其它字段），序列化不再写出这两个键。
TTEST(config_startup_device_policy_removed_from_settings) {
    // 旧配置带 check_devices_on_start / startup_device_policy：可以正常加载，其它设置照常生效
    const std::string legacy = R"JSON({"version":1,"settings":{"check_devices_on_start":false,"startup_device_policy":2,"theme":"dark"},"rules":[]})JSON";
    Config oldCfg;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(legacy, oldCfg, err));
    EXPECT(oldCfg.settings.theme == L"dark");
    EXPECT(oldCfg.settings.minimizeToTrayOnClose == true);

    // 序列化不再写出全局策略与启动检查字段
    Config cfg;
    std::string json;
    EXPECT(ConfigManager::serialize(cfg, json));
    EXPECT(json.find("startup_device_policy") == std::string::npos);
    EXPECT(json.find("check_devices_on_start") == std::string::npos);
    return true;
}

// 启动策略迁到规则条件（ConditionNode::startupPolicy），不再是设备全局属性：
// 设备/设备组条件各自携带 startup_policy 并随规则 JSON 往返；旧规则缺字段默认
// Inherit；越界脏值回退 Inherit；旧配置里 device_meta 的 startup_policy 被忽略。
TTEST(config_condition_startup_policy_roundtrip) {
    for (int p = 0; p <= 3; ++p) {
        Config cfg;
        RuleConfig rule;
        rule.id = L"r_policy";
        rule.name = L"启动策略规则";

        ConditionNode devCond;
        devCond.deviceId = L"g:\\usb\\1";
        devCond.state = ConditionState::Connected;
        devCond.startupPolicy = static_cast<StartupDevicePolicy>(p);
        rule.conditions.children.push_back(devCond);

        ConditionNode groupCond;
        groupCond.deviceId = L"group:外设";
        groupCond.state = ConditionState::Connected;
        groupCond.startupPolicy = StartupDevicePolicy::Snapshot;
        rule.conditions.children.push_back(groupCond);

        ConditionNode attrCond;
        attrCond.category = DeviceCategory::Storage;
        attrCond.type = DeviceType::UsbFlashDrive;
        // 属性匹配叶子不携带策略（始终 Inherit）
        EXPECT(attrCond.startupPolicy == StartupDevicePolicy::Inherit);
        rule.conditions.children.push_back(attrCond);

        cfg.rules.push_back(rule);

        std::string json;
        EXPECT(ConfigManager::serialize(cfg, json));
        // 序列化结果必须写出 startup_policy 字段
        EXPECT(json.find("startup_policy") != std::string::npos);

        Config back;
        std::wstring err;
        if (!ConfigManager::deserialize(json, back, err)) {
            std::cerr << "    deserialize failed: " << utils::WideToUtf8(err) << "\n";
            return false;
        }
        EXPECT(back.rules.size() == 1);
        const auto& kids = back.rules[0].conditions.children;
        EXPECT(kids.size() == 3);
        EXPECT(kids[0].deviceId == L"g:\\usb\\1");
        EXPECT(static_cast<int>(kids[0].startupPolicy) == p);
        EXPECT(kids[1].deviceId == L"group:外设");
        EXPECT(kids[1].startupPolicy == StartupDevicePolicy::Snapshot);
        EXPECT(kids[2].startupPolicy == StartupDevicePolicy::Inherit);
    }

    // 旧规则（条件无 startup_policy 字段）-> 默认 Inherit
    const std::string legacy =
        R"JSON({"version":1,"rules":[{"id":"r1","conditions":{"logic":"AND","conditions":[{"device":"g:\\usb\\1","state":"connected"}]}}]})JSON";
    Config oldCfg;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(legacy, oldCfg, err));
    EXPECT(oldCfg.rules.size() == 1);
    EXPECT(oldCfg.rules[0].conditions.children[0].startupPolicy == StartupDevicePolicy::Inherit);

    // 越界值 -> 回退 Inherit
    const std::string dirty =
        R"JSON({"version":1,"rules":[{"id":"r1","conditions":{"logic":"AND","conditions":[{"device":"g:\\usb\\1","state":"connected","startup_policy":99}]}}]})JSON";
    Config dirtyCfg;
    EXPECT(ConfigManager::deserialize(dirty, dirtyCfg, err));
    EXPECT(dirtyCfg.rules.size() == 1);
    EXPECT(dirtyCfg.rules[0].conditions.children[0].startupPolicy == StartupDevicePolicy::Inherit);

    // 旧配置 device_meta 里的 startup_policy / group: 策略条目被忽略（不再是设备属性）
    const std::string legacyMeta =
        R"JSON({"version":1,"device_meta":[{"device_id":"g:\\usb\\1","alias":"U盘","group":"外设","startup_policy":2},{"device_id":"group:外设","startup_policy":1}],"rules":[]})JSON";
    Config metaCfg;
    EXPECT(ConfigManager::deserialize(legacyMeta, metaCfg, err));
    EXPECT(metaCfg.deviceMetas.size() == 2);
    EXPECT(metaCfg.deviceMetas[0].alias == L"U盘");
    EXPECT(metaCfg.deviceMetas[0].group == L"外设");
    std::string metaJson;
    EXPECT(ConfigManager::serialize(metaCfg, metaJson));
    EXPECT(metaJson.find("startup_policy") == std::string::npos);
    return true;
}

// 启动策略解析（随规则条件）：设备条件自身策略 > 所在设备组的 group: 条件策略 >
// 内置默认 Trigger；同一设备在不同规则里可各自设置不同策略（互不影响）；
// 条件组内嵌套叶子同样生效，属性匹配叶子不参与。
TTEST(config_resolve_startup_policy_for_rule) {
    std::vector<DeviceMeta> metas;
    DeviceMeta dev;
    dev.deviceId = L"g:\\usb\\1";
    dev.group = L"外设";
    metas.push_back(dev);
    DeviceMeta devInherit;
    devInherit.deviceId = L"g:\\usb\\2";
    devInherit.group = L"外设";
    metas.push_back(devInherit);

    RuleConfig rule1;
    ConditionNode c1;
    c1.deviceId = L"g:\\usb\\1";
    c1.startupPolicy = StartupDevicePolicy::Normal;
    rule1.conditions.children.push_back(c1);
    ConditionNode g1;
    g1.deviceId = L"group:外设";
    g1.startupPolicy = StartupDevicePolicy::Snapshot;
    rule1.conditions.children.push_back(g1);

    // 设备条件自身设置优先于所在设备组的条件
    EXPECT(ResolveStartupPolicyForRule(rule1, L"g:\\usb\\1", metas) == StartupDevicePolicy::Normal);
    // 设备条件未设置 -> 取所在设备组的 group: 条件
    EXPECT(ResolveStartupPolicyForRule(rule1, L"g:\\usb\\2", metas) == StartupDevicePolicy::Snapshot);
    // 未设置且不在任何已设置组 -> 内置默认 Trigger
    EXPECT(ResolveStartupPolicyForRule(rule1, L"g:\\net\\9", metas) == StartupDevicePolicy::Trigger);

    // 同一设备的另一条规则可以给出不同策略（策略不随设备，随规则条件）
    RuleConfig rule2;
    ConditionNode c2;
    c2.deviceId = L"g:\\usb\\1";
    c2.startupPolicy = StartupDevicePolicy::Snapshot;
    rule2.conditions.children.push_back(c2);
    EXPECT(ResolveStartupPolicyForRule(rule2, L"g:\\usb\\1", metas) == StartupDevicePolicy::Snapshot);
    EXPECT(ResolveStartupPolicyForRule(rule1, L"g:\\usb\\1", metas) == StartupDevicePolicy::Normal);

    // 嵌套条件组内的策略同样生效
    RuleConfig rule3;
    ConditionNode nested;
    nested.isGroup = true;
    nested.group.logic = LogicOp::Or;
    ConditionNode inner;
    inner.deviceId = L"g:\\usb\\2";
    inner.startupPolicy = StartupDevicePolicy::Normal;
    nested.group.children.push_back(inner);
    rule3.conditions.children.push_back(nested);
    EXPECT(ResolveStartupPolicyForRule(rule3, L"g:\\usb\\2", metas) == StartupDevicePolicy::Normal);

    // 禁用条件不参与策略解析（回落规则内其它条件或默认 Trigger）
    RuleConfig rule4;
    ConditionNode disabled;
    disabled.deviceId = L"g:\\usb\\1";
    disabled.enabled = false;
    disabled.startupPolicy = StartupDevicePolicy::Snapshot;
    rule4.conditions.children.push_back(disabled);
    EXPECT(ResolveStartupPolicyForRule(rule4, L"g:\\usb\\1", metas) == StartupDevicePolicy::Trigger);

    // 禁用的条件组整体不参与求值，也不应贡献启动策略（与 CollectConditionStartupPolicies 一致）
    RuleConfig rule5;
    ConditionNode disabledGroup;
    disabledGroup.isGroup = true;
    disabledGroup.enabled = false;
    ConditionNode inner5;
    inner5.deviceId = L"g:\\usb\\1";
    inner5.startupPolicy = StartupDevicePolicy::Normal;
    disabledGroup.group.children.push_back(inner5);
    rule5.conditions.children.push_back(disabledGroup);
    EXPECT(ResolveStartupPolicyForRule(rule5, L"g:\\usb\\1", metas) == StartupDevicePolicy::Trigger);
    return true;
}

// IPC 写入路径必须与配置文件加载路径同样拒绝空 path 程序：
// 否则 daemon 重启时 load() 会判定整份 rules.json 无效并重置为默认配置。
TTEST(config_rule_from_json_rejects_empty_path) {
    const std::string json = R"JSON({
      "id": "r1", "name": "空路径", "conditions": {"logic":"AND","conditions":[]},
      "start_chain": { "parallel": true, "items": [
        { "kind": "application", "app": { "id": "a1", "name": "x", "path": "" } }
      ] }
    })JSON";
    Json j;
    std::string jerr;
    EXPECT(Json::parse(json, j, jerr));
    RuleConfig r;
    std::wstring err;
    EXPECT(!modeljson::ruleFromJson(j, r, err));
    EXPECT(!err.empty());
    // 复用同一 err 再次解析：上一次的错误串不得污染本次结果
    j["start_chain"]["items"][0]["app"]["path"] = "C:\\Windows\\System32\\notepad.exe";
    EXPECT(modeljson::ruleFromJson(j, r, err));
    EXPECT(err.empty());
    EXPECT(r.applicationsOf(ChainPhase::Start).size() == 1);
    return true;
}

// 导入 v1 配置必须执行与 load() 相同的迁移（非法正则降级、版本号升级）。
TTEST(config_import_migrates_v1) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_import_migrate_" +
                             std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring importFile = dir + L"\\v1.json";
    {
        std::ofstream ofs(utils::WideToUtf8(importFile), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":1,"rules":[{"id":"r1","name":"迁移","conditions":{"logic":"AND",
          "conditions":[{"device":"SIM-1","name":{"mode":"regex","pattern":"["}}]},
          "start_chain":{"parallel":true,"items":[{"kind":"application","app":{"id":"a1","name":"x","path":"C:\\Windows\\System32\\notepad.exe"}}]}}]})JSON";
    }
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());
    ConfigManager& cm = ConfigManager::instance();
    const Config before = cm.snapshot();
    std::wstring err;
    const bool ok = cm.importFrom(importFile, err);
    const Config after = cm.snapshot();
    // 恢复环境并清理隔离档案
    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    DeleteFileW(importFile.c_str());
    DeleteFileW((dir + L"\\rules.json").c_str());
    DeleteFileW((dir + L"\\rules.json.bak").c_str());
    DeleteFileW((dir + L"\\rules.json.tmp").c_str());
    RemoveDirectoryW(dir.c_str());

    EXPECT(ok);
    if (!ok) std::cerr << "    import failed: " << utils::WideToUtf8(err) << "\n";
    EXPECT(after.version == 3);   // v3：事件源/动作链/场景
    EXPECT(after.rules.size() == 1);
    EXPECT(after.rules[0].conditions.children[0].name.pattern.empty());
    EXPECT(after.rules[0].conditions.children[0].name.mode == MatchMode::Regex);
    // 恢复内存中的原配置，避免影响后续测试
    cm.resetToDefault();
    return true;
}

// 负向排除模式（not_contains）经配置导入/导出往返后必须保真，不能退化成 contains。
TTEST(config_not_contains_roundtrip) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_import_notcontains_" +
                             std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring importFile = dir + L"\\nc.json";
    {
        std::ofstream ofs(utils::WideToUtf8(importFile), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":3,"rules":[{"id":"r1","name":"排除读卡器","conditions":{"logic":"AND",
          "conditions":[{"category":2,"type":7,"state":"connected",
            "name":{"mode":"not_contains","pattern":"Generic MassStorageClass"},
            "property_key":"media","property":{"mode":"exact","pattern":"volume"},
            "specific_kind":3,"count_op":2,"count_value":1}]},
          "start_chain":{"parallel":true,"items":[{"kind":"application","app":{"id":"a1","name":"x","path":"C:\\Windows\\System32\\notepad.exe"}}]}}]})JSON";
    }
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());
    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const bool ok = cm.importFrom(importFile, err);
    const Config after = cm.snapshot();
    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    DeleteFileW(importFile.c_str());
    DeleteFileW((dir + L"\\rules.json").c_str());
    DeleteFileW((dir + L"\\rules.json.bak").c_str());
    DeleteFileW((dir + L"\\rules.json.tmp").c_str());
    RemoveDirectoryW(dir.c_str());

    EXPECT(ok);
    if (!ok) std::cerr << "    import failed: " << utils::WideToUtf8(err) << "\n";
    EXPECT(after.rules.size() == 1);
    EXPECT(after.rules[0].conditions.children[0].name.mode == MatchMode::NotContains);
    EXPECT(after.rules[0].conditions.children[0].name.pattern == L"Generic MassStorageClass");
    EXPECT(after.rules[0].conditions.children[0].property.mode == MatchMode::Exact);
    // 导出侧：not_contains 必须原样写出（供 UI/MCP 往返）
    const auto exported = modeljson::ruleToJson(after.rules[0]);
    EXPECT(exported["conditions"]["conditions"][0]["name"]["mode"].asString() == "not_contains");
    EXPECT(exported["conditions"]["conditions"][0]["name"]["pattern"].asString() == "Generic MassStorageClass");
    cm.resetToDefault();
    return true;
}

// 规则/设备元数据写盘失败必须回滚内存，不能把未落盘改动留给下一次保存。
TTEST(config_mutate_rolls_back_on_save_failure) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring blocker = std::wstring(tmpDir) + L"HL_mutate_blocker_" +
                                 std::to_wstring(GetCurrentProcessId());
    HANDLE h = CreateFileW(blocker.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool created = (h != INVALID_HANDLE_VALUE);
    if (created) CloseHandle(h);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", blocker.c_str());

    ConfigManager& cm = ConfigManager::instance();
    cm.resetToDefault();
    const size_t rulesBefore = cm.snapshot().rules.size();
    const size_t metasBefore = cm.snapshot().deviceMetas.size();
    std::wstring err;
    const bool rulesFailed = !cm.mutateRules([](std::vector<RuleConfig>& rules) {
        RuleConfig r; r.id = L"unsaved_rule"; rules.push_back(r); return true;
    }, err);
    const bool metasFailed = !cm.mutateDeviceMetas([](std::vector<DeviceMeta>& metas) {
        DeviceMeta m; m.deviceId = L"unsaved_dev"; metas.push_back(m); return true;
    }, err);
    // 导入同样：写盘失败时不得把内存切到导入的配置
    const std::wstring importPath = std::wstring(tmpDir) + L"HL_import_fail_" +
                                    std::to_wstring(GetCurrentProcessId()) + L".json";
    {
        std::ofstream ofs(utils::WideToUtf8(importPath), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":2,"rules":[{"id":"imported","name":"导入","conditions":
          {"logic":"AND","conditions":[]},"start_chain":{"parallel":true,"items":[]}}]})JSON";
    }
    const bool importFailed = !cm.importFrom(importPath, err);
    const bool importRolledBack = cm.snapshot().rules.size() == rulesBefore;
    DeleteFileW(importPath.c_str());

    const bool rulesRolledBack = cm.snapshot().rules.size() == rulesBefore;
    const bool metasRolledBack = cm.snapshot().deviceMetas.size() == metasBefore;

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    if (created) DeleteFileW(blocker.c_str());

    EXPECT(created);
    EXPECT(rulesFailed);
    EXPECT(metasFailed);
    EXPECT(importFailed);
    EXPECT(rulesRolledBack);
    EXPECT(metasRolledBack);
    EXPECT(importRolledBack);
    return true;
}

// 配置导入预览与校验：只读比对差异，不修改当前内存/磁盘配置。
TTEST(config_preview_and_validate) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_preview_" +
                             std::to_wstring(GetCurrentProcessId());
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring curFile = dir + L"\\rules.json";
    const std::wstring impFile = dir + L"\\import.json";
    const std::wstring badFile = dir + L"\\bad.json";
    {
        std::ofstream ofs(utils::WideToUtf8(curFile), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":2,"settings":{"log_max_file_size_kb":1024,"log_level":2},
          "rules":[{"id":"r1","name":"规则一","conditions":{"logic":"AND","conditions":[]},"start_chain":{"parallel":true,"items":[]}},
                   {"id":"r2","name":"规则二","conditions":{"logic":"AND","conditions":[]},"start_chain":{"parallel":true,"items":[]}}],
          "device_meta":[]})JSON";
    }
    {
        std::ofstream ofs(utils::WideToUtf8(impFile), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":2,"settings":{"log_max_file_size_kb":512,"log_level":1},
          "rules":[{"id":"r1","name":"规则一","enabled":false,"conditions":{"logic":"AND","conditions":[]},"start_chain":{"parallel":true,"items":[]}},
                   {"id":"r3","name":"规则三","conditions":{"logic":"AND","conditions":[]},"start_chain":{"parallel":true,"items":[]}}],
          "device_meta":[{"device_id":"D1","alias":"A1","group":"G1"}]})JSON";
    }
    {
        std::ofstream ofs(utils::WideToUtf8(badFile), std::ios::binary | std::ios::trunc);
        ofs << R"JSON({"version":99,"rules":"not-an-array"})JSON";
    }
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());
    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const bool loaded = cm.load(err);
    ConfigPreview pv;
    const bool previewOk = ConfigManager::previewFile(impFile, pv, err);
    const size_t rulesAfterPreview = cm.snapshot().rules.size();
    ConfigValidation cv, bad;
    const bool validOk = ConfigManager::validateFile(impFile, cv, err);
    const bool badOk = ConfigManager::validateFile(badFile, bad, err);

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    DeleteFileW(curFile.c_str());
    DeleteFileW(impFile.c_str());
    DeleteFileW(badFile.c_str());
    RemoveDirectoryW(dir.c_str());
    cm.resetToDefault();

    EXPECT(loaded);
    EXPECT(previewOk);
    EXPECT(pv.currentRuleCount == 2 && pv.importedRuleCount == 2);
    EXPECT(pv.addedRules == 1 && pv.removedRules == 1 && pv.changedRules == 1);
    EXPECT(pv.changedSettings == 2);
    EXPECT(pv.ruleChanges.size() == 3);
    EXPECT(pv.settingChanges.size() == 2);
    EXPECT(rulesAfterPreview == 2);   // 预览绝不修改当前配置
    EXPECT(validOk && cv.valid && cv.version == 3 && cv.ruleCount == 2 && cv.metaCount == 1);
    EXPECT(!badOk && !bad.valid && !bad.errors.empty());
    return true;
}

// 日志单文件上限：JSON 往返、缺省保留、越界夹取。
TTEST(settings_log_max_file_size_kb_roundtrip) {
    Settings s;
    s.logMaxFileSizeKb = 256;
    const Json j = modeljson::settingsToJson(s);
    EXPECT(j["log_max_file_size_kb"].asInt(-1) == 256);
    Settings out;
    modeljson::settingsFromJson(j, out);
    EXPECT(out.logMaxFileSizeKb == 256);

    Json partial = Json::object();
    modeljson::settingsFromJson(partial, out);
    EXPECT(out.logMaxFileSizeKb == 256);   // 缺省不冲掉现有值
    partial["log_max_file_size_kb"] = 999999;
    modeljson::settingsFromJson(partial, out);
    EXPECT(out.logMaxFileSizeKb == 102400);
    partial["log_max_file_size_kb"] = -5;
    modeljson::settingsFromJson(partial, out);
    EXPECT(out.logMaxFileSizeKb == 0);
    return true;
}

// 界面语言随设置存放在 rules.json：JSON 往返、缺键保留现值、空串按 auto。
TTEST(settings_language_roundtrip) {
    Settings s;
    s.language = L"en-US";
    const Json j = modeljson::settingsToJson(s);
    EXPECT(j["language"].asString("") == "en-US");
    Settings out;
    modeljson::settingsFromJson(j, out);
    EXPECT(out.language == L"en-US");

    // 空字符串统一归一为 auto（不把空串写进运行时状态）
    Json empty = Json::object();
    empty["language"] = Json(std::string(""));
    out.language = L"zh-CN";
    modeljson::settingsFromJson(empty, out);
    EXPECT(out.language == L"auto");

    // 缺键保留现值（增量覆盖语义）
    Json partial = Json::object();
    partial["theme"] = Json(std::string("dark"));
    out.language = L"en-US";
    modeljson::settingsFromJson(partial, out);
    EXPECT(out.language == L"en-US");

    // 默认 Settings 的 language 是 auto
    EXPECT(Settings().language == L"auto");
    return true;
}

// 日志按大小轮转：未超限不动、超限滚动到 -001/-002、0 表示不限。
TTEST(logger_size_rotation) {
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_log_rotate_" +
                             std::to_wstring(GetCurrentProcessId());
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::wstring main = dir + L"\\hardware-launcher-20261224.log";
    auto writeMain = [&](size_t n) {
        std::ofstream ofs(utils::WideToUtf8(main), std::ios::binary | std::ios::trunc);
        ofs << std::string(n, 'x');
    };
    std::wstring cur = main;
    writeMain(100);
    const bool notYet = !RotateLogFileIfNeeded(dir, cur, 1000, L"20261224", 100);
    const bool firstRoll = RotateLogFileIfNeeded(dir, cur, 150, L"20261224", 100);
    const bool firstExists = fs::exists(dir + L"\\hardware-launcher-20261224-001.log", ec);
    const bool mainGone = !fs::exists(main, ec);
    const bool backToMain = (cur == main);

    writeMain(80);
    const bool secondRoll = RotateLogFileIfNeeded(dir, cur, 150, L"20261224", 100);
    const bool secondExists = fs::exists(dir + L"\\hardware-launcher-20261224-002.log", ec);
    const bool unlimited = !RotateLogFileIfNeeded(dir, cur, 0, L"20261224", 100000);

    LogEntry e;
    e.type = EventType::RuleTriggered;
    e.rule = L"my_rule";
    e.action = L"launch";
    e.result = L"ok";
    const std::wstring line = FormatLogLine(e);
    const bool lineOk = line.find(L"[RULE]") != std::wstring::npos &&
                        line.find(L"rule=my_rule") != std::wstring::npos &&
                        line.find(L"result=ok") != std::wstring::npos;

    fs::remove_all(dir, ec);
    EXPECT(notYet);
    EXPECT(firstRoll && firstExists && mainGone && backToMain);
    EXPECT(secondRoll && secondExists);
    EXPECT(unlimited);
    EXPECT(lineOk);
    return true;
}

// 配置损坏/缺失时的 resetToDefault 必须与 Settings 结构体默认值、UI「恢复默认」
// 完全同口径，否则「重置」与「恢复默认」会得到两套不同的默认配置。
TTEST(config_reset_default_matches_settings_struct) {
    ConfigManager::instance().resetToDefault();
    const Settings s = ConfigManager::instance().snapshot().settings;
    const Settings d;
    EXPECT(s.startWithWindows == d.startWithWindows);
    EXPECT(s.minimizeToTrayOnStart == d.minimizeToTrayOnStart);
    EXPECT(s.minimizeToTrayOnClose == d.minimizeToTrayOnClose);
    EXPECT(s.theme == d.theme);
    EXPECT(s.enableLogging == d.enableLogging);
    EXPECT(s.logLevel == d.logLevel);
    EXPECT(s.logRetentionDays == d.logRetentionDays);
    EXPECT(s.logMaxFileSizeKb == d.logMaxFileSizeKb);
    EXPECT(s.usbDebounceMs == d.usbDebounceMs);
    EXPECT(s.stateStableCount == d.stateStableCount);
    EXPECT(s.duplicateSuppressMs == d.duplicateSuppressMs);
    return true;
}

// 备份轮转：连续保存应保留最近 3 份 .bak/.bak.1/.bak.2/.bak.3，
// 且每份内容对应不同代次（旧实现 fs::rename 不覆盖目标，导致 .bak.1/.bak.2 永不更新）。
TTEST(config_backup_rotation_keeps_three_generations) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_backup_rot_" +
                             std::to_wstring(GetCurrentProcessId());
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());

    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    bool savesOk = true;
    // 首次保存时 rules.json 尚不存在，不产生 .bak；故需 5 次保存才轮转到 .bak.3。
    for (int i = 1; i <= 5; ++i) {
        cm.mutateRules([i](std::vector<RuleConfig>& rules) {
            rules.clear();
            RuleConfig r;
            r.id = L"r" + std::to_wstring(i);
            r.name = L"gen" + std::to_wstring(i);
            rules.push_back(r);
            return true;
        }, err);
        savesOk = savesOk && err.empty();
    }
    auto readText = [](const std::wstring& p) {
        std::ifstream ifs(utils::WideToUtf8(p), std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    };
    const std::wstring cfg = dir + L"\\rules.json";
    const std::string cur = readText(cfg);
    const std::string bak = readText(cfg + L".bak");       // 应为 gen4
    const std::string bak1 = readText(cfg + L".bak.1");    // 应为 gen3
    const std::string bak2 = readText(cfg + L".bak.2");    // 应为 gen2
    const std::string bak3 = readText(cfg + L".bak.3");    // 应为 gen1
    std::error_code ec;
    const bool exists3 = fs::exists(cfg + L".bak.3", ec);
    const bool distinct = !cur.empty() && cur != bak && bak != bak1 &&
                          bak1 != bak2 && bak2 != bak3;
    const bool hasGen5 = cur.find("gen5") != std::string::npos;
    const bool hasGen4 = bak.find("gen4") != std::string::npos;
    const bool hasGen3 = bak1.find("gen3") != std::string::npos;
    const bool hasGen2 = bak2.find("gen2") != std::string::npos;
    const bool hasGen1 = bak3.find("gen1") != std::string::npos;

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    fs::remove_all(dir, ec);
    cm.resetToDefault();

    EXPECT(savesOk);
    EXPECT(exists3);
    EXPECT(distinct);
    EXPECT(hasGen5 && hasGen4 && hasGen3 && hasGen2 && hasGen1);
    return true;
}

// 日志设置热更新：开关/等级/上限均可不重启生效（此前只热更新等级与大小上限）。
TTEST(logger_apply_settings_hot_reload) {
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_log_hot_" +
                             std::to_wstring(GetCurrentProcessId());
    std::error_code ec;
    fs::create_directories(dir, ec);
    Logger& lg = Logger::instance();
    lg.shutdown();
    Settings s;
    s.logDirectory = dir;
    s.logLevel = 3;
    s.enableLogging = false;
    s.logMaxFileSizeKb = 128;
    lg.initialize(s.logDirectory, s.logLevel, s.enableLogging, s.logRetentionDays, s.logMaxFileSizeKb);
    lg.clearHistory();   // 排除其它测试先前写入的内存历史
    const int initialLevel = lg.level();
    lg.log(3, EventType::Info, L"", L"", L"hot", L"disabled");
    const size_t disabledCount = lg.recent(100).size();

    s.enableLogging = true;
    s.logLevel = 1;
    s.logMaxFileSizeKb = 0;
    lg.applySettings(s);
    lg.log(3, EventType::Info, L"", L"", L"hot", L"filtered-by-level");
    lg.log(1, EventType::Warning, L"", L"", L"hot", L"enabled-now");
    const size_t enabledCount = lg.recent(100).size();
    const int hotLevel = lg.level();

    s.enableLogging = false;
    lg.applySettings(s);
    lg.shutdown();
    fs::remove_all(dir, ec);

    EXPECT(initialLevel == 3);
    EXPECT(disabledCount == 0);
    EXPECT(hotLevel == 1);
    EXPECT(enabledCount == 1);   // level=3 被过滤，level=1 记录成功
    return true;
}

TTEST(config_condition_disabled_state_roundtrip) {
    // C# 侧支持 "disabled"，C++ 侧 conditionStateToString 曾漏掉该分支，
    // 导致保存/读取后 Disabled 条件被悄悄改写成 Connected。
    RuleConfig r;
    r.id = L"r_disabled_state";
    r.name = L"Disabled state";
    ConditionNode n;
    n.deviceId = L"BT\\AABBCCDDEEFF";
    n.state = ConditionState::Disabled;
    r.conditions.children.push_back(n);
    const Json j = modeljson::ruleToJson(r);
    EXPECT(j["conditions"]["conditions"][0]["state"].asString() == "disabled");
    RuleConfig parsed;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, parsed, err));
    EXPECT(parsed.conditions.children.size() == 1);
    EXPECT(parsed.conditions.children[0].state == ConditionState::Disabled);
    return true;
}

TTEST(config_specific_conditions_roundtrip) {
    // 三种专有条件 + 新旧配置兼容：缺省 specific_kind 必须是 None
    RuleConfig r;
    r.id = L"r_specific";
    r.name = L"Specific";
    ConditionNode link;
    link.type = DeviceType::WiredNetwork;
    link.specific = SpecificCondition::NetworkLink;
    link.linkConnected = 0;
    ConditionNode wifi;
    wifi.type = DeviceType::WirelessNetwork;
    wifi.specific = SpecificCondition::WifiSsid;
    wifi.wifiMode = WifiSsidCondition::DisconnectedFrom;
    wifi.ssid.mode = MatchMode::Exact;
    wifi.ssid.pattern = L"GuestWiFi";
    ConditionNode count;
    count.type = DeviceType::Display;
    count.specific = SpecificCondition::DeviceCount;
    count.countOp = CountCompare::GreaterOrEqual;
    count.countValue = 2;
    ConditionNode legacy;
    legacy.deviceId = L"USB\\OLD";
    r.conditions.children = { link, wifi, count, legacy };

    const Json j = modeljson::ruleToJson(r);
    const auto& arr = j["conditions"]["conditions"];
    EXPECT(arr[0]["specific_kind"].asInt() == 1);
    EXPECT(arr[0]["link_connected"].asBool(true) == false);
    EXPECT(arr[1]["specific_kind"].asInt() == 2);
    EXPECT(arr[1]["wifi_mode"].asInt() == 1);
    EXPECT(arr[1]["ssid"]["pattern"].asString() == "GuestWiFi");
    EXPECT(arr[2]["specific_kind"].asInt() == 3);
    EXPECT(arr[2]["count_op"].asInt() == 2);
    EXPECT(arr[2]["count_value"].asInt() == 2);
    EXPECT(!arr[3].contains("specific_kind"));

    RuleConfig parsed;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, parsed, err));
    EXPECT(parsed.conditions.children.size() == 4);
    EXPECT(parsed.conditions.children[0].specific == SpecificCondition::NetworkLink);
    EXPECT(parsed.conditions.children[0].linkConnected == 0);
    EXPECT(parsed.conditions.children[1].specific == SpecificCondition::WifiSsid);
    EXPECT(parsed.conditions.children[1].wifiMode == WifiSsidCondition::DisconnectedFrom);
    EXPECT(parsed.conditions.children[1].ssid.pattern == L"GuestWiFi");
    EXPECT(parsed.conditions.children[2].specific == SpecificCondition::DeviceCount);
    EXPECT(parsed.conditions.children[2].countOp == CountCompare::GreaterOrEqual);
    EXPECT(parsed.conditions.children[2].countValue == 2);
    EXPECT(parsed.conditions.children[3].specific == SpecificCondition::None);

    // 越界值必须安全回退 None / 默认值，不改变语义
    Json bad = j;
    bad["conditions"]["conditions"][0]["specific_kind"] = 99;
    bad["conditions"]["conditions"][2]["count_value"] = 999;
    RuleConfig fallback;
    EXPECT(modeljson::ruleFromJson(bad, fallback, err));
    EXPECT(fallback.conditions.children[0].specific == SpecificCondition::None);
    EXPECT(fallback.conditions.children[2].countValue == 1);
    return true;
}

// 内容未变的重复保存必须跳过写盘与备份轮转：设置保存 / 规则开关都会触发 save，
// 无条件轮转会让 3 份历史备份迅速被无意义的重复保存挤掉。
TTEST(config_save_unchanged_skips_backup_rotation) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_save_skip_" +
                             std::to_wstring(GetCurrentProcessId());
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());

    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const std::wstring cfg = dir + L"\\rules.json";
    const std::wstring bak = cfg + L".bak";
    auto readText = [](const std::wstring& p) {
        std::ifstream ifs(utils::WideToUtf8(p), std::ios::binary);
        std::ostringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    };

    const bool firstOk = cm.save(err);
    // 哨兵占住 .bak：若下一次无变化 save 仍轮转，哨兵会被 rules.json 覆盖
    {
        std::ofstream ofs(utils::WideToUtf8(bak), std::ios::binary | std::ios::trunc);
        ofs << "SENTINEL";
    }
    const bool secondOk = cm.save(err);
    const std::string bakAfterSecond = readText(bak);

    // 真正改一次配置再保存，此时必须轮转并覆盖哨兵
    const bool mutateOk = cm.mutateRules([](std::vector<RuleConfig>& rules) {
        rules.clear();
        RuleConfig r;
        r.id = L"r_changed";
        r.name = L"changed";
        rules.push_back(r);
        return true;
    }, err);
    const std::string bakAfterMutate = readText(bak);

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    std::error_code ec;
    fs::remove_all(dir, ec);
    cm.resetToDefault();

    EXPECT(firstOk && secondOk);
    EXPECT(bakAfterSecond == "SENTINEL");
    EXPECT(mutateOk && err.empty());
    EXPECT(bakAfterMutate != "SENTINEL" && bakAfterMutate.find("\"version\"") != std::string::npos);
    return true;
}

// 带 UTF-8 BOM 的配置文件必须能正常加载，规则与设置不得丢失。
//
// 回归背景：Windows 记事本 / VS Code / PowerShell 保存的文本默认带 BOM，
// 而解析器原先不识别 BOM → 整份配置解析失败 → daemon 把全部规则与设置
// 重置为默认值。实测中「隐藏分类」等设置因此被清空，表现为设置刚保存就消失。
TTEST(config_load_accepts_utf8_bom) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_bom_" +
                             std::to_wstring(GetCurrentProcessId());
    std::error_code rmEc;
    fs::remove_all(dir, rmEc);
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());

    // 手工写一份带 BOM 的配置：一条规则 + 一个隐藏分类
    const std::wstring cfg = dir + L"\\rules.json";
    {
        std::ofstream ofs(utils::WideToUtf8(cfg), std::ios::binary | std::ios::trunc);
        ofs << "\xEF\xBB\xBF"
            << "{\"version\":1,\"settings\":{\"theme\":\"dark\",\"hidden_device_types\":[\"Camera\"]},"
            << "\"rules\":[{\"id\":\"r_bom\",\"name\":\"BOM rule\",\"enabled\":true,"
            << "\"conditions\":{\"logic\":\"And\",\"conditions\":[]},\"applications\":[]}]}";
    }

    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const bool loaded = cm.load(err);

    const Settings s = cm.snapshot().settings;
    const size_t ruleCount = cm.snapshot().rules.size();

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    std::error_code ec;
    fs::remove_all(dir, ec);
    cm.resetToDefault();

    EXPECT(loaded);
    EXPECT(ruleCount == 1);
    EXPECT(s.theme == L"dark");
    EXPECT(s.hiddenDeviceTypes.size() == 1);
    EXPECT(s.hiddenDeviceTypes[0] == "Camera");
    return true;
}

// UTF-16（记事本「Unicode」保存）也必须能加载，不能被判为非法配置。
TTEST(config_load_accepts_utf16) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_utf16_" +
                             std::to_wstring(GetCurrentProcessId());
    std::error_code rmEc;
    fs::remove_all(dir, rmEc);
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());

    const std::wstring cfg = dir + L"\\rules.json";
    {
        // "{\"version\":1,\"settings\":{\"theme\":\"light\"}}" 的 UTF-16LE 编码
        const std::string ascii =
            "{\"version\":1,\"settings\":{\"theme\":\"light\"},\"rules\":[]}";
        std::ofstream ofs(utils::WideToUtf8(cfg), std::ios::binary | std::ios::trunc);
        // 用 char 显式转型：0xFF/0xFE 超出 char 值域，直接 put(int) 会触发截断告警
        ofs.put(static_cast<char>(0xFF));
        ofs.put(static_cast<char>(0xFE));
        for (unsigned char c : ascii) {
            ofs.put(c);
            ofs.put(0);
        }
    }

    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const bool loaded = cm.load(err);
    const Settings s = cm.snapshot().settings;

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    std::error_code ec;
    fs::remove_all(dir, ec);
    cm.resetToDefault();

    EXPECT(loaded);
    EXPECT(s.theme == L"light");
    return true;
}

// 配置无法解析时，必须保留用户原始文件副本，不能直接覆盖丢失。
//
// 回归背景：load 失败原本直接 resetToDefault()，随后任意一次 save 就把
// 默认配置写回 rules.json，用户手工编辑的内容彻底消失且毫无提示。
TTEST(config_load_failure_preserves_original_file) {
    wchar_t oldDir[1024]{};
    DWORD oldLen = GetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir, 1024);
    wchar_t tmpDir[1024]{};
    GetTempPathW(1024, tmpDir);
    const std::wstring dir = std::wstring(tmpDir) + L"HL_corrupt_" +
                             std::to_wstring(GetCurrentProcessId());
    std::error_code rmEc;
    fs::remove_all(dir, rmEc);
    fs::create_directories(dir);
    SetEnvironmentVariableW(L"HL_CONFIG_DIR", dir.c_str());

    const std::wstring cfg = dir + L"\\rules.json";
    const std::string broken = "{ this is not valid json ";
    {
        std::ofstream ofs(utils::WideToUtf8(cfg), std::ios::binary | std::ios::trunc);
        ofs << broken;
    }

    ConfigManager& cm = ConfigManager::instance();
    std::wstring err;
    const bool loaded = cm.load(err);

    // 找一份 .corrupt- 副本，内容必须与原始坏文件一致
    bool found = false;
    std::string kept;
    for (fs::directory_iterator it(dir), end; it != end; ++it) {
        const std::wstring name = it->path().filename().wstring();
        if (name.rfind(L"rules.json.corrupt-", 0) == 0) {
            found = true;
            std::ifstream ifs(utils::WideToUtf8(it->path().wstring()),
                              std::ios::binary);
            std::ostringstream ss;
            ss << ifs.rdbuf();
            kept = ss.str();
        }
    }

    if (oldLen > 0 && oldLen < 1024) SetEnvironmentVariableW(L"HL_CONFIG_DIR", oldDir);
    else SetEnvironmentVariableW(L"HL_CONFIG_DIR", nullptr);
    std::error_code ec;
    fs::remove_all(dir, ec);
    cm.resetToDefault();

    EXPECT(!loaded);
    EXPECT(!err.empty());
    EXPECT(found);
    EXPECT(kept == broken);
    return true;
}

// settings.update 的增量语义：只发部分字段时，其余设置必须保持原值。
//
// 回归背景：settingsFromJson 原先对多数字段无条件写入硬编码默认值，
// 与 IPC 层注释声明的「其余设置保持原值」不符；且那些默认值与 Settings
// 结构体默认值冲突（enable_logging / log_retention_days / minimize_to_tray）。
TTEST(settings_partial_update_preserves_other_fields) {
    Settings s;
    s.theme = L"dark";
    s.enableLogging = false;
    s.logRetentionDays = 1;
    s.minimizeToTrayOnStart = false;
    s.minimizeToTrayOnClose = true;
    s.usbDebounceMs = 777;
    s.logLevel = 3;
    s.hiddenDeviceTypes = {"Camera", "Microphone"};

    Json patch = Json::object();
    patch["theme"] = Json(std::string("light"));

    modeljson::settingsFromJson(patch, s);

    EXPECT(s.theme == L"light");                       // 补丁里的字段生效
    EXPECT(s.enableLogging == false);                 // 其余保持原值
    EXPECT(s.logRetentionDays == 1);
    EXPECT(s.minimizeToTrayOnStart == false);
    EXPECT(s.usbDebounceMs == 777);
    EXPECT(s.logLevel == 3);
    EXPECT(s.hiddenDeviceTypes.size() == 2);           // 隐藏分类未被清空
    EXPECT(s.hiddenDeviceTypes[0] == "Camera");
    return true;
}

// 空数组必须能显式清空隐藏分类（与「键缺失=保留」区分开）。
TTEST(settings_empty_array_clears_hidden_types) {
    Settings s;
    s.hiddenDeviceTypes = {"Camera"};
    Json patch = Json::object();
    Json arr = Json::array();
    patch["hidden_device_types"] = arr;
    modeljson::settingsFromJson(patch, s);
    EXPECT(s.hiddenDeviceTypes.empty());
    return true;
}

// v1.4：启动/停止双链统一集成程序、服务、动作与流程控制，保留 stage 与并行开关。
TTEST(dual_chain_roundtrip_preserves_stage_and_parallel) {
    RuleConfig r;
    r.id = L"dual";
    r.name = L"双链";
    r.startChain.parallel = true;
    r.stopChain.parallel = false;
    ApplicationConfig app;
    app.id = L"a1"; app.name = L"OBS"; app.path = L"C:\\obs.exe";
    r.addApplication(app, ChainPhase::Start, 0);
    ActionStep wait;
    wait.kind = ActionStepKind::Wait;
    wait.delayMs = 1500;
    r.addAction(wait, ChainPhase::Start, 1);
    ActionStep cmd;
    cmd.kind = ActionStepKind::RunCommand;
    cmd.commandLine = L"echo stop";
    r.addAction(cmd, ChainPhase::Stop, 0);
    ServiceActionConfig svc;
    svc.name = L"Spooler";
    svc.disconnectAction = ServiceActionKind::Stop;
    r.addService(svc, ChainPhase::Stop, 1);

    const Json j = modeljson::ruleToJson(r);
    EXPECT(j.contains("start_chain"));
    EXPECT(j.contains("stop_chain"));
    EXPECT(j["start_chain"]["parallel"].asBool(false));
    EXPECT(!j["stop_chain"]["parallel"].asBool(true));
    EXPECT(!j.contains("applications"));
    EXPECT(!j.contains("services"));
    EXPECT(!j.contains("action_steps"));

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.startChain.items.size() == 2);
    EXPECT(back.startChain.items[0].kind == ChainItemKind::Application);
    EXPECT(back.startChain.items[0].stage == 0);
    EXPECT(back.startChain.items[1].kind == ChainItemKind::Action);
    EXPECT(back.startChain.items[1].stage == 1);
    EXPECT(back.startChain.items[1].action.delayMs == 1500);
    EXPECT(back.stopChain.items.size() == 2);
    EXPECT(back.stopChain.items[0].action.commandLine == L"echo stop");
    EXPECT(back.stopChain.items[1].service.disconnectAction == ServiceActionKind::Stop);
    EXPECT(back.applicationsOf(ChainPhase::Stop).empty());
    EXPECT(back.actionsOf(ChainPhase::Start).size() == 1);
    return true;
}

void registerConfigTests() {}
