// PlugOrbit - 模型 <-> JSON 转换实现
// 本文件的字段名是 IPC v1 / 配置文件 v1 的共同契约。
#include "ModelJson.h"
#include "DryRun.h"
#include "Utils.h"
#include <algorithm>

namespace hl {
namespace modeljson {

using json::Json;

// ---------------------------------------------------------------- 枚举映射

static std::string logicOpToString(LogicOp op) {
    switch (op) {
    case LogicOp::And: return "AND";
    case LogicOp::Or: return "OR";
    case LogicOp::Not: return "NOT";
    }
    return "AND";
}
static LogicOp stringToLogicOp(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)toupper(c); });
    if (u == "OR") return LogicOp::Or;
    if (u == "NOT") return LogicOp::Not;
    return LogicOp::And;
}

static std::string conditionStateToString(ConditionState s) {
    switch (s) {
    case ConditionState::Connected: return "connected";
    case ConditionState::Disconnected: return "disconnected";
    case ConditionState::AllConnected: return "all_connected";
    case ConditionState::AnyConnected: return "any_connected";
    case ConditionState::AllDisconnected: return "all_disconnected";
    case ConditionState::Disabled: return "disabled";
    }
    return "connected";
}
static ConditionState stringToConditionState(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "disconnected") return ConditionState::Disconnected;
    if (u == "all_connected") return ConditionState::AllConnected;
    if (u == "any_connected") return ConditionState::AnyConnected;
    if (u == "all_disconnected") return ConditionState::AllDisconnected;
    if (u == "disabled") return ConditionState::Disabled;
    return ConditionState::Connected;
}

static std::string matchModeToString(MatchMode m) {
    switch (m) {
    case MatchMode::Exact: return "exact";
    case MatchMode::Wildcard: return "wildcard";
    case MatchMode::Regex: return "regex";
    case MatchMode::Contains: return "contains";
    }
    return "contains";
}
static MatchMode stringToMatchMode(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "exact") return MatchMode::Exact;
    if (u == "wildcard") return MatchMode::Wildcard;
    if (u == "regex") return MatchMode::Regex;
    return MatchMode::Contains;
}

static std::string instancePolicyToString(InstancePolicy p) {
    switch (p) {
    case InstancePolicy::Skip: return "skip";
    case InstancePolicy::Activate: return "activate";
    case InstancePolicy::NewInstance: return "new_instance";
    case InstancePolicy::SingleInstance: return "single_instance";
    case InstancePolicy::Ask: return "ask";
    }
    return "skip";
}
static InstancePolicy stringToInstancePolicy(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "activate") return InstancePolicy::Activate;
    if (u == "new_instance") return InstancePolicy::NewInstance;
    if (u == "single_instance") return InstancePolicy::SingleInstance;
    if (u == "ask") return InstancePolicy::Ask;
    return InstancePolicy::Skip;
}

static std::string disconnectActionToString(DisconnectAction a) {
    switch (a) {
    case DisconnectAction::KeepRunning: return "keep_running";
    case DisconnectAction::CloseApplication: return "close_application";
    case DisconnectAction::NoAction: return "no_action";
    case DisconnectAction::CustomAction: return "custom_action";
    }
    return "keep_running";
}

static std::string serviceActionToString(ServiceActionKind k) {
    switch (k) {
    case ServiceActionKind::Start: return "start";
    case ServiceActionKind::Stop: return "stop";
    case ServiceActionKind::None: break;
    }
    return "none";
}
static ServiceActionKind stringToServiceAction(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "start") return ServiceActionKind::Start;
    if (u == "stop") return ServiceActionKind::Stop;
    return ServiceActionKind::None;
}
static DisconnectAction stringToDisconnectAction(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "close_application") return DisconnectAction::CloseApplication;
    if (u == "no_action") return DisconnectAction::NoAction;
    if (u == "custom_action") return DisconnectAction::CustomAction;
    return DisconnectAction::KeepRunning;
}

// DeviceType / DeviceState / EventType / RuleStatus 走整数编码
// （0 = Unknown/Info/Disabled，与 Types.h 枚举默认值一致）。

