#include "TestCommon.h"
#include "RuleStateMachine.h"
#include <map>
#include <string>

using namespace hl;

void registerConditionTests();

static bool eval(const ConditionGroup& g, const std::map<std::wstring, bool>& states) {
    auto get = [&](const std::wstring& id, ConditionState s) -> bool {
        auto it = states.find(id);
        bool connected = (it != states.end() && it->second);
        switch (s) {
        case ConditionState::Connected: return connected;
        case ConditionState::Disconnected: return !connected;
        case ConditionState::AllConnected: return connected;
        case ConditionState::AnyConnected: return connected;
        case ConditionState::AllDisconnected: return !connected;
        }
        return false;
    };
    return evaluateConditionGroup(g, get);
}

static ConditionNode leaf(const std::wstring& id, ConditionState s = ConditionState::Connected) {
    ConditionNode n;
    n.isGroup = false;
    n.deviceId = id;
    n.state = s;
    return n;
}

TTEST(cond_single_connected) {
    ConditionGroup g;
    g.logic = LogicOp::And;
    g.children.push_back(leaf(L"capture"));
    EXPECT(eval(g, {{L"capture", true}}));
    EXPECT(!eval(g, {{L"capture", false}}));
    return true;
}

TTEST(cond_and) {
    ConditionGroup g;
    g.logic = LogicOp::And;
    g.children.push_back(leaf(L"capture"));
    g.children.push_back(leaf(L"monitor"));
    EXPECT(eval(g, {{L"capture", true}, {L"monitor", true}}));
    EXPECT(!eval(g, {{L"capture", true}, {L"monitor", false}}));
    return true;
}

TTEST(cond_or) {
    ConditionGroup g;
    g.logic = LogicOp::Or;
    g.children.push_back(leaf(L"deck"));
    g.children.push_back(leaf(L"controller"));
    EXPECT(eval(g, {{L"deck", false}, {L"controller", true}}));
    EXPECT(!eval(g, {{L"deck", false}, {L"controller", false}}));
    return true;
}

TTEST(cond_not) {
    ConditionGroup g;
    g.logic = LogicOp::Not;
    g.children.push_back(leaf(L"laptop_monitor"));
    EXPECT(eval(g, {{L"laptop_monitor", false}}));
    EXPECT(!eval(g, {{L"laptop_monitor", true}}));
    return true;
}

TTEST(cond_nested_group) {
    // (capture AND monitor) OR deck
    ConditionGroup inner;
    inner.logic = LogicOp::And;
    inner.children.push_back(leaf(L"capture"));
    inner.children.push_back(leaf(L"monitor"));

    ConditionGroup outer;
    outer.logic = LogicOp::Or;
    ConditionNode g1;
    g1.isGroup = true;
    g1.group = inner;
    outer.children.push_back(g1);
    outer.children.push_back(leaf(L"deck"));

    EXPECT(eval(outer, {{L"capture", true}, {L"monitor", true}, {L"deck", false}}));
    EXPECT(eval(outer, {{L"capture", false}, {L"monitor", true}, {L"deck", true}}));
    EXPECT(!eval(outer, {{L"capture", false}, {L"monitor", true}, {L"deck", false}}));
    return true;
}

TTEST(cond_empty_is_false) {
    ConditionGroup g;
    EXPECT(!eval(g, {}));
    return true;
}

TTEST(cond_disabled_leaf_skipped) {
    ConditionGroup g;
    g.logic = LogicOp::And;
    auto off = leaf(L"missing");
    off.enabled = false;
    g.children.push_back(off);
    g.children.push_back(leaf(L"capture"));
    EXPECT(eval(g, {{L"capture", true}}));
    EXPECT(!eval(g, {{L"capture", false}}));
    return true;
}

TTEST(cond_all_disabled_never_met) {
    // AND 对空集为 true，因此「全部禁用」必须显式返回 false
    ConditionGroup g;
    g.logic = LogicOp::And;
    auto off = leaf(L"capture");
    off.enabled = false;
    g.children.push_back(off);
    EXPECT(!eval(g, {{L"capture", true}}));

    g.logic = LogicOp::Or;
    EXPECT(!eval(g, {{L"capture", true}}));
    return true;
}

void registerConditionTests() {}
