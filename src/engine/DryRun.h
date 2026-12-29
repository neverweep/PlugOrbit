#pragma once
// 规则试运行（dry-run）：只读求值，绝不启动/关闭程序。
// 输出逐条件解释、每个程序的计划动作与最大延迟，供 UI 展示"如果触发会发生什么"。
#include "Types.h"
#include <vector>

namespace hl {

/// <summary>对配置中的全部规则生成试运行报告。</summary>
std::vector<RulePlan> BuildDryRun(const Config& cfg, const DryRunContext& ctx);

/// <summary>
/// 对给定规则生成试运行报告（规则编辑器试运行未保存草稿时使用）。
/// metas 独立传入，因为草稿规则可能不属于当前配置。
/// </summary>
std::vector<RulePlan> BuildDryRunForRules(const std::vector<RuleConfig>& rules,
                                          const DryRunContext& ctx,
                                          const std::vector<DeviceMeta>& metas);

/// <summary>计划动作转中文（UI 与日志共用）。</summary>
std::wstring PlannedActionText(PlannedAction action);

/// <summary>
/// 单个动作步骤的一行可读描述（试运行预览与日志共用）。
/// 例如 "Start service w32time (wait until running, timeout 15000 ms)"。
/// </summary>
std::wstring ActionStepLine(const ActionStep& s, const RuleConfig& rule);

} // namespace hl