Json timeToJson(const TimePoint& tp) {
    // system_clock 时间 -> Unix epoch 毫秒；1970 前的默认值（未设置）按 0 处理
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        tp.time_since_epoch()).count();
    return Json(static_cast<double>(ms < 0 ? 0 : ms));
}

// ---------------------------------------------------------------- 条件树

static Json conditionGroupToJson(const ConditionGroup& g) {
    Json obj = Json::object();
    obj["logic"] = logicOpToString(g.logic);
    Json arr = Json::array();
    for (const auto& node : g.children) {
        Json n = Json::object();
        n["enabled"] = node.enabled;
        if (node.isGroup) {
            n["group"] = conditionGroupToJson(node.group);
        } else {
            n["state"] = conditionStateToString(node.state);
            if (!node.deviceId.empty()) {
                // 形态一：设备 Id / 分组（旧版兼容）
                n["device"] = utils::WideToUtf8(node.deviceId);
                // 启动策略随条件保存（设备/设备组条件各自携带；Inherit 时省略以保持兼容）
                if (node.startupPolicy != StartupDevicePolicy::Inherit) {
                    n["startup_policy"] = static_cast<int>(node.startupPolicy);
                }
            } else {
                // 形态二：类别 + 属性匹配
                n["category"] = static_cast<int>(node.category);
                n["type"] = static_cast<int>(node.type);
                Json namePat = Json::object();
                namePat["mode"] = matchModeToString(node.name.mode);
                namePat["pattern"] = utils::WideToUtf8(node.name.pattern);
                n["name"] = namePat;
                if (!node.propertyKey.empty()) {
                    n["property_key"] = utils::WideToUtf8(node.propertyKey);
                    Json propPat = Json::object();
                    propPat["mode"] = matchModeToString(node.property.mode);
                    propPat["pattern"] = utils::WideToUtf8(node.property.pattern);
                    n["property"] = propPat;
                }
                // 设备类型专有设置：None 时省略，保持旧配置 JSON 不变
                if (node.specific != SpecificCondition::None) {
                    n["specific_kind"] = static_cast<int>(node.specific);
                    switch (node.specific) {
                    case SpecificCondition::NetworkLink:
                        n["link_connected"] = node.linkConnected != 0;
                        break;
                    case SpecificCondition::WifiSsid:
                        n["wifi_mode"] = static_cast<int>(node.wifiMode);
                        if (!node.ssid.pattern.empty()) {
                            Json ssidPat = Json::object();
                            ssidPat["mode"] = matchModeToString(node.ssid.mode);
                            ssidPat["pattern"] = utils::WideToUtf8(node.ssid.pattern);
                            n["ssid"] = ssidPat;
                        }
                        break;
                    case SpecificCondition::DeviceCount:
                        n["count_op"] = static_cast<int>(node.countOp);
                        n["count_value"] = node.countValue;
                        break;
                    default:
                        break;
                    }
                }
            }
        }
        arr.push_back(n);
    }
    obj["conditions"] = arr;
    return obj;
}

