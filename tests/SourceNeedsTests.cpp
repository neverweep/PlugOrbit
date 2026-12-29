// 第 6 轮 A：事件源采集需求（SourceNeeds）纯逻辑测试。
//
// SourceNeeds 决定了 daemon 每秒轮询时「采什么、不采什么」，是 CPU/内存优化的
// 核心开关。一旦推导逻辑出错，代价分两种：
//   漏采 → 事件源条件永不成立（功能坏掉，且不会报错，很难发现）
//   多采 → 白白付出进程快照 / 服务查询的开销（性能退化）
// 因此这里把每个分支都钉死，包括禁用规则、禁用条件、嵌套组、排除条件。
//
// 注意：每个 TTEST 必须以 return true; 结尾 —— TTEST 展开成 `static bool f() {...}`，
// 缺 return 时返回值未定义，Release(-O2) 下会被判为失败（断言却全过，极难定位）。
#include "TestCommon.h"
#include "SourceNeeds.h"
#include "Types.h"
#include <string>

using namespace hl;

namespace {

// 构造一个事件源叶子节点。
ConditionNode makeSourceNode(EventSourceType type) {
    ConditionNode n;
    n.source.type = type;
    return n;
}

// 构造一个设备条件叶子（不是事件源形态）。
ConditionNode makeDeviceNode() {
    ConditionNode n;
    n.deviceId = L"usb\\vid_1234";
    return n;
}

// 构造规则：conditions 放 includes，exclusions 放 excludes。
RuleConfig makeRule(ConditionGroup incl, ConditionGroup excl, bool enabled = true) {
    RuleConfig r;
    r.id = L"r";
    r.name = L"rule";
    r.enabled = enabled;
    r.conditions = std::move(incl);
    r.exclusions = std::move(excl);
    return r;
}

ConditionGroup groupOf(std::vector<ConditionNode> children) {
    ConditionGroup g;
    g.children = std::move(children);
    return g;
}

// 构造一个带服务名的服务事件源叶子。
ConditionNode makeServiceNode(const wchar_t* serviceName) {
    auto n = makeSourceNode(EventSourceType::Service);
    n.source.serviceName = serviceName;
    return n;
}

} // namespace

// ---------------------------------------------------------------- 基础

TTEST(needs_empty_config_needs_nothing) {
    Config cfg;
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.empty());
    EXPECT(!needs.processes);
    EXPECT(!needs.windows);
    EXPECT(!needs.power);
    EXPECT(!needs.session);
    EXPECT(!needs.schedule);
    EXPECT(!needs.services);
    EXPECT(needs.serviceNames.empty());
    return true;
}

TTEST(needs_device_only_rule_needs_no_collection) {
    // 只有设备条件 → 不需要任何事件源采集（按需采集最常见的收益场景）
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeDeviceNode()}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.empty());
    return true;
}

TTEST(needs_source_none_type_is_ignored) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::None)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.empty());
    return true;
}

// ---------------------------------------------------------------- 各事件源类型

TTEST(needs_process_source_sets_processes) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Process)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.processes);
    EXPECT(!needs.windows);
    EXPECT(!needs.power);
    EXPECT(!needs.session);
    EXPECT(!needs.schedule);
    EXPECT(!needs.services);
    EXPECT(!needs.empty());
    return true;
}

TTEST(needs_window_source_sets_windows) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Window)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.windows);
    EXPECT(!needs.processes);
    EXPECT(!needs.power);
    EXPECT(!needs.session);
    EXPECT(!needs.schedule);
    EXPECT(!needs.services);
    return true;
}

TTEST(needs_power_source_sets_power) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Power)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.power);
    EXPECT(!needs.session);
    EXPECT(!needs.processes);
    EXPECT(!needs.windows);
    return true;
}

TTEST(needs_session_source_sets_session) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Session)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.session);
    EXPECT(!needs.power);
    EXPECT(!needs.processes);
    EXPECT(!needs.windows);
    return true;
}

TTEST(needs_schedule_source_sets_schedule) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Schedule)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.schedule);
    EXPECT(!needs.processes);
    EXPECT(!needs.windows);
    return true;
}

TTEST(needs_service_source_sets_services) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Service)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.services);
    EXPECT(!needs.processes);
    return true;
}

