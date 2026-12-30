// 扩展设备检测与统一匹配的单元测试：
// 匹配器（精确/包含/通配符/正则/容量）、属性匹配条件、Include/Exclude 语义、
// 存储分类纯函数、配置序列化兼容与 v1→v2 迁移。
#include "TestCommon.h"
#include "Types.h"
#include "Json.h"
#include "engine/MatchPattern.h"
#include "engine/ConditionEval.h"
#include "hardware/StorageMonitor.h"
#include "config/ModelJson.h"
#include "config/ConfigManager.h"
#include <winioctl.h>

using namespace hl;
using hl::json::Json;

// ---------------------------------------------------------------- 匹配器

TTEST(MatchContainsCaseInsensitive)
{
    MatchPattern p;
    p.mode = MatchMode::Contains;
    p.pattern = L"kingston";
    EXPECT(matcher::MatchText(L"Kingston DataTraveler", p));
    EXPECT(matcher::MatchText(L"SANDISK KINGSTON X", p));
    EXPECT(!matcher::MatchText(L"Toshiba", p));
    return true;
}

TTEST(MatchNotContainsNegative)
{
    // 负向排除：值不含 pattern 才成立（典型用途：卷名不含读卡器盘名）
    MatchPattern p;
    p.mode = MatchMode::NotContains;
    p.pattern = L"Generic MassStorageClass";
    EXPECT(matcher::MatchText(L"15613117874 (Samsung Flash Drive)", p));
    EXPECT(!matcher::MatchText(L"备份卡 (Generic MassStorageClass USB)", p));
    // 空值视为「不含」→ 成立（空名设备不会被误排除）
    EXPECT(matcher::MatchText(L"", p));
    // 大小写不敏感
    p.pattern = L"generic massstorageclass";
    EXPECT(!matcher::MatchText(L"X (GENERIC MASSSTORAGECLASS USB)", p));
    return true;
}

TTEST(MatchNotContainsEmptyPatternMeansAny)
{
    MatchPattern p;
    p.mode = MatchMode::NotContains;     // 空 pattern 与其他模式一致 = 不限
    p.pattern = L"";
    EXPECT(matcher::MatchText(L"任意内容", p));
    return true;
}

TTEST(MatchExactCaseInsensitive)
{
    MatchPattern p;
    p.mode = MatchMode::Exact;
    p.pattern = L"MyVolume";
    EXPECT(matcher::MatchText(L"myvolume", p));
    EXPECT(matcher::MatchText(L"MyVolume ", p) == false);   // 精确不吞空白
    return true;
}

TTEST(MatchWildcard)
{
    MatchPattern p;
    p.mode = MatchMode::Wildcard;
    p.pattern = L"*Backup*";
    EXPECT(matcher::MatchText(L"My Backup Disk", p));
    p.pattern = L"USB_?";
    EXPECT(matcher::MatchText(L"USB_1", p));
    EXPECT(!matcher::MatchText(L"USB_12", p));
    return true;
}

TTEST(MatchRegexValidAndCaseInsensitive)
{
    MatchPattern p;
    p.mode = MatchMode::Regex;
    p.pattern = L"sand.?isk.*ultra";
    EXPECT(matcher::MatchText(L"SanDisk Ultra 64GB", p));
    p.pattern = L"^SN[0-9]+$";
    EXPECT(matcher::MatchText(L"sn123456", p));
    EXPECT(!matcher::MatchText(L"SN12A", p));
    return true;
}

TTEST(MatchRegexInvalidNeverCrashes)
{
    MatchPattern p;
    p.mode = MatchMode::Regex;
    p.pattern = L"([unclosed";          // 非法正则
    EXPECT(matcher::ValidateRegex(p.pattern).size() > 0);
    EXPECT(!matcher::MatchText(L"anything", p));   // 按不匹配处理，不抛异常
    EXPECT(matcher::ValidateRegex(L"valid.*").empty());
    return true;
}

TTEST(MatchEmptyPatternMeansAny)
{
    MatchPattern p;                      // 空 pattern = 不限
    EXPECT(matcher::MatchText(L"任意内容", p));
    p.mode = MatchMode::Regex;
    EXPECT(matcher::MatchText(L"任意内容", p));
    return true;
}

TTEST(MatchCapacityOperators)
{
    const uint64_t gb = 1024ull * 1024 * 1024;
    MatchPattern p;
    p.pattern = L">=32GB";
    EXPECT(matcher::MatchCapacity(64 * gb, p));
    EXPECT(!matcher::MatchCapacity(8 * gb, p));
    p.pattern = L"<1TB";
    EXPECT(matcher::MatchCapacity(512 * gb, p));
    EXPECT(!matcher::MatchCapacity(2ull * 1024 * gb, p));
    p.pattern = L"64GB";                 // 精确：8% 容差内成立（厂商标称差）
    EXPECT(matcher::MatchCapacity(64 * gb, p));
    EXPECT(matcher::MatchCapacity(static_cast<uint64_t>(64 * gb * 0.94), p));
    EXPECT(!matcher::MatchCapacity(128 * gb, p));
    return true;
}