static bool jsonToConditionGroup(const Json& j, ConditionGroup& g, std::wstring& err) {
    // 用局部错误缓冲：返回值只反映本次解析是否出错，不依赖调用方传入的 err 是否为空。
    std::wstring localErr;
    g.logic = stringToLogicOp(j["logic"].asString("AND"));
    const Json& arr = j["conditions"];
    if (!arr.isArray()) { err = L"conditions must be an array"; return false; }
    for (size_t i = 0; i < arr.size(); ++i) {
        const Json& item = arr[i];
        ConditionNode node;
        // 条目级启用开关：老配置省略该字段时默认启用
        node.enabled = item["enabled"].asBool(true);
        if (item.contains("group")) {
            node.isGroup = true;
            if (!jsonToConditionGroup(item["group"], node.group, localErr)) {
                err = localErr;
                return false;
            }
        } else {
            node.isGroup = false;
            node.state = stringToConditionState(item["state"].asString("connected"));
            // 兼容两种形态：device（旧） / category+type（新）。旧配置原样解析。
            const std::string device = item["device"].asString();
            node.deviceId = utils::Utf8ToWide(device);
            // 启动策略随条件保存：缺省（旧规则）为 Inherit，越界值回退 Inherit
            const int sp = item["startup_policy"].asInt(static_cast<int>(StartupDevicePolicy::Inherit));
            node.startupPolicy = (sp >= 0 && sp <= 3)
                ? static_cast<StartupDevicePolicy>(sp) : StartupDevicePolicy::Inherit;
            node.category = static_cast<DeviceCategory>(item["category"].asInt(0));
            node.type = static_cast<DeviceType>(item["type"].asInt(0));
            if (node.deviceId.empty() && node.category == DeviceCategory::Unknown &&
                node.type == DeviceType::Unknown && localErr.empty()) {
                localErr = L"Condition missing device/category field";
            }
            if (item.contains("name") && item["name"].isObject()) {
                const Json& np = item["name"];
                node.name.mode = stringToMatchMode(np["mode"].asString("contains"));
                node.name.pattern = utils::Utf8ToWide(np["pattern"].asString());
            }
            if (item.contains("property_key")) {
                node.propertyKey = utils::Utf8ToWide(item["property_key"].asString());
                if (item.contains("property") && item["property"].isObject()) {
                    const Json& pp = item["property"];
                    node.property.mode = stringToMatchMode(pp["mode"].asString("contains"));
                    node.property.pattern = utils::Utf8ToWide(pp["pattern"].asString());
                }
            }
            // 设备类型专有设置：老配置缺省 None；越界值回退 None，避免未知枚举改变语义
            const int sk = item["specific_kind"].asInt(0);
            if (sk >= 1 && sk <= 3) {
                node.specific = static_cast<SpecificCondition>(sk);
                if (node.specific == SpecificCondition::NetworkLink) {
                    node.linkConnected = item["link_connected"].asBool(true) ? 1 : 0;
                } else if (node.specific == SpecificCondition::WifiSsid) {
                    const int wm = item["wifi_mode"].asInt(0);
                    node.wifiMode = (wm >= 0 && wm <= 3)
                        ? static_cast<WifiSsidCondition>(wm) : WifiSsidCondition::ConnectedTo;
                    if (item.contains("ssid") && item["ssid"].isObject()) {
                        const Json& sp = item["ssid"];
                        node.ssid.mode = stringToMatchMode(sp["mode"].asString("exact"));
                        node.ssid.pattern = utils::Utf8ToWide(sp["pattern"].asString());
                    }
                } else if (node.specific == SpecificCondition::DeviceCount) {
                    const int co = item["count_op"].asInt(static_cast<int>(CountCompare::GreaterThan));
                    node.countOp = (co >= 0 && co <= 4)
                        ? static_cast<CountCompare>(co) : CountCompare::GreaterThan;
                    const int cv = item["count_value"].asInt(1);
                    node.countValue = (cv >= 0 && cv <= 64) ? cv : 1;
                }
            }
        }
        g.children.push_back(node);
    }
    return localErr.empty();
}

// ---------------------------------------------------------------- 规则

