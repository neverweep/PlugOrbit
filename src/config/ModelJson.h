#pragma once
// PlugOrbit - 模型 <-> JSON 转换（单一来源）
// ConfigManager（配置文件持久化）与 daemon IPC 数据面（IpcDataHandlers.cpp）
// 共用本模块的字段映射，保证配置文件 JSON 与 IPC JSON 永不漂移。
// 字段命名即协议 v1 契约（见 docs/IPC_PROTOCOL.md），修改须同步 C# 侧 Models.cs。
#include "Types.h"
#include "Json.h"
#include <string>

namespace hl {
namespace modeljson {

// ---- 规则（含条件树 / 程序列表 / 断开策略 / 动作链） ----
json::Json ruleToJson(const RuleConfig& r);
bool ruleFromJson(const json::Json& rj, RuleConfig& r, std::wstring& err);

// ---- 场景 / 模式（v3 新增；互斥启用一组规则） ----
json::Json sceneToJson(const SceneConfig& s);
bool sceneFromJson(const json::Json& sj, SceneConfig& s, std::wstring& err);

// ---- 设置（容错读取：缺失字段用默认值，与配置文件向前兼容语义一致） ----
json::Json settingsToJson(const Settings& s);
void settingsFromJson(const json::Json& s, Settings& out);

// ---- 设备快照（IPC 专用：配置文件不持久化设备状态） ----
json::Json deviceToJson(const DeviceInfo& d);

// ---- 设备元数据（别名/分组，持久化在配置中，IPC 可读写） ----
json::Json deviceMetaToJson(const DeviceMeta& m);
bool deviceMetaFromJson(const json::Json& j, DeviceMeta& m);

// ---- 试运行结果（IPC 专用，不落盘） ----
json::Json conditionEvalToJson(const ConditionEval& e);
json::Json rulePlanToJson(const RulePlan& p);

// ---- 日志条目（IPC 专用） ----
json::Json logEntryToJson(const LogEntry& e);

// ---- Unix epoch 毫秒（0 表示未设置的时间点），供诊断/状态字段共用 ----
json::Json timeToJson(const TimePoint& tp);

} // namespace modeljson
} // namespace hl