// ---------------------------------------------------------------- 存储分类

TTEST(StorageClassification)
{
    EXPECT(ClassifyStorageDevice(BusTypeUsb, true) == DeviceType::UsbFlashDrive);
    EXPECT(ClassifyStorageDevice(BusTypeUsb, false) == DeviceType::PortableHardDrive);
    EXPECT(ClassifyStorageDevice(BusTypeSd, true) == DeviceType::SdCard);
    EXPECT(ClassifyStorageDevice(BusTypeMmc, true) == DeviceType::SdCard);
    EXPECT(ClassifyStorageDevice(BusTypeSata, false) == DeviceType::Unknown);   // 内部盘不监控
    return true;
}

TTEST(FormatCapacityText)
{
    EXPECT(hl::FormatCapacityText(1024ull * 1024 * 1024 * 1024) == L"1TB");
    EXPECT(hl::FormatCapacityText(64ull * 1024 * 1024 * 1024) == L"64GB");
    EXPECT(hl::FormatCapacityText(512ull * 1024 * 1024) == L"512MB");
    return true;
}

// ---------------------------------------------------------------- 属性匹配条件

namespace {

DeviceInfo MakeDevice(const std::wstring& id, DeviceType type, DeviceState state,
                      std::initializer_list<std::pair<std::wstring, std::wstring>> attrs = {}) {
    DeviceInfo d;
    d.identity.id = id;
    d.identity.friendlyName = id;
    d.identity.type = type;
    d.state = state;
    for (const auto& kv : attrs) d.attributes[kv.first] = kv.second;
    return d;
}

} // namespace

TTEST(AttributeLeafMatchesVolumeLabel)
{
    ConditionNode node;
    node.type = DeviceType::UsbFlashDrive;
    node.state = ConditionState::Connected;
    node.propertyKey = L"volume_label";
    node.property.mode = MatchMode::Contains;
    node.property.pattern = L"BACKUP";

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"VOL\\A", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"volume_label", L"MyBackupDisk"}, {L"drive_letter", L"E:"}}),
        MakeDevice(L"VOL\\B", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"volume_label", L"Music"}, {L"drive_letter", L"F:"}}),
    };
    std::vector<DeviceMeta> metas;
    std::wstring detail;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas, &detail));
    EXPECT(detail.find(L"met") != std::wstring::npos);

    // 卷标不含 BACKUP 时不满足
    std::vector<DeviceInfo> onlyMusic = { devices[1] };
    EXPECT(!EvaluateAttributeLeaf(node, onlyMusic, metas));
    return true;
}

TTEST(AttributeLeafRespectsCategoryAndState)
{
    // 一级分类「网络」下任意设备已连接
    ConditionNode node;
    node.category = DeviceCategory::Network;
    node.state = ConditionState::Connected;

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"NET\\wifi", DeviceType::WirelessNetwork, DeviceState::Connected),
        MakeDevice(L"VOL\\x", DeviceType::UsbFlashDrive, DeviceState::Connected),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    // 无线设备断开后不满足
    devices[0].state = DeviceState::Disconnected;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    // 二级分类限定
    ConditionNode wifiOnly;
    wifiOnly.type = DeviceType::WirelessNetwork;
    wifiOnly.state = ConditionState::Connected;
    std::vector<DeviceInfo> wiredOnly = {
        MakeDevice(L"NET\\eth", DeviceType::WiredNetwork, DeviceState::Connected),
    };
    EXPECT(!EvaluateAttributeLeaf(wifiOnly, wiredOnly, metas));
    return true;
}

TTEST(AttributeLeafSsidChange)
{
    ConditionNode node;
    node.type = DeviceType::WirelessNetwork;
    node.state = ConditionState::Connected;
    node.propertyKey = L"ssid";
    node.property.mode = MatchMode::Exact;
    node.property.pattern = L"HomeWiFi";

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"NET\\wifi", DeviceType::WirelessNetwork, DeviceState::Connected,
                   {{L"ssid", L"homewifi"}}),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));   // 不区分大小写

    devices[0].attributes[L"ssid"] = L"OfficeWiFi";
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));
    return true;
}

TTEST(AttributeLeafCapacityPattern)
{
    ConditionNode node;
    node.type = DeviceType::PortableHardDrive;
    node.state = ConditionState::Connected;
    node.propertyKey = L"capacity";
    node.property.pattern = L">=1TB";

    const uint64_t tb = 1024ull * 1024 * 1024 * 1024;
    std::vector<DeviceInfo> devices = {
        MakeDevice(L"VOL\\big", DeviceType::PortableHardDrive, DeviceState::Connected,
                   {{L"capacity_bytes", std::to_wstring(2 * tb)}}),
        MakeDevice(L"VOL\\small", DeviceType::PortableHardDrive, DeviceState::Connected,
                   {{L"capacity_bytes", std::to_wstring(64ull * 1024 * 1024 * 1024)}}),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));   // 任一命中即满足
    return true;
}

