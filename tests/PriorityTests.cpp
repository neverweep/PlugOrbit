// 规则优先级（priority）语义单测：同一轮同时命中的规则按「数值越小越先执行」排序。
// 排序语义由 RulePriorityLess 承载；引擎 evaluateFiltered 用 stable_sort 应用。
#include "TestCommon.h"
#include "Types.h"
#include <algorithm>
#include <vector>

using namespace hl;

static RuleConfig MakeRule(const std::wstring& id, int priority) {
    RuleConfig r;
    r.id = id;
    r.name = id;
    r.priority = priority;
    return r;
}

// 基本语义：数值越小越靠前（升序）。
TTEST(priority_ascending_order) {
    std::vector<RuleConfig> rules = {
        MakeRule(L"low", 10), MakeRule(L"high", 1), MakeRule(L"mid", 5)};
    std::stable_sort(rules.begin(), rules.end(),
        [](const RuleConfig& a, const RuleConfig& b) { return RulePriorityLess(a, b); });
    EXPECT(rules[0].id == L"high");
    EXPECT(rules[1].id == L"mid");
    EXPECT(rules[2].id == L"low");
    return true;
}

// 负数优先级先于 0 与正数（允许负值）。
TTEST(priority_negative_first) {
    std::vector<RuleConfig> rules = {
        MakeRule(L"zero", 0), MakeRule(L"neg", -3), MakeRule(L"pos", 1)};
    std::stable_sort(rules.begin(), rules.end(),
        [](const RuleConfig& a, const RuleConfig& b) { return RulePriorityLess(a, b); });
    EXPECT(rules[0].id == L"neg");
    EXPECT(rules[1].id == L"zero");
    EXPECT(rules[2].id == L"pos");
    return true;
}

// 相同优先级保持收集顺序（stable_sort 不打乱既有相对行为）。
TTEST(priority_stable_for_equal_values) {
    std::vector<RuleConfig> rules = {
        MakeRule(L"a", 3), MakeRule(L"b", 1), MakeRule(L"c", 3), MakeRule(L"d", 1)};
    std::stable_sort(rules.begin(), rules.end(),
        [](const RuleConfig& a, const RuleConfig& b) { return RulePriorityLess(a, b); });
    // priority=1 的 b,d 保持原相对顺序；priority=3 的 a,c 保持原相对顺序
    EXPECT(rules[0].id == L"b");
    EXPECT(rules[1].id == L"d");
    EXPECT(rules[2].id == L"a");
    EXPECT(rules[3].id == L"c");
    return true;
}

// 全同优先级：顺序不变（不产生抖动）。
TTEST(priority_all_equal_noop) {
    std::vector<RuleConfig> rules = {
        MakeRule(L"x", 0), MakeRule(L"y", 0), MakeRule(L"z", 0)};
    const auto before = rules;
    std::stable_sort(rules.begin(), rules.end(),
        [](const RuleConfig& a, const RuleConfig& b) { return RulePriorityLess(a, b); });
    EXPECT(rules[0].id == before[0].id);
    EXPECT(rules[1].id == before[1].id);
    EXPECT(rules[2].id == before[2].id);
    return true;
}

// 比较函数严格弱序自检：a<b 为真时 b<a 必为假；相等时两边均为假。
TTEST(priority_strict_weak_ordering) {
    const RuleConfig a = MakeRule(L"a", 1);
    const RuleConfig b = MakeRule(L"b", 2);
    const RuleConfig c = MakeRule(L"c", 1);
    EXPECT(RulePriorityLess(a, b));
    EXPECT(!RulePriorityLess(b, a));
    EXPECT(!RulePriorityLess(a, c));   // 相等：双向皆假
    EXPECT(!RulePriorityLess(c, a));
    EXPECT(!RulePriorityLess(a, a));
    return true;
}

// 默认值：未设置 priority 的规则 priority=0，视为最高优先级之一（与显式 0 等价）。
TTEST(priority_default_zero) {
    RuleConfig r;
    EXPECT(r.priority == 0);
    const RuleConfig explicitZero = MakeRule(L"z", 0);
    EXPECT(!RulePriorityLess(r, explicitZero));
    EXPECT(!RulePriorityLess(explicitZero, r));
    return true;
}

void registerPriorityTests() {}