Json ruleToJson(const RuleConfig& r) {
    Json rj = Json::object();
    rj["id"] = utils::WideToUtf8(r.id);
    rj["name"] = utils::WideToUtf8(r.name);
    rj["description"] = utils::WideToUtf8(r.description);
    rj["enabled"] = r.enabled;
    rj["priority"] = r.priority;
    rj["conditions"] = conditionGroupToJson(r.conditions);
    // v2：排除条件组（默认 OR）。空组也写出，显式表达「无排除」。
    rj["exclusions"] = conditionGroupToJson(r.exclusions);

    Json apps = Json::array();
    for (const auto& a : r.applications) {
        Json aj = Json::object();
        aj["id"] = utils::WideToUtf8(a.id);
        aj["enabled"] = a.enabled;
        aj["ask_user"] = a.askUser;
        aj["name"] = utils::WideToUtf8(a.name);
        aj["path"] = utils::WideToUtf8(a.path);
        aj["working_directory"] = utils::WideToUtf8(a.workingDirectory);
        aj["arguments"] = utils::WideToUtf8(a.arguments);
        aj["instance_policy"] = instancePolicyToString(a.instancePolicy);
        aj["startup_delay_ms"] = a.startupDelayMs;
        aj["minimize"] = a.minimize;
        aj["hidden"] = a.hidden;
        aj["wait_for_process"] = a.waitForProcess;
        aj["run_as_admin"] = a.runAsAdmin;
        aj["source_startup_name"] = utils::WideToUtf8(a.sourceStartupName);
        aj["source_startup_location"] = utils::WideToUtf8(a.sourceStartupLocation);
        aj["source_startup_category"] = a.sourceStartupCategoryInt;
        aj["source_startup_is_hklm"] = a.sourceStartupIsHKLM;
        // v4：停止策略归属到每个程序
        Json ad = Json::object();
        ad["action"] = disconnectActionToString(a.disconnect.action);
        ad["grace_period_ms"] = a.disconnect.gracePeriodMs;
        ad["force_terminate"] = a.disconnect.forceTerminate;
        ad["custom_application_id"] = utils::WideToUtf8(a.disconnect.customApplicationId);
        ad["custom_delay_ms"] = a.disconnect.customDelayMs;
        aj["disconnect"] = ad;
        apps.push_back(aj);
    }
    rj["applications"] = apps;

    // 服务动作（v3 新增；旧配置缺省为空数组）
    Json svcs = Json::array();
    for (const auto& s : r.services) {
        Json sj = Json::object();
        sj["name"] = utils::WideToUtf8(s.name);
        sj["enabled"] = s.enabled;
        sj["ask_user"] = s.askUser;
        sj["display_name"] = utils::WideToUtf8(s.displayName);
        sj["connect_action"] = serviceActionToString(s.connectAction);
        sj["disconnect_action"] = serviceActionToString(s.disconnectAction);
        svcs.push_back(sj);
    }
    rj["services"] = svcs;

    // v5：规则级执行策略（触发延迟 / 冷却 / 重连宽限 / 次数上限 / 时间窗）
    Json ex = Json::object();
    ex["trigger_delay_ms"] = r.execution.triggerDelayMs;
    ex["cooldown_ms"] = r.execution.cooldownMs;
    ex["reconnect_grace_ms"] = r.execution.reconnectGraceMs;
    ex["max_triggers"] = r.execution.maxTriggers;
    ex["time_window_enabled"] = r.execution.timeWindowEnabled;
    ex["time_window_start"] = utils::WideToUtf8(FormatHHMM(r.execution.startMinute));
    ex["time_window_end"] = utils::WideToUtf8(FormatHHMM(r.execution.endMinute));
    ex["time_window_days"] = r.execution.daysMask;
    rj["execution"] = ex;

    // v4：停止策略已下沉到每个程序（applications[].disconnect），规则级不再写出
    return rj;
}