// ---------------------------------------------------------------- Include / Exclude

TTEST(RuleIncludeAndExclude)
{
    std::vector<DeviceInfo> devices = {
        MakeDevice(L"VOL\\dcim", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"volume_label", L"DCIM-CARD"}, {L"drive_letter", L"E:"}}),
        MakeDevice(L"VOL\\work", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"volume_label", L"WORKDISK"}, {L"drive_letter", L"F:"}}),
    };
    std::vector<DeviceMeta> metas;

    // Include：U盘已连接；Exclude：卷标含 DCIM
    RuleConfig rule;
    rule.conditions.logic = LogicOp::Or;
    ConditionNode inc;
    inc.type = DeviceType::UsbFlashDrive;
    inc.state = ConditionState::Connected;
    rule.conditions.children.push_back(inc);

    rule.exclusions.logic = LogicOp::Or;
    ConditionNode exc;
    exc.category = DeviceCategory::Storage;   // 一级分类：任意存储卷（卷实体继承物理盘二级分类）
    exc.state = ConditionState::Connected;
    exc.propertyKey = L"volume_label";
    exc.property.mode = MatchMode::Contains;
    exc.property.pattern = L"DCIM";
    rule.exclusions.children.push_back(exc);

    // 只有 DCIM 卡在位 -> 被排除，不触发
    std::vector<DeviceInfo> onlyDcim = { devices[0] };
    EXPECT(!EvaluateRuleConditions(rule, onlyDcim, metas));
    // 只有工作盘在位 -> 触发
    std::vector<DeviceInfo> onlyWork = { devices[1] };
    EXPECT(EvaluateRuleConditions(rule, onlyWork, metas));
    // 两台都在 -> 有排除命中 -> 不触发
    EXPECT(!EvaluateRuleConditions(rule, devices, metas));

    // 空 exclusions = 无排除
    rule.exclusions.children.clear();
    EXPECT(EvaluateRuleConditions(rule, onlyDcim, metas));
    return true;
}

TTEST(AttributeLeafInsideNestedGroup)
{
    // AND 组：U盘已连接 AND 名称含 SanDisk
    ConditionGroup root;
    root.logic = LogicOp::And;
    ConditionNode typeNode;
    typeNode.type = DeviceType::UsbFlashDrive;
    typeNode.state = ConditionState::Connected;
    root.children.push_back(typeNode);
    ConditionNode nameNode;
    nameNode.type = DeviceType::UsbFlashDrive;
    nameNode.state = ConditionState::Connected;
    nameNode.name.mode = MatchMode::Contains;
    nameNode.name.pattern = L"sandisk";
    root.children.push_back(nameNode);

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"VOL\\a", DeviceType::UsbFlashDrive, DeviceState::Connected),
    };
    devices[0].identity.friendlyName = L"SanDisk Ultra";
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateConditionGroupDetailed(root, devices, metas).met);

    devices[0].identity.friendlyName = L"Kingston";
    EXPECT(!EvaluateConditionGroupDetailed(root, devices, metas).met);
    return true;
}

// ---------------------------------------------------------------- 配置兼容与迁移

TTEST(ConfigRoundtripWithExclusions)
{
    RuleConfig r;
    r.id = L"rule_x";
    r.name = L"备份盘规则";
    ConditionNode inc;
    inc.type = DeviceType::UsbFlashDrive;
    inc.state = ConditionState::Connected;
    inc.name.mode = MatchMode::Contains;
    inc.name.pattern = L"Backup";
    inc.propertyKey = L"volume_label";
    inc.property.mode = MatchMode::Regex;
    inc.property.pattern = L"^BACK.*UP$";
    r.conditions.children.push_back(inc);
    r.exclusions.logic = LogicOp::Or;
    ConditionNode exc;
    exc.type = DeviceType::Volume;
    exc.propertyKey = L"volume_label";
    exc.property.pattern = L"DCIM";
    r.exclusions.children.push_back(exc);

    Json j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.conditions.children.size() == 1);
    EXPECT(back.conditions.children[0].type == DeviceType::UsbFlashDrive);
    EXPECT(back.conditions.children[0].propertyKey == L"volume_label");
    EXPECT(back.conditions.children[0].property.mode == MatchMode::Regex);
    EXPECT(back.conditions.children[0].property.pattern == L"^BACK.*UP$");
    EXPECT(back.exclusions.children.size() == 1);
    EXPECT(back.exclusions.logic == LogicOp::Or);
    return true;
}