// ---------------------------------------------------------------- 禁用语义

TTEST(needs_disabled_rule_is_ignored) {
    // 禁用规则不参与求值 → 其事件源条件不需要采集
    Config cfg;
    cfg.rules.push_back(
        makeRule(groupOf({makeSourceNode(EventSourceType::Process)}), groupOf({}), /*enabled=*/false));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(!needs.processes);
    EXPECT(needs.empty());
    return true;
}

TTEST(needs_disabled_condition_node_is_ignored) {
    // 条目级 enabled=false 的条件不参与求值
    auto node = makeSourceNode(EventSourceType::Process);
    node.enabled = false;
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({node}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(!needs.processes);
    EXPECT(needs.empty());
    return true;
}

TTEST(needs_disabled_rule_does_not_hide_enabled_rule) {
    // 一条禁用 + 一条启用 → 启用的那条仍然要采集
    auto node = makeSourceNode(EventSourceType::Window);
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({node}), groupOf({}), /*enabled=*/false));
    cfg.rules.push_back(makeRule(groupOf({makeSourceNode(EventSourceType::Window)}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.windows);
    return true;
}

// ---------------------------------------------------------------- 嵌套与排除

TTEST(needs_nested_group_is_recursed) {
    // 事件源叶子埋在两层嵌套组里，也要被发现
    ConditionNode inner = makeSourceNode(EventSourceType::Process);
    ConditionNode mid;
    mid.isGroup = true;
    mid.group = groupOf({inner});
    ConditionNode outer;
    outer.isGroup = true;
    outer.group = groupOf({mid});

    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({outer}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.processes);
    return true;
}

TTEST(needs_nested_group_disabled_node_skipped) {
    // 嵌套组里的禁用叶子同样不计入
    auto inner = makeSourceNode(EventSourceType::Process);
    inner.enabled = false;
    ConditionNode mid;
    mid.isGroup = true;
    mid.group = groupOf({inner});

    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({mid}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(!needs.processes);
    EXPECT(needs.empty());
    return true;
}

TTEST(needs_exclusions_are_counted) {
    // 排除条件同样参与求值 → 排除里若有事件源，也必须采集
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeDeviceNode()}), groupOf({makeSourceNode(EventSourceType::Process)})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.processes);
    return true;
}

TTEST(needs_exclusions_disabled_node_skipped) {
    auto node = makeSourceNode(EventSourceType::Process);
    node.enabled = false;
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeDeviceNode()}), groupOf({node})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(!needs.processes);
    EXPECT(needs.empty());
    return true;
}

// ---------------------------------------------------------------- 服务名

TTEST(needs_service_names_lowercased_and_deduped) {
    Config cfg;
    cfg.rules.push_back(makeRule(
        groupOf({makeServiceNode(L"W32Time"), makeServiceNode(L"w32time"), makeServiceNode(L"Spooler")}),
        groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.services);
    EXPECT(needs.serviceNames.size() == 2);
    EXPECT(needs.serviceNames[0] == L"w32time");
    EXPECT(needs.serviceNames[1] == L"spooler");
    return true;
}

TTEST(needs_service_names_from_multiple_rules_merge) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeServiceNode(L"AudioSrv")}), groupOf({})));
    cfg.rules.push_back(
        makeRule(groupOf({makeServiceNode(L"audiosrv"), makeServiceNode(L"LanmanServer")}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.serviceNames.size() == 2);
    EXPECT(needs.serviceNames[0] == L"audiosrv");
    EXPECT(needs.serviceNames[1] == L"lanmanserver");
    return true;
}

TTEST(needs_service_name_empty_not_recorded) {
    Config cfg;
    cfg.rules.push_back(makeRule(groupOf({makeServiceNode(L"")}), groupOf({})));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(needs.services);          // 仍然是服务类条件
    EXPECT(needs.serviceNames.empty());
    return true;
}

TTEST(needs_service_name_from_disabled_rule_excluded) {
    Config cfg;
    cfg.rules.push_back(
        makeRule(groupOf({makeServiceNode(L"w32time")}), groupOf({}), /*enabled=*/false));
    const auto needs = ComputeSourceNeeds(cfg);
    EXPECT(!needs.services);
    EXPECT(needs.serviceNames.empty());
    return true;
}