bool ruleFromJson(const Json& rj, RuleConfig& r, std::wstring& err) {
    err.clear();
    r.id = utils::Utf8ToWide(rj["id"].asString());
    r.name = utils::Utf8ToWide(rj["name"].asString());
    r.description = utils::Utf8ToWide(rj["description"].asString());
    r.enabled = rj["enabled"].asBool(true);
    r.priority = rj["priority"].asInt(0);

    if (!jsonToConditionGroup(rj["conditions"], r.conditions, err)) {
        err = L"Rule " + r.name + L": invalid conditions: " + err;
        return false;
    }
    // 排除条件：v1 配置无此字段 → 空组（无排除），完全兼容
    if (rj["exclusions"].isObject()) {
        std::wstring excludeErr;
        if (!jsonToConditionGroup(rj["exclusions"], r.exclusions, excludeErr)) {
            err = L"Rule " + r.name + L": invalid exclusions: " + excludeErr;
            return false;
        }
    }

    // v5：规则级执行策略（旧配置缺省 "execution" → 全 0，行为不变）
    if (rj["execution"].isObject()) {
        const Json& ex = rj["execution"];
        auto nonneg = [](const Json& j, const char* key, int def) {
            return std::max(0, j[key].asInt(def));
        };
        r.execution.triggerDelayMs = nonneg(ex, "trigger_delay_ms", 0);
        r.execution.cooldownMs = nonneg(ex, "cooldown_ms", 0);
        r.execution.reconnectGraceMs = nonneg(ex, "reconnect_grace_ms", 0);
        r.execution.maxTriggers = nonneg(ex, "max_triggers", 0);
        r.execution.timeWindowEnabled = ex["time_window_enabled"].asBool(false);
        r.execution.startMinute = ParseHHMM(utils::Utf8ToWide(ex["time_window_start"].asString("09:00")), 9 * 60);
        r.execution.endMinute = ParseHHMM(utils::Utf8ToWide(ex["time_window_end"].asString("18:00")), 18 * 60);
        r.execution.daysMask = nonneg(ex, "time_window_days", 0x7F) & 0x7F;
    }

    // 规则级停止策略（v3 及以前）：先解析，供下方无 per-app 策略的旧程序继承迁移
    if (rj["disconnect"].isObject()) {
        const Json& d = rj["disconnect"];
        r.disconnect.action = stringToDisconnectAction(d["action"].asString("keep_running"));
        r.disconnect.gracePeriodMs = std::max(0, d["grace_period_ms"].asInt(5000));
        r.disconnect.forceTerminate = d["force_terminate"].asBool(false);
        r.disconnect.customApplicationId = utils::Utf8ToWide(d["custom_application_id"].asString());
        r.disconnect.customDelayMs = std::max(0, d["custom_delay_ms"].asInt(0));
    }

    const Json& apps = rj["applications"];
    if (apps.isArray()) {
        for (size_t k = 0; k < apps.size(); ++k) {
            const Json& aj = apps[k];
            ApplicationConfig a;
            a.id = utils::Utf8ToWide(aj["id"].asString());
            a.enabled = aj["enabled"].asBool(true);
            a.askUser = aj["ask_user"].asBool(false);
            a.name = utils::Utf8ToWide(aj["name"].asString());
            a.path = utils::Utf8ToWide(aj["path"].asString());
            a.workingDirectory = utils::Utf8ToWide(aj["working_directory"].asString());
            a.arguments = utils::Utf8ToWide(aj["arguments"].asString());
            a.instancePolicy = stringToInstancePolicy(aj["instance_policy"].asString("skip"));
            a.startupDelayMs = std::max(0, aj["startup_delay_ms"].asInt(2000));
            a.minimize = aj["minimize"].asBool(false);
            a.hidden = aj["hidden"].asBool(false);
            a.waitForProcess = aj["wait_for_process"].asBool(false);
            a.runAsAdmin = aj["run_as_admin"].asBool(false);
            a.sourceStartupName = utils::Utf8ToWide(aj["source_startup_name"].asString());
            a.sourceStartupLocation = utils::Utf8ToWide(aj["source_startup_location"].asString());
            a.sourceStartupCategoryInt = aj["source_startup_category"].asInt(-1);
            a.sourceStartupIsHKLM = aj["source_startup_is_hklm"].asBool(false);
            // v4：per-app 停止策略；旧配置程序无此字段 → 继承规则级策略（语义不变迁移）
            if (aj["disconnect"].isObject()) {
                const Json& ad = aj["disconnect"];
                a.disconnect.action = stringToDisconnectAction(ad["action"].asString("keep_running"));
                a.disconnect.gracePeriodMs = std::max(0, ad["grace_period_ms"].asInt(5000));
                a.disconnect.forceTerminate = ad["force_terminate"].asBool(false);
                a.disconnect.customApplicationId = utils::Utf8ToWide(ad["custom_application_id"].asString());
                a.disconnect.customDelayMs = std::max(0, ad["custom_delay_ms"].asInt(0));
            } else {
                a.disconnect = r.disconnect;
            }
            // 与 ConfigManager::deserialize 一致：空 path 会在下一次加载配置时被判为
            // 无效并重置为默认配置，故 IPC 写入路径同样必须拒绝（防止整份配置丢失）。
            if (a.path.empty()) {
                err = L"Rule " + r.name + L" app " + a.name + L" missing path";
                return false;
            }
            r.applications.push_back(a);
        }
    }

    // 服务动作：v3 配置新增；旧配置缺失 → 空列表，完全兼容
    const Json& svcs = rj["services"];
    if (svcs.isArray()) {
        for (size_t k = 0; k < svcs.size(); ++k) {
            const Json& sj = svcs[k];
            ServiceActionConfig s;
            s.name = utils::Utf8ToWide(sj["name"].asString());
            s.enabled = sj["enabled"].asBool(true);
            s.askUser = sj["ask_user"].asBool(false);
            s.displayName = utils::Utf8ToWide(sj["display_name"].asString());
            s.connectAction = stringToServiceAction(sj["connect_action"].asString("none"));
            s.disconnectAction = stringToServiceAction(sj["disconnect_action"].asString("none"));
            if (!s.name.empty()) r.services.push_back(s);
        }
    }

    // 规则级 disconnect 已在 applications 之前解析（供旧配置迁移继承）
    return true;
}