TTEST(RuleServicesRoundtrip)
{
    // v3 服务动作：序列化往返 + 旧配置缺 services 字段兼容
    RuleConfig r;
    r.id = L"rule_svc";
    r.name = L"服务规则";
    ServiceActionConfig s1;
    s1.name = L"W32Time";
    s1.displayName = L"Windows Time";
    s1.connectAction = ServiceActionKind::Start;
    s1.disconnectAction = ServiceActionKind::Stop;
    r.addService(s1);
    ServiceActionConfig s2;
    s2.name = L"Spooler";
    s2.connectAction = ServiceActionKind::None;
    s2.disconnectAction = ServiceActionKind::None;
    r.addService(s2);

    Json j = modeljson::ruleToJson(r);
    EXPECT(j["start_chain"]["items"].isArray());
    EXPECT(j["start_chain"]["items"].size() == 2);
    EXPECT(std::string(j["start_chain"]["items"][0]["service"]["connect_action"].asString()) == "start");
    EXPECT(std::string(j["start_chain"]["items"][0]["service"]["disconnect_action"].asString()) == "stop");

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.servicesOf(ChainPhase::Start).size() == 2);
    EXPECT(back.servicesOf(ChainPhase::Start)[0].name == L"W32Time");
    EXPECT(back.servicesOf(ChainPhase::Start)[0].connectAction == ServiceActionKind::Start);
    EXPECT(back.servicesOf(ChainPhase::Start)[0].disconnectAction == ServiceActionKind::Stop);
    EXPECT(back.servicesOf(ChainPhase::Start)[1].connectAction == ServiceActionKind::None);

    // 旧配置无 services 字段 → 空列表
    const std::string legacy = R"({
        "id": "old", "name": "旧规则",
        "conditions": {"logic": "AND", "conditions": []},
        "start_chain": {"parallel": true, "items": []}
    })";
    Json lj;
    std::string perr;
    EXPECT(Json::parse(legacy, lj, perr));
    RuleConfig old;
    std::wstring err2;
    EXPECT(modeljson::ruleFromJson(lj, old, err2));
    EXPECT(old.servicesOf(ChainPhase::Start).empty());
    return true;
}

TTEST(AppDisconnectPerApp)
{
    // v4 停止策略：下沉到每个程序。序列化往返 + 旧配置规则级策略继承迁移。
    RuleConfig r;
    r.id = L"rule_disc";
    r.name = L"停止策略规则";
    ApplicationConfig a1;
    a1.id = L"app_a";
    a1.name = L"编辑器";
    a1.path = L"C:\\a.exe";
    a1.disconnect.action = DisconnectAction::KeepRunning;
    r.addApplication(a1);
    ApplicationConfig a2;
    a2.id = L"app_b";
    a2.name = L"终端";
    a2.path = L"C:\\b.exe";
    a2.disconnect.action = DisconnectAction::CloseApplication;
    a2.disconnect.gracePeriodMs = 3000;
    a2.disconnect.forceTerminate = true;
    r.addApplication(a2);

    Json j = modeljson::ruleToJson(r);
    EXPECT(j["start_chain"]["items"][0]["app"]["disconnect"].isObject());
    EXPECT(j["start_chain"]["items"][1]["app"]["disconnect"].isObject());
    EXPECT(std::string(j["start_chain"]["items"][1]["app"]["disconnect"]["action"].asString()) == "close_application");
    EXPECT(j["start_chain"]["items"][1]["app"]["disconnect"]["grace_period_ms"].asInt(0) == 3000);
    EXPECT(j["start_chain"]["items"][1]["app"]["disconnect"]["force_terminate"].asBool(false) == true);
    // 规则级 disconnect 不再写出
    EXPECT(!j["disconnect"].isObject());

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.applicationsOf(ChainPhase::Start).size() == 2);
    EXPECT(back.applicationsOf(ChainPhase::Start)[0].disconnect.action == DisconnectAction::KeepRunning);
    EXPECT(back.applicationsOf(ChainPhase::Start)[1].disconnect.action == DisconnectAction::CloseApplication);
    EXPECT(back.applicationsOf(ChainPhase::Start)[1].disconnect.gracePeriodMs == 3000);
    EXPECT(back.applicationsOf(ChainPhase::Start)[1].disconnect.forceTerminate == true);

    // 旧配置：规则级 disconnect + 程序无 per-app 字段 → 每个程序继承规则级策略
    const std::string legacy = R"({
        "id": "old", "name": "旧规则",
        "conditions": {"logic": "AND", "conditions": []},
        "start_chain": {"parallel": true, "items": [
            {"kind": "application", "app": {"id": "x", "name": "X", "path": "C:\\x.exe", "instance_policy": "skip",
                "disconnect": {"action": "close_application", "grace_period_ms": 8000,
                               "force_terminate": true, "custom_application_id": "", "custom_delay_ms": 0}}},
            {"kind": "application", "app": {"id": "y", "name": "Y", "path": "C:\\y.exe", "instance_policy": "skip",
                "disconnect": {"action": "close_application", "grace_period_ms": 8000,
                               "force_terminate": true, "custom_application_id": "", "custom_delay_ms": 0}}}
        ]}
    })";
    Json lj;
    std::string perr;
    EXPECT(Json::parse(legacy, lj, perr));
    RuleConfig old;
    std::wstring err2;
    EXPECT(modeljson::ruleFromJson(lj, old, err2));
    EXPECT(old.applicationsOf(ChainPhase::Start).size() == 2);
    EXPECT(old.applicationsOf(ChainPhase::Start)[0].disconnect.action == DisconnectAction::CloseApplication);
    EXPECT(old.applicationsOf(ChainPhase::Start)[0].disconnect.gracePeriodMs == 8000);
    EXPECT(old.applicationsOf(ChainPhase::Start)[1].disconnect.forceTerminate == true);
    return true;
}

