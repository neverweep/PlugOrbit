#pragma once
// 条件求值的"可解释"版本，以及设备状态读取器的统一构造处。
//
// 规则引擎与试运行共用同一套求值语义：
//   1. 叶子 target 可以是设备 Id，也可以是 "group:分组名"（由 DeviceMeta 定义）；
//   2. 分组条件按组内设备聚合，空组一律判为不成立，避免 AllDisconnected 误触发；
//   3. ignored 设备不参与任何判定；
//   4. 新版属性匹配叶子（category/type 非 Unknown）：在设备快照中扫描
//      「类别一致 + 名称/属性模式命中 + 状态满足」的任意设备即成立，
//      逻辑卷（Volume）与物理盘享有同一二级分类，卷标条件在卷实体上命中；
//   5. 规则整体语义：Include 组满足 且 Exclude 组（默认 OR）不满足才触发。
//
// 本文件只依赖 Types.h 与标准库，便于单元测试脱离 daemon 运行。
#include "Types.h"
#include <functional>

namespace hl {

/// <summary>设备状态读取器：target 为设备 Id 或 "group:分组名"。</summary>
using DeviceStateGetter = std::function<bool(const std::wstring&, ConditionState)>;

/// <summary>
/// 由设备快照与元数据构造读取器。分组聚合规则：
///   Connected / AnyConnected：组内任一已连接；
///   AllConnected：组内全部已连接；
///   Disconnected：组内任一未连接；
///   AllDisconnected：组内全部未连接。
/// 空组与不存在的设备均返回 false（"未知"不等于"满足"）。
/// </summary>
DeviceStateGetter MakeDeviceStateGetter(const std::vector<DeviceInfo>& devices,
                                        const std::vector<DeviceMeta>& metas);

/// <summary>带逐节点解释的条件求值（旧签名：仅支持设备 Id / 分组叶子）。</summary>
ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const DeviceStateGetter& get);

/// <summary>
/// 带逐节点解释的条件求值（设备快照版，主 API）：
/// 完整支持属性匹配叶子与设备 Id/分组叶子。
/// </summary>
ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const std::vector<DeviceInfo>& devices,
                                             const std::vector<DeviceMeta>& metas);

/// <summary>
/// 属性匹配叶子求值：在设备快照中扫描满足类别/名称/属性/状态条件的设备。
/// 供 DeviceStateGetter 之外的属性叶子使用；detail 输出命中情况。
/// </summary>
bool EvaluateAttributeLeaf(const ConditionNode& node,
                           const std::vector<DeviceInfo>& devices,
                           const std::vector<DeviceMeta>& metas,
                           std::wstring* detail = nullptr);

/// <summary>
/// 条件叶子是否为属性匹配形态（category 或 type 非 Unknown 即是）。
/// deviceId 形态的旧条件（含 group: 前缀）返回 false。
/// </summary>
bool IsAttributeLeaf(const ConditionNode& node);

// 事件源叶子判定（v3）：source.type != None 即为事件源条件；
// 与设备 Id / 属性匹配形态互斥（deviceId 为空、category/type 为 Unknown）。
bool IsSourceLeaf(const ConditionNode& node);

/// <summary>target 是否为分组条件（"group:" 前缀）。</summary>
bool IsGroupTarget(const std::wstring& target);

/// <summary>从 "group:名称" 提取名称；非分组返回空串。</summary>
std::wstring GroupNameOf(const std::wstring& target);

/// <summary>
/// 整条规则的判定：include 组满足且 exclude 组不满足。
/// 空 exclude 组恒视为「无排除」。供 RuleEngine 与试运行共用。
/// src 为事件源上下文（进程/窗口/时间，v3 新增）；缺省为空上下文时，
/// 事件源叶子按「未满足」处理，只影响包含事件源条件的规则。
/// </summary>
bool EvaluateRuleConditions(const RuleConfig& rule,
                            const std::vector<DeviceInfo>& devices,
                            const std::vector<DeviceMeta>& metas,
                            const SourceContext& src = SourceContext{});

/// <summary>
/// 事件源条件叶子求值（进程 / 窗口 / 定时），供详细求值与热路径共用。
/// detail 非空时输出可读解释。
/// </summary>
bool EvaluateSourceLeaf(const ConditionNode& node, const SourceContext& src,
                        std::wstring* detail = nullptr);

/// <summary>
/// 带事件源上下文的详细求值（试运行/诊断展示事件源条件求解过程）。
/// </summary>
ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const std::vector<DeviceInfo>& devices,
                                             const std::vector<DeviceMeta>& metas,
                                             const SourceContext& src);

} // namespace hl