// ---------------------------------------------------------------- 设置

Json settingsToJson(const Settings& s) {
    Json settings = Json::object();
    settings["start_with_windows"] = s.startWithWindows;
    settings["minimize_to_tray"] = s.minimizeToTrayOnStart;
    settings["close_to_tray"] = s.minimizeToTrayOnClose;
    settings["theme"] = utils::WideToUtf8(s.theme);
    settings["enable_logging"] = s.enableLogging;
    settings["log_level"] = s.logLevel;
    settings["log_retention_days"] = s.logRetentionDays;
    settings["log_max_file_size_kb"] = s.logMaxFileSizeKb;
    settings["log_directory"] = utils::WideToUtf8(s.logDirectory);
    settings["usb_debounce_ms"] = s.usbDebounceMs;
    settings["bluetooth_debounce_ms"] = s.bluetoothDebounceMs;
    settings["display_debounce_ms"] = s.displayDebounceMs;
    settings["pnp_debounce_ms"] = s.pnpDebounceMs;
    settings["network_debounce_ms"] = s.networkDebounceMs;
    settings["state_stable_count"] = s.stateStableCount;
    settings["duplicate_suppress_ms"] = s.duplicateSuppressMs;
    return settings;
}

void settingsFromJson(const Json& s, Settings& cfg) {
    if (!s.isObject()) return;
    cfg.startWithWindows = s["start_with_windows"].asBool(false);
    cfg.minimizeToTrayOnStart = s["minimize_to_tray"].asBool(true);
    cfg.minimizeToTrayOnClose = s["close_to_tray"].asBool(true);
    cfg.theme = utils::Utf8ToWide(s["theme"].asString("system"));
    cfg.enableLogging = s["enable_logging"].asBool(true);
    cfg.logLevel = s["log_level"].asInt(2);
    cfg.logRetentionDays = s["log_retention_days"].asInt(30);
    // 缺省时保留 cfg 现有值（settings.update 增量覆盖时不被默认值冲掉）。
    // 0=不限，上限 100 MiB，避免误填天文数字导致单文件过大。
    cfg.logMaxFileSizeKb = std::max(0, std::min(102400,
        s["log_max_file_size_kb"].asInt(cfg.logMaxFileSizeKb)));
    cfg.logDirectory = utils::Utf8ToWide(s["log_directory"].asString());
    cfg.usbDebounceMs = std::max(0, s["usb_debounce_ms"].asInt(500));
    cfg.bluetoothDebounceMs = std::max(0, s["bluetooth_debounce_ms"].asInt(1500));
    cfg.displayDebounceMs = std::max(0, s["display_debounce_ms"].asInt(1500));
    cfg.pnpDebounceMs = std::max(0, s["pnp_debounce_ms"].asInt(500));
    cfg.networkDebounceMs = std::max(0, s["network_debounce_ms"].asInt(1000));
    cfg.stateStableCount = std::max(1, s["state_stable_count"].asInt(2));
    cfg.duplicateSuppressMs = std::max(0, s["duplicate_suppress_ms"].asInt(2000));
}

// ---------------------------------------------------------------- 设备