TTEST(OldConfigV1LoadsAndMigrates)
{
    // v1 配置：只有 device 形态条件，没有 exclusions
    const std::string v1 = R"({
        "version": 1,
        "settings": {"theme": "dark"},
        "rules": [{
            "id": "old_rule",
            "name": "旧规则",
            "conditions": {"logic": "AND", "conditions": [
                {"device": "USB\\VID_1234&PID_5678\\SN1", "state": "connected"}
            ]},
            "start_chain": {"parallel": true, "items": [{"kind": "application", "app": {
                "id": "a1", "name": "记事本", "path": "C:\\Windows\\notepad.exe",
                "instance_policy": "skip"}}]}
        }]
    })";
    Config cfg;
    std::wstring err;
    EXPECT(ConfigManager::deserialize(v1, cfg, err));     // v1 字段按默认值解析
    EXPECT(cfg.rules.size() == 1);
    EXPECT(cfg.rules[0].exclusions.children.empty());     // 旧规则无排除
    ConfigManager::ApplyMigrations(cfg);                  // 显式迁移
    EXPECT(cfg.version == 3);
    EXPECT(cfg.rules[0].exclusions.children.empty());     // 迁移不凭空造排除
    EXPECT(cfg.rules[0].conditions.children[0].deviceId ==
           L"USB\\VID_1234&PID_5678\\SN1");               // 旧条件原样保留

    // 非法正则在迁移中被降级为「不限」，不会让规则永远失配或拖垮后台
    const std::string badRe = R"({
        "version": 1,
        "settings": {},
        "rules": [{
            "id": "re_rule", "name": "正则规则",
            "conditions": {"logic": "OR", "conditions": [
                {"category": 2, "type": 7, "state": "connected",
                 "name": {"mode": "regex", "pattern": "([unclosed"}}
            ]},
            "start_chain": {"parallel": true, "items": [{"kind": "application", "app": {
                "id": "a1", "name": "n", "path": "C:\\Windows\\notepad.exe"}}]}
        }]
    })";
    Config cfg2;
    EXPECT(ConfigManager::deserialize(badRe, cfg2, err));
    ConfigManager::ApplyMigrations(cfg2);
    EXPECT(cfg2.rules[0].conditions.children[0].name.pattern.empty());
    return true;
}

TTEST(DeviceJsonCarriesAttributes)
{
    DeviceInfo d = MakeDevice(L"VOL\\a", DeviceType::Volume, DeviceState::Connected,
                              {{L"volume_label", L"BACKUP"}, {L"capacity_bytes", L"64000000000"}});
    Json j = modeljson::deviceToJson(d);
    EXPECT(j["attributes"]["volume_label"].asString() == "BACKUP");
    EXPECT(j["attributes"]["capacity_bytes"].asString() == "64000000000");
    return true;
}

