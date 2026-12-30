#pragma once
// Windows 通知决策（审计 1.11）：纯逻辑，供 daemon 与单元测试共用。
//
// 三层开关：
//   1) Settings.notificationsEnabled —— 全局总开关（默认关，避免打扰）
//   2) Settings.notifyOnSuccess / notifyOnFailure —— 分项开关（运行成功 / 运行失败含部分失败）
//   3) RuleConfig.notifyOnExecution —— 单条规则自己的通知开关（默认关）
//
// 一次规则执行（启动链）的结果聚合为 RunOutcome：
//   - 全部成功 → Success
//   - 有失败、无成功 → Failure
//   - 有失败、也有成功 → PartialFailure（部分失败）
// 通知只在分层开关全部放行时发出；没有实际动作结果时不发通知。
#include "Types.h"
#include <string>

namespace hl {

enum class RunNotificationKind { None, Success, Failure, PartialFailure };

struct RunOutcome {
    int successCount = 0;
    int failureCount = 0;
    bool anySuccess() const { return successCount > 0; }
    bool anyFailure() const { return failureCount > 0; }
};

struct NotificationDecision {
    bool shouldSend = false;
    RunNotificationKind kind = RunNotificationKind::None;
};

inline NotificationDecision DecideRunNotification(const Settings& s, bool ruleNotify,
                                                   const RunOutcome& outcome) {
    if (!s.notificationsEnabled || !ruleNotify) return {};
    if (outcome.anyFailure()) {
        if (!s.notifyOnFailure) return {};
        const auto kind = outcome.anySuccess() ? RunNotificationKind::PartialFailure
                                               : RunNotificationKind::Failure;
        return {true, kind};
    }
    if (outcome.anySuccess()) {
        if (!s.notifyOnSuccess) return {};
        return {true, RunNotificationKind::Success};
    }
    return {};
}

struct NotificationText {
    std::wstring title;
    std::wstring body;
};

/// <summary>按通知类型与界面语言生成标题/正文；english=true 输出英文。</summary>
inline NotificationText BuildRunNotificationText(const std::wstring& ruleName,
                                                 RunNotificationKind kind, bool english) {
    const std::wstring name = ruleName.empty() ? (english ? L"(unnamed rule)" : L"（未命名规则）")
                                               : ruleName;
    switch (kind) {
    case RunNotificationKind::Success:
        return english
            ? NotificationText{L"PlugOrbit - Run succeeded",
                               L"Rule \"" + name + L"\" completed successfully."}
            : NotificationText{L"PlugOrbit - 运行成功",
                               L"规则「" + name + L"」已成功执行。"};
    case RunNotificationKind::Failure:
        return english
            ? NotificationText{L"PlugOrbit - Run failed",
                               L"Rule \"" + name + L"\" failed. Check the log for details."}
            : NotificationText{L"PlugOrbit - 运行失败",
                               L"规则「" + name + L"」执行失败，请查看日志。"};
    case RunNotificationKind::PartialFailure:
        return english
            ? NotificationText{L"PlugOrbit - Partial failure",
                               L"Some actions of rule \"" + name + L"\" failed. Check the log."}
            : NotificationText{L"PlugOrbit - 部分失败",
                               L"规则「" + name + L"」部分动作失败，请查看日志。"};
    default:
        return {};
    }
}

} // namespace hl