Json deviceToJson(const DeviceInfo& dev) {
    const DeviceIdentity& id = dev.identity;
    Json d = Json::object();
    d["id"] = utils::WideToUtf8(id.id);
    d["physical_id"] = utils::WideToUtf8(id.physicalId);
    d["instance_id"] = utils::WideToUtf8(id.instanceId);
    d["hardware_id"] = utils::WideToUtf8(id.hardwareId);
    d["interface_path"] = utils::WideToUtf8(id.interfacePath);
    d["friendly_name"] = utils::WideToUtf8(id.friendlyName);
    d["serial"] = utils::WideToUtf8(id.serial);
    d["vid"] = id.vid;
    d["pid"] = id.pid;
    d["type"] = static_cast<int>(id.type);
    d["description"] = utils::WideToUtf8(id.description);
    d["state"] = static_cast<int>(dev.state);
    d["ignored"] = dev.ignored;
    d["last_seen_ms"] = timeToJson(dev.lastSeen);
    d["stable_count"] = dev.stableCount;
    // v2：类别属性快照（volume_label / ssid / drive_letter / capacity_bytes 等）
    Json attrs = Json::object();
    for (const auto& kv : dev.attributes) {
        attrs[utils::WideToUtf8(kv.first)] = utils::WideToUtf8(kv.second);
    }
    d["attributes"] = attrs;
    return d;
}

// ---------------------------------------------------------------- 设备元数据

Json deviceMetaToJson(const DeviceMeta& m) {
    Json j = Json::object();
    j["device_id"] = utils::WideToUtf8(m.deviceId);
    j["alias"] = utils::WideToUtf8(m.alias);
    j["group"] = utils::WideToUtf8(m.group);
    // 启动策略已迁到规则条件（见 conditionGroupToJson）；这里不再写出该字段，
    // 旧配置里 device_meta 的 startup_policy 载入时被忽略（向下兼容）。
    return j;
}

bool deviceMetaFromJson(const Json& j, DeviceMeta& m) {
    if (!j.isObject()) return false;
    m.deviceId = utils::Utf8ToWide(j["device_id"].asString());
    m.alias = utils::Utf8ToWide(j["alias"].asString());
    m.group = utils::Utf8ToWide(j["group"].asString());
    return !m.deviceId.empty();
}

// ---------------------------------------------------------------- 试运行结果

Json conditionEvalToJson(const ConditionEval& e) {
    Json j = Json::object();
    j["met"] = e.met;
    j["is_group"] = e.isGroup;
    j["logic"] = e.isGroup ? logicOpToString(e.logic) : "";
    j["target"] = utils::WideToUtf8(e.target);
    j["state"] = conditionStateToString(e.state);
    j["detail"] = utils::WideToUtf8(e.detail);
    Json children = Json::array();
    for (const auto& child : e.children) children.push_back(conditionEvalToJson(child));
    j["children"] = children;
    return j;
}

Json rulePlanToJson(const RulePlan& p) {
    Json j = Json::object();
    j["id"] = utils::WideToUtf8(p.id);
    j["name"] = utils::WideToUtf8(p.name);
    j["enabled"] = p.enabled;
    j["matched"] = p.matched;
    j["delay_ms"] = p.delayMs;
    j["disconnect_summary"] = utils::WideToUtf8(p.disconnectSummary);
    j["execution_summary"] = utils::WideToUtf8(p.executionSummary);
    j["conditions"] = conditionEvalToJson(p.conditions);
    j["exclusions"] = conditionEvalToJson(p.exclusions);

    Json actions = Json::array();
    for (const auto& a : p.actions) {
        Json item = Json::object();
        item["app_name"] = utils::WideToUtf8(a.appName);
        item["path"] = utils::WideToUtf8(a.path);
        item["delay_ms"] = a.delayMs;
        item["action"] = static_cast<int>(a.action);
        item["action_text"] = utils::WideToUtf8(PlannedActionText(a.action));
        item["reason"] = utils::WideToUtf8(a.reason);
        actions.push_back(item);
    }
    j["actions"] = actions;

    Json svcSummary = Json::array();
    for (const auto& line : p.serviceSummary)
        svcSummary.push_back(utils::WideToUtf8(line));
    j["services"] = svcSummary;
    return j;
}

// ---------------------------------------------------------------- 日志

Json logEntryToJson(const LogEntry& e) {
    Json j = Json::object();
    j["time_ms"] = timeToJson(e.time);
    j["type"] = static_cast<int>(e.type);
    j["level"] = e.level;
    j["device"] = utils::WideToUtf8(e.device);
    j["rule"] = utils::WideToUtf8(e.rule);
    j["action"] = utils::WideToUtf8(e.action);
    j["result"] = utils::WideToUtf8(e.result);
    return j;
}

} // namespace modeljson
} // namespace hl