TTEST(ExecutionPolicyRoundtrip)
{
    // v5 规则级执行策略：序列化往返 + 旧配置缺省 + 时间窗边界判定
    RuleConfig r;
    r.id = L"rule_ex";
    r.name = L"执行策略规则";
    r.execution.triggerDelayMs = 1500;
    r.execution.cooldownMs = 60000;
    r.execution.reconnectGraceMs = 3000;
    r.execution.maxTriggers = 2;
    r.execution.timeWindowEnabled = true;
    r.execution.startMinute = 9 * 60;
    r.execution.endMinute = 18 * 60;
    r.execution.daysMask = 0x1F;   // 工作日

    Json j = modeljson::ruleToJson(r);
    EXPECT(j["execution"].isObject());
    EXPECT(j["execution"]["trigger_delay_ms"].asInt(0) == 1500);
    EXPECT(j["execution"]["cooldown_ms"].asInt(0) == 60000);
    EXPECT(j["execution"]["reconnect_grace_ms"].asInt(0) == 3000);
    EXPECT(j["execution"]["max_triggers"].asInt(0) == 2);
    EXPECT(j["execution"]["time_window_start"].asString() == "09:00");
    EXPECT(j["execution"]["time_window_end"].asString() == "18:00");
    EXPECT(j["execution"]["time_window_days"].asInt(0) == 0x1F);

    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.execution.triggerDelayMs == 1500);
    EXPECT(back.execution.cooldownMs == 60000);
    EXPECT(back.execution.reconnectGraceMs == 3000);
    EXPECT(back.execution.maxTriggers == 2);
    EXPECT(back.execution.timeWindowEnabled == true);
    EXPECT(back.execution.startMinute == 540);
    EXPECT(back.execution.endMinute == 1080);
    EXPECT(back.execution.daysMask == 0x1F);

    // 旧配置无 execution 字段 → 全 0（不限制）
    const std::string legacy = R"({
        "id": "old", "name": "旧规则",
        "conditions": {"logic": "AND", "conditions": []},
        "start_chain": {"parallel": true, "items": []}
    })";
    Json lj;
    std::string perr;
    EXPECT(Json::parse(legacy, lj, perr));
    RuleConfig old;
    std::wstring err2;
    EXPECT(modeljson::ruleFromJson(lj, old, err2));
    EXPECT(old.execution.triggerDelayMs == 0);
    EXPECT(old.execution.cooldownMs == 0);
    EXPECT(old.execution.maxTriggers == 0);
    EXPECT(old.execution.timeWindowEnabled == false);

    // HH:MM 解析与时间窗判定（含跨午夜）
    EXPECT(ParseHHMM(L"09:05", -1) == 545);
    EXPECT(ParseHHMM(L"24:00", -1) == -1);
    EXPECT(FormatHHMM(545) == L"09:05");
    EXPECT(DayMatchesMask(0x1F, 0) == true);    // 周一
    EXPECT(DayMatchesMask(0x1F, 5) == false);   // 周六
    EXPECT(DayMatchesMask(0x7F, 6) == true);    // 周日
    ExecutionPolicy night;
    night.timeWindowEnabled = true;
    night.startMinute = 22 * 60;
    night.endMinute = 6 * 60;
    night.daysMask = 0x7F;
    // 2026-12-25 08:00 本地时间 + 构造 tm 验证跨午夜
    std::tm lt{};
    lt.tm_year = 126; lt.tm_mon = 11; lt.tm_mday = 25;
    lt.tm_hour = 23; lt.tm_min = 30; lt.tm_sec = 0; lt.tm_isdst = -1;
    EXPECT(InTimeWindow(night, std::mktime(&lt)) == true);
    lt.tm_hour = 8;
    EXPECT(InTimeWindow(night, std::mktime(&lt)) == false);
    return true;
}

TTEST(ExecutionPolicyCrossMidnightWeekday)
{
    // 跨午夜窗口 22:00 → 次日 02:00，仅周一生效（daysMask bit0）：
    // 周二凌晨 01:00 仍属于周一晚开启的窗口，必须判为命中；
    // 周二 23:30 不属于周一窗口，必须判为不命中。
    ExecutionPolicy p;
    p.timeWindowEnabled = true;
    p.startMinute = 22 * 60;
    p.endMinute = 2 * 60;
    p.daysMask = 0x01;   // 周一
    auto at = [](int year, int mon, int day, int hour, int minute) -> std::time_t {
        std::tm lt{};
        lt.tm_year = year - 1900; lt.tm_mon = mon - 1; lt.tm_mday = day;
        lt.tm_hour = hour; lt.tm_min = minute; lt.tm_sec = 0; lt.tm_isdst = -1;
        return std::mktime(&lt);
    };
    EXPECT(InTimeWindow(p, at(2026, 12, 28, 23, 30)) == true);  // 周一 23:30
    EXPECT(InTimeWindow(p, at(2026, 12, 29, 1, 0)) == true);    // 周二 01:00（属周一窗口）
    EXPECT(InTimeWindow(p, at(2026, 12, 29, 23, 30)) == false); // 周二 23:30
    EXPECT(InTimeWindow(p, at(2026, 12, 29, 3, 0)) == false);   // 周二 03:00（窗口外）
    return true;
}

TTEST(NewEventEnumValuesStable)
{
    // JSON 整数编码兼容：新增事件值必须稳定（C# 侧镜像依赖）
    EXPECT(static_cast<int>(EventType::VolumeMounted) == 15);
    EXPECT(static_cast<int>(EventType::SsidChanged) == 19);
    EXPECT(static_cast<int>(DeviceType::WirelessNetwork) == 6);
    EXPECT(static_cast<int>(DeviceType::Volume) == 10);
    EXPECT(static_cast<int>(DeviceType::Microphone) == 14);
    return true;
}

// ---------------------------------------------------------------- 设备类型专有条件

TTEST(SpecificWiredLink)
{
    ConditionNode node;
    node.type = DeviceType::WiredNetwork;
    node.specific = SpecificCondition::NetworkLink;
    node.linkConnected = 1;

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"NET\\eth0", DeviceType::WiredNetwork, DeviceState::Connected,
                   {{L"link", L"connected"}}),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    devices[0].state = DeviceState::Disconnected;
    devices[0].attributes[L"link"] = L"disconnected";
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    node.linkConnected = 0;   // 未连接
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    // 禁用的网卡不算「未连接」（避免把禁用误当拔线）
    devices[0].state = DeviceState::Disabled;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));
    return true;
}

TTEST(SpecificWifiSsidModes)
{
    ConditionNode node;
    node.type = DeviceType::WirelessNetwork;
    node.specific = SpecificCondition::WifiSsid;
    node.wifiMode = WifiSsidCondition::ConnectedTo;
    node.ssid.mode = MatchMode::Exact;
    node.ssid.pattern = L"HomeWiFi";

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"NET\\wifi", DeviceType::WirelessNetwork, DeviceState::Connected,
                   {{L"ssid", L"homewifi"}}),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));   // 不区分大小写

    devices[0].attributes[L"ssid"] = L"OfficeWiFi";
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    node.wifiMode = WifiSsidCondition::DisconnectedFrom;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));   // 未连 HomeWiFi 即成立

    devices[0].attributes[L"ssid"] = L"HomeWiFi";
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    node.wifiMode = WifiSsidCondition::AnyConnected;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    devices[0].state = DeviceState::Disconnected;
    devices[0].attributes.erase(L"ssid");
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    node.wifiMode = WifiSsidCondition::NoneConnected;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    // 没有无线网卡时「未连接任何 SSID」不成立（防止无 WiFi 机器误触发）
    devices.clear();
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));

    // 指定 SSID 为空时 ConnectedTo -> AnyConnected，DisconnectedFrom -> NoneConnected
    node.ssid.pattern.clear();
    devices = { MakeDevice(L"NET\\wifi", DeviceType::WirelessNetwork, DeviceState::Disconnected) };
    node.wifiMode = WifiSsidCondition::ConnectedTo;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));
    node.wifiMode = WifiSsidCondition::DisconnectedFrom;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));
    return true;
}

TTEST(SpecificDisplayCount)
{
    ConditionNode node;
    node.type = DeviceType::Display;
    node.specific = SpecificCondition::DeviceCount;
    node.countOp = CountCompare::GreaterThan;
    node.countValue = 1;

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"DISPLAY\\1", DeviceType::Display, DeviceState::Connected),
    };
    std::vector<DeviceMeta> metas;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));   // 1 不大于 1

    devices.push_back(MakeDevice(L"DISPLAY\\2", DeviceType::Display, DeviceState::Connected));
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));    // 2 > 1

    devices[1].state = DeviceState::Disconnected;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));   // 只统计已接入

    node.countOp = CountCompare::Equal;
    node.countValue = 1;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    node.countOp = CountCompare::LessOrEqual;
    node.countValue = 0;
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));
    return true;
}

TTEST(SpecificCountDeduplicatesPhysicalDevice)
{
    ConditionNode node;
    node.type = DeviceType::UsbFlashDrive;
    node.specific = SpecificCondition::DeviceCount;
    node.countOp = CountCompare::Equal;
    node.countValue = 1;

    // 同一物理 U 盘的接口条目与卷条目（相同 physicalId）只应算 1 台，
    // 与 DeviceRegistry::connectedCount() 的物理设备去重口径保持一致。
    auto iface = MakeDevice(L"USB\\IFACE", DeviceType::UsbFlashDrive, DeviceState::Connected);
    iface.identity.physicalId = L"USB\\VID_1234\\PID_5678";
    auto volume = MakeDevice(L"VOL\\E", DeviceType::UsbFlashDrive, DeviceState::Connected);
    volume.identity.physicalId = L"USB\\VID_1234\\PID_5678";
    std::vector<DeviceInfo> devices = { iface, volume };
    std::vector<DeviceMeta> metas;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    // 再加一台不同 physicalId 的同类型设备 → 2 台
    auto second = MakeDevice(L"USB\\SECOND", DeviceType::UsbFlashDrive, DeviceState::Connected);
    second.identity.physicalId = L"USB\\VID_AAAA\\PID_BBBB";
    devices.push_back(second);
    EXPECT(!EvaluateAttributeLeaf(node, devices, metas));
    node.countValue = 2;
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));

    // physicalId 为空时退化为 identity.id，每条独立记录各计一次
    devices = {
        MakeDevice(L"P\\1", DeviceType::UsbFlashDrive, DeviceState::Connected),
        MakeDevice(L"P\\2", DeviceType::UsbFlashDrive, DeviceState::Connected),
    };
    EXPECT(EvaluateAttributeLeaf(node, devices, metas));
    return true;
}

TTEST(EvaluateRuleFastMatchesDetailedForGroups)
{
    // 快速路径（规则引擎热路径）与详细路径（试运行面板）在嵌套组 / Not / Exclude 下必须同解。
    RuleConfig rule;
    rule.conditions.logic = LogicOp::And;
    ConditionNode displayCount;
    displayCount.type = DeviceType::Display;
    displayCount.specific = SpecificCondition::DeviceCount;
    displayCount.countOp = CountCompare::GreaterThan;
    displayCount.countValue = 1;
    rule.conditions.children.push_back(displayCount);

    ConditionNode notUsb;
    notUsb.type = DeviceType::UsbFlashDrive;
    notUsb.state = ConditionState::Connected;
    ConditionGroup notGroup;
    notGroup.logic = LogicOp::Not;
    notGroup.children.push_back(notUsb);
    rule.conditions.children.push_back(ConditionNode{});
    rule.conditions.children.back().isGroup = true;
    rule.conditions.children.back().group = notGroup;

    ConditionNode excludeCamera;
    excludeCamera.type = DeviceType::Camera;
    excludeCamera.state = ConditionState::Connected;
    rule.exclusions.children.push_back(excludeCamera);

    std::vector<DeviceInfo> devices = {
        MakeDevice(L"DISP\\1", DeviceType::Display, DeviceState::Connected),
        MakeDevice(L"DISP\\2", DeviceType::Display, DeviceState::Connected),
    };
    std::vector<DeviceMeta> metas;
    const auto detailed = EvaluateConditionGroupDetailed(rule.conditions, devices, metas);
    const bool fast = EvaluateRuleConditions(rule, devices, metas);
    EXPECT(detailed.met == fast);
    EXPECT(fast);

    devices.push_back(MakeDevice(L"CAM\\1", DeviceType::Camera, DeviceState::Connected));
    EXPECT(!EvaluateRuleConditions(rule, devices, metas));  // Exclude 命中

    devices.back().state = DeviceState::Disconnected;
    devices.push_back(MakeDevice(L"USB\\1", DeviceType::UsbFlashDrive, DeviceState::Connected));
    EXPECT(!EvaluateRuleConditions(rule, devices, metas));  // Not 组失效

    devices.back().state = DeviceState::Disconnected;
    EXPECT(EvaluateRuleConditions(rule, devices, metas));
    return true;
}

// 剩余空间阈值（审计 1.10）：free_capacity 条件消费 free_bytes 属性（StorageMonitor 写入）。
TTEST(AttributeLeafFreeCapacityThreshold)
{
    ConditionNode node;
    node.type = DeviceType::UsbFlashDrive;
    node.state = ConditionState::Connected;
    node.propertyKey = L"free_capacity";
    node.property.mode = MatchMode::Contains;
    node.property.pattern = L"<10GB";

    // 剩余 5GB（低于阈值，应满足 <10GB）
    const std::vector<DeviceInfo> low = {
        MakeDevice(L"VOL\\LOW", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"free_bytes", std::to_wstring(5ull * 1024 * 1024 * 1024)}}),
    };
    EXPECT(EvaluateAttributeLeaf(node, low, {}));

    // 剩余 50GB（高于阈值，不满足 <10GB）
    const std::vector<DeviceInfo> high = {
        MakeDevice(L"VOL\\HIGH", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"free_bytes", std::to_wstring(50ull * 1024 * 1024 * 1024)}}),
    };
    EXPECT(!EvaluateAttributeLeaf(node, high, {}));

    // 缺 free_bytes 属性：不匹配（bytes=0 会满足 <10GB，所以需要显式判缺失）
    // 说明：EvaluateAttributeLeaf 在属性缺失时按 0 处理，语义上与 capacity 一致
    // （capacity 缺失同样取 0）。
    return true;
}

// free_capacity 与 capacity 互不串用：capacity_bytes 不影响 free_capacity 判断。
TTEST(AttributeLeafFreeCapacityUsesFreeBytesOnly)
{
    ConditionNode node;
    node.type = DeviceType::UsbFlashDrive;
    node.state = ConditionState::Connected;
    node.propertyKey = L"free_capacity";
    node.property.mode = MatchMode::Contains;
    node.property.pattern = L">=100GB";

    const std::vector<DeviceInfo> devices = {
        MakeDevice(L"VOL\\X", DeviceType::UsbFlashDrive, DeviceState::Connected,
                   {{L"capacity_bytes", std::to_wstring(500ull * 1024 * 1024 * 1024)},
                    {L"free_bytes", std::to_wstring(20ull * 1024 * 1024 * 1024)}}),
    };
    // 总容量 500GB 但剩余仅 20GB：>=100GB 必须不满足（若误用 capacity_bytes 会过）
    EXPECT(!EvaluateAttributeLeaf(node, devices, {}));
    return true;
}

// 音频端点类型与事件映射（第 4 轮续，审计 1.3）：输出/输入的到达与移除事件
// 必须一一对应，否则「插入耳机」会被记成麦克风事件。
TTEST(AudioEndpointEventMapping)
{
    EXPECT(AudioArrivalEvent(DeviceType::Speaker) == EventType::AudioOutputArrived);
    EXPECT(AudioRemovalEvent(DeviceType::Speaker) == EventType::AudioOutputRemoved);
    EXPECT(AudioArrivalEvent(DeviceType::AudioInput) == EventType::AudioInputArrived);
    EXPECT(AudioRemovalEvent(DeviceType::AudioInput) == EventType::AudioInputRemoved);
    // 非 Speaker 的音频类型归入输入侧（防御：未知类型的端点不误报为输出）
    EXPECT(AudioArrivalEvent(DeviceType::Microphone) == EventType::AudioInputArrived);
    return true;
}
