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
    case MatchMode::NotContains: return "not_contains";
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
    if (u == "not_contains" || u == "not-contains") return MatchMode::NotContains;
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

// ---- v3 新增枚举映射：事件源 / 动作步骤 ----
static std::string eventSourceToString(EventSourceType t) {
    switch (t) {
    case EventSourceType::Process: return "process";
    case EventSourceType::Window: return "window";
    case EventSourceType::Schedule: return "schedule";
    case EventSourceType::Power: return "power";
    case EventSourceType::Session: return "session";
    case EventSourceType::Service: return "service";
    case EventSourceType::None: break;
    }
    return "none";
}
static EventSourceType stringToEventSource(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "process") return EventSourceType::Process;
    if (u == "window") return EventSourceType::Window;
    if (u == "schedule") return EventSourceType::Schedule;
    if (u == "power") return EventSourceType::Power;
    if (u == "session") return EventSourceType::Session;
    if (u == "service") return EventSourceType::Service;
    return EventSourceType::None;
}
static std::string processEventToString(ProcessEventKind k) {
    return k == ProcessEventKind::NotRunning ? "not_running" : "running";
}
static ProcessEventKind stringToProcessEvent(const std::string& s) {
    return utils::Utf8ToWide(s) == L"not_running" ? ProcessEventKind::NotRunning : ProcessEventKind::Running;
}
static std::string windowEventToString(WindowEventKind k) {
    (void)k;
    return "foreground";
}
static WindowEventKind stringToWindowEvent(const std::string&) {
    return WindowEventKind::Foreground;
}
static std::string powerCondToString(PowerConditionType c) {
    switch (c) {
    case PowerConditionType::OnAcPower: return "on_ac_power";
    case PowerConditionType::OnBattery: return "on_battery";
    case PowerConditionType::BatteryBelow: return "battery_below";
    case PowerConditionType::Charging: return "charging";
    }
    return "on_ac_power";
}
static PowerConditionType stringToPowerCond(const std::string& s) {
    if (s == "on_battery") return PowerConditionType::OnBattery;
    if (s == "battery_below") return PowerConditionType::BatteryBelow;
    if (s == "charging") return PowerConditionType::Charging;
    return PowerConditionType::OnAcPower;
}
static std::string sessionCondToString(SessionConditionType c) {
    switch (c) {
    case SessionConditionType::Locked: return "locked";
    case SessionConditionType::Unlocked: return "unlocked";
    case SessionConditionType::LoggedOn: return "logged_on";
    case SessionConditionType::LoggedOff: return "logged_off";
    }
    return "locked";
}
static SessionConditionType stringToSessionCond(const std::string& s) {
    if (s == "unlocked") return SessionConditionType::Unlocked;
    if (s == "logged_on") return SessionConditionType::LoggedOn;
    if (s == "logged_off") return SessionConditionType::LoggedOff;
    return SessionConditionType::Locked;
}
static std::string serviceCondToString(ServiceConditionType c) {
    return c == ServiceConditionType::Stopped ? "stopped" : "running";
}
static ServiceConditionType stringToServiceCond(const std::string& s) {
    return s == "stopped" ? ServiceConditionType::Stopped : ServiceConditionType::Running;
}
static std::string actionStepToString(ActionStepKind k) {
    switch (k) {
    case ActionStepKind::Wait: return "wait";
    case ActionStepKind::RunApplication: return "run_application";
    case ActionStepKind::RunService: return "run_service";
    case ActionStepKind::TriggerRule: return "trigger_rule";
    case ActionStepKind::RunCommand: return "run_command";
    case ActionStepKind::SetDefaultAudio: return "set_default_audio";
    case ActionStepKind::SetAudioVolume: return "set_audio_volume";
    case ActionStepKind::SetServiceStartType: return "set_service_start_type";
    case ActionStepKind::FileOperation: return "file_operation";
    case ActionStepKind::KillApplication: return "kill_application";
    }
    return "wait";
}
static ActionStepKind stringToActionStep(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "run_application") return ActionStepKind::RunApplication;
    if (u == "run_service") return ActionStepKind::RunService;
    if (u == "trigger_rule") return ActionStepKind::TriggerRule;
    if (u == "run_command") return ActionStepKind::RunCommand;
    if (u == "set_default_audio") return ActionStepKind::SetDefaultAudio;
    if (u == "set_audio_volume") return ActionStepKind::SetAudioVolume;
    if (u == "set_service_start_type") return ActionStepKind::SetServiceStartType;
    if (u == "file_operation") return ActionStepKind::FileOperation;
    if (u == "kill_application") return ActionStepKind::KillApplication;
    return ActionStepKind::Wait;
}

// 事件源条件 -> JSON。空/默认参数按类型省略，保持 JSON 精简且向前兼容。
static Json eventSourceToJson(const EventSourceCondition& src) {
    Json j = Json::object();
    j["type"] = eventSourceToString(src.type);
    switch (src.type) {
    case EventSourceType::Process: {
        Json p = Json::object();
        p["mode"] = matchModeToString(src.process.mode);
        p["pattern"] = utils::WideToUtf8(src.process.pattern);
        j["process"] = p;
        j["process_event"] = processEventToString(src.processEvent);
        break;
    }
    case EventSourceType::Window: {
        if (!src.windowTitle.pattern.empty()) {
            Json t = Json::object();
            t["mode"] = matchModeToString(src.windowTitle.mode);
            t["pattern"] = utils::WideToUtf8(src.windowTitle.pattern);
            j["window_title"] = t;
        }
        if (!src.windowClass.pattern.empty()) {
            Json c = Json::object();
            c["mode"] = matchModeToString(src.windowClass.mode);
            c["pattern"] = utils::WideToUtf8(src.windowClass.pattern);
            j["window_class"] = c;
        }
        j["window_event"] = windowEventToString(src.windowEvent);
        break;
    }
    case EventSourceType::Schedule: {
        j["schedule_minute"] = src.scheduleMinute;
        j["schedule_days_mask"] = src.scheduleDaysMask;
        break;
    }
    case EventSourceType::Power: {
        j["power_condition"] = powerCondToString(src.powerCond);
        j["battery_percent"] = std::max(0, std::min(100, src.batteryPercent));
        break;
    }
    case EventSourceType::Session: {
        j["session_condition"] = sessionCondToString(src.sessionCond);
        break;
    }
    case EventSourceType::Service: {
        j["service_name"] = utils::WideToUtf8(src.serviceName);
        j["service_condition"] = serviceCondToString(src.serviceCond);
        break;
    }
    default:
        break;
    }
    return j;
}

static void jsonToEventSource(const Json& j, EventSourceCondition& src) {
    if (!j.isObject()) return;
    src.type = stringToEventSource(j["type"].asString("none"));
    if (src.type == EventSourceType::Process) {
        if (j.contains("process") && j["process"].isObject()) {
            const Json& p = j["process"];
            src.process.mode = stringToMatchMode(p["mode"].asString("contains"));
            src.process.pattern = utils::Utf8ToWide(p["pattern"].asString());
        }
        src.processEvent = stringToProcessEvent(j["process_event"].asString("running"));
    } else if (src.type == EventSourceType::Window) {
        if (j.contains("window_title") && j["window_title"].isObject()) {
            const Json& t = j["window_title"];
            src.windowTitle.mode = stringToMatchMode(t["mode"].asString("contains"));
            src.windowTitle.pattern = utils::Utf8ToWide(t["pattern"].asString());
        }
        if (j.contains("window_class") && j["window_class"].isObject()) {
            const Json& c = j["window_class"];
            src.windowClass.mode = stringToMatchMode(c["mode"].asString("contains"));
            src.windowClass.pattern = utils::Utf8ToWide(c["pattern"].asString());
        }
        src.windowEvent = stringToWindowEvent(j["window_event"].asString("foreground"));
    } else if (src.type == EventSourceType::Schedule) {
        const int m = j["schedule_minute"].asInt(8 * 60);
        src.scheduleMinute = (m >= 0 && m < 24 * 60) ? m : 8 * 60;
        src.scheduleDaysMask = j["schedule_days_mask"].asInt(0x7F) & 0x7F;
    } else if (src.type == EventSourceType::Power) {
        src.powerCond = stringToPowerCond(j["power_condition"].asString("on_ac_power"));
        src.batteryPercent = std::max(0, std::min(100, j["battery_percent"].asInt(20)));
    } else if (src.type == EventSourceType::Session) {
        src.sessionCond = stringToSessionCond(j["session_condition"].asString("locked"));
    } else if (src.type == EventSourceType::Service) {
        src.serviceName = utils::Utf8ToWide(j["service_name"].asString(""));
        src.serviceCond = stringToServiceCond(j["service_condition"].asString("running"));
    }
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
        } else if (node.source.type != EventSourceType::None) {
            // 形态三：事件源条件（进程 / 窗口 / 定时）。不写 state / category / device。
            n["source"] = eventSourceToJson(node.source);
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
        } else if (item.contains("source") && item["source"].isObject()) {
            // 形态三：事件源条件（进程/窗口/定时）；与设备形态互斥，不校验 device/category
            node.isGroup = false;
            jsonToEventSource(item["source"], node.source);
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

// ---------------------------------------------------------------- 统一执行链载荷序列化

static Json applicationToJson(const ApplicationConfig& a) {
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
    Json ad = Json::object();
    ad["action"] = disconnectActionToString(a.disconnect.action);
    ad["grace_period_ms"] = a.disconnect.gracePeriodMs;
    ad["force_terminate"] = a.disconnect.forceTerminate;
    ad["custom_application_id"] = utils::WideToUtf8(a.disconnect.customApplicationId);
    ad["custom_delay_ms"] = a.disconnect.customDelayMs;
    aj["disconnect"] = ad;
    return aj;
}

static bool applicationFromJson(const Json& aj, ApplicationConfig& a, std::wstring& err) {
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
    if (aj["disconnect"].isObject()) {
        const Json& ad = aj["disconnect"];
        a.disconnect.action = stringToDisconnectAction(ad["action"].asString("keep_running"));
        a.disconnect.gracePeriodMs = std::max(0, ad["grace_period_ms"].asInt(5000));
        a.disconnect.forceTerminate = ad["force_terminate"].asBool(false);
        a.disconnect.customApplicationId = utils::Utf8ToWide(ad["custom_application_id"].asString());
        a.disconnect.customDelayMs = std::max(0, ad["custom_delay_ms"].asInt(0));
    }
    if (a.path.empty()) {
        err = L"app " + a.name + L" missing path";
        return false;
    }
    return true;
}

static Json serviceToJson(const ServiceActionConfig& s) {
    Json sj = Json::object();
    sj["name"] = utils::WideToUtf8(s.name);
    sj["enabled"] = s.enabled;
    sj["ask_user"] = s.askUser;
    sj["display_name"] = utils::WideToUtf8(s.displayName);
    sj["connect_action"] = serviceActionToString(s.connectAction);
    sj["disconnect_action"] = serviceActionToString(s.disconnectAction);
    return sj;
}

static ServiceActionConfig serviceFromJson(const Json& sj) {
    ServiceActionConfig s;
    s.name = utils::Utf8ToWide(sj["name"].asString());
    s.enabled = sj["enabled"].asBool(true);
    s.askUser = sj["ask_user"].asBool(false);
    s.displayName = utils::Utf8ToWide(sj["display_name"].asString());
    s.connectAction = stringToServiceAction(sj["connect_action"].asString("none"));
    s.disconnectAction = stringToServiceAction(sj["disconnect_action"].asString("none"));
    return s;
}

static Json actionToJson(const ActionStep& step) {
    Json sj = Json::object();
    sj["kind"] = actionStepToString(step.kind);
    sj["enabled"] = step.enabled;
    sj["delay_ms"] = step.delayMs;
    sj["target_rule_id"] = utils::WideToUtf8(step.targetRuleId);
    sj["target_application_id"] = utils::WideToUtf8(step.targetApplicationId);
    sj["target_service_name"] = utils::WideToUtf8(step.targetServiceName);
    sj["service_start"] = step.serviceStart;
    sj["service_wait_for_state"] = step.serviceWaitForState;
    sj["service_target_state"] = step.serviceTargetState == 1 ? 1 : 4;
    sj["service_wait_timeout_ms"] = std::max(0, std::min(600000, step.serviceWaitTimeoutMs));
    sj["service_start_type"] = step.serviceStartType;
    sj["command_line"] = utils::WideToUtf8(step.commandLine);
    sj["working_directory"] = utils::WideToUtf8(step.workingDirectory);
    sj["wait_completion"] = step.waitCompletion;
    sj["timeout_ms"] = std::max(0, std::min(600000, step.timeoutMs));
    sj["capture_output"] = step.captureOutput;
    sj["use_powershell"] = step.usePowerShell;
    sj["audio_endpoint_id"] = utils::WideToUtf8(step.audioEndpointId);
    sj["audio_render"] = step.audioRender;
    sj["audio_mute"] = step.audioMute;
    sj["audio_volume_percent"] = step.audioVolumePercent;
    sj["file_op"] = std::max(0, std::min(3, step.fileOp));
    sj["file_source"] = utils::WideToUtf8(step.fileSource);
    sj["file_destination"] = utils::WideToUtf8(step.fileDestination);
    sj["file_overwrite"] = step.fileOverwrite;
    sj["file_create_dirs"] = step.fileCreateDirs;
    // KillApplication（v1.8.1）：宽限期与强制结束开关
    sj["kill_grace_ms"] = std::max(0, std::min(600000, step.killGraceMs));
    sj["force_kill"] = step.forceKill;
    sj["ask_user"] = step.askUser;
    return sj;
}

static ActionStep actionFromJson(const Json& sj) {
    ActionStep step;
    step.kind = stringToActionStep(sj["kind"].asString("wait"));
    step.enabled = sj["enabled"].asBool(true);
    step.delayMs = std::max(0, std::min(600000, sj["delay_ms"].asInt(0)));
    step.targetRuleId = utils::Utf8ToWide(sj["target_rule_id"].asString());
    step.targetApplicationId = utils::Utf8ToWide(sj["target_application_id"].asString());
    step.targetServiceName = utils::Utf8ToWide(sj["target_service_name"].asString());
    step.serviceStart = sj["service_start"].asBool(true);
    step.serviceWaitForState = sj["service_wait_for_state"].asBool(false);
    step.serviceTargetState = sj["service_target_state"].asInt(4) == 1 ? 1 : 4;
    step.serviceWaitTimeoutMs = std::max(0, std::min(600000, sj["service_wait_timeout_ms"].asInt(30000)));
    step.serviceStartType = sj["service_start_type"].asInt(3);
    step.commandLine = utils::Utf8ToWide(sj["command_line"].asString());
    step.workingDirectory = utils::Utf8ToWide(sj["working_directory"].asString());
    step.waitCompletion = sj["wait_completion"].asBool(false);
    step.timeoutMs = std::max(0, std::min(600000, sj["timeout_ms"].asInt(30000)));
    step.captureOutput = sj["capture_output"].asBool(false);
    step.usePowerShell = sj["use_powershell"].asBool(false);
    step.audioEndpointId = utils::Utf8ToWide(sj["audio_endpoint_id"].asString());
    step.audioRender = sj["audio_render"].asBool(true);
    step.audioMute = sj["audio_mute"].asBool(false);
    step.audioVolumePercent = sj["audio_volume_percent"].asInt(-1);
    step.fileOp = std::max(0, std::min(3, sj["file_op"].asInt(0)));
    step.fileSource = utils::Utf8ToWide(sj["file_source"].asString());
    step.fileDestination = utils::Utf8ToWide(sj["file_destination"].asString());
    step.fileOverwrite = sj["file_overwrite"].asBool(false);
    step.fileCreateDirs = sj["file_create_dirs"].asBool(true);
    step.killGraceMs = std::max(0, std::min(600000, sj["kill_grace_ms"].asInt(2000)));
    step.forceKill = sj["force_kill"].asBool(true);
    step.askUser = sj["ask_user"].asBool(false);
    return step;
}

static const char* chainItemKindToString(ChainItemKind k) {
    switch (k) {
    case ChainItemKind::Application: return "application";
    case ChainItemKind::Service: return "service";
    case ChainItemKind::Action: return "action";
    }
    return "action";
}
static ChainItemKind stringToChainItemKind(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    if (u == "application") return ChainItemKind::Application;
    if (u == "service") return ChainItemKind::Service;
    return ChainItemKind::Action;
}

static const char* appOperationToString(AppOperation op) {
    return op == AppOperation::Terminate ? "terminate" : "launch";
}
static AppOperation stringToAppOperation(const std::string& s) {
    std::string u = s;
    std::transform(u.begin(), u.end(), u.begin(), [](char c) { return (char)tolower(c); });
    return u == "terminate" ? AppOperation::Terminate : AppOperation::Launch;
}

static Json chainToJson(const ChainConfig& c) {
    Json j = Json::object();
    j["parallel"] = c.parallel;
    Json items = Json::array();
    for (const auto& it : c.items) {
        Json ij = Json::object();
        ij["kind"] = chainItemKindToString(it.kind);
        ij["enabled"] = it.enabled;
        ij["stage"] = std::max(0, it.stage);
        ij["ask_user"] = it.askUser;
        if (it.kind == ChainItemKind::Application) {
            ij["app"] = applicationToJson(it.app);
            // v1.8.2：程序链项的操作（launch / terminate）；缺省 launch 时不写，向后兼容
            if (it.appOp != AppOperation::Launch) ij["app_op"] = appOperationToString(it.appOp);
        }
        else if (it.kind == ChainItemKind::Service) ij["service"] = serviceToJson(it.service);
        else ij["action"] = actionToJson(it.action);
        items.push_back(ij);
    }
    j["items"] = items;
    return j;
}

static bool chainFromJson(const Json& j, ChainConfig& c, std::wstring& err) {
    c.parallel = j["parallel"].asBool(true);
    const Json& items = j["items"];
    if (!items.isArray()) return true;
    for (size_t k = 0; k < items.size(); ++k) {
        const Json& ij = items[k];
        ChainItem it;
        it.kind = stringToChainItemKind(ij["kind"].asString("action"));
        it.enabled = ij["enabled"].asBool(true);
        it.stage = std::max(0, ij["stage"].asInt(0));
        it.askUser = ij["ask_user"].asBool(false);
        if (it.kind == ChainItemKind::Application) {
            if (!applicationFromJson(ij["app"], it.app, err)) return false;
            it.enabled = it.enabled && it.app.enabled;
            it.appOp = stringToAppOperation(ij["app_op"].asString("launch"));
        } else if (it.kind == ChainItemKind::Service) {
            it.service = serviceFromJson(ij["service"]);
            it.enabled = it.enabled && it.service.enabled;
        } else {
            it.action = actionFromJson(ij["action"]);
            it.enabled = it.enabled && it.action.enabled;
        }
        c.items.push_back(std::move(it));
    }
    return true;
}

// ---------------------------------------------------------------- 规则

Json ruleToJson(const RuleConfig& r) {
    Json rj = Json::object();
    rj["id"] = utils::WideToUtf8(r.id);
    rj["name"] = utils::WideToUtf8(r.name);
    rj["description"] = utils::WideToUtf8(r.description);
    rj["enabled"] = r.enabled;
    rj["priority"] = r.priority;
    rj["notify_on_execution"] = r.notifyOnExecution;
    rj["conditions"] = conditionGroupToJson(r.conditions);
    // v2：排除条件组（默认 OR）。空组也写出，显式表达「无排除」。
    rj["exclusions"] = conditionGroupToJson(r.exclusions);

    // v5：规则级执行策略（触发延迟 / 冷却 / 重连宽限 / 次数上限 / 时间窗）
    Json ex = Json::object();
    ex["trigger_delay_ms"] = r.execution.triggerDelayMs;
    ex["cooldown_ms"] = r.execution.cooldownMs;
    ex["reconnect_grace_ms"] = r.execution.reconnectGraceMs;
    ex["max_triggers"] = r.execution.maxTriggers;
    ex["rearm_interval_ms"] = r.execution.rearmIntervalMs;
    ex["time_window_enabled"] = r.execution.timeWindowEnabled;
    ex["time_window_start"] = utils::WideToUtf8(FormatHHMM(r.execution.startMinute));
    ex["time_window_end"] = utils::WideToUtf8(FormatHHMM(r.execution.endMinute));
    ex["time_window_days"] = r.execution.daysMask;
    rj["execution"] = ex;

    // v1.4：程序控制 / 服务控制 / 动作 / 流程控制统一归属启动与停止两条执行链
    rj["start_chain"] = chainToJson(r.startChain);
    rj["stop_chain"] = chainToJson(r.stopChain);
    return rj;
}

bool ruleFromJson(const Json& rj, RuleConfig& r, std::wstring& err) {
    err.clear();
    r.id = utils::Utf8ToWide(rj["id"].asString());
    r.name = utils::Utf8ToWide(rj["name"].asString());
    r.description = utils::Utf8ToWide(rj["description"].asString());
    r.enabled = rj["enabled"].asBool(true);
    r.priority = rj["priority"].asInt(0);
    r.notifyOnExecution = rj["notify_on_execution"].asBool(false);

    if (!jsonToConditionGroup(rj["conditions"], r.conditions, err)) {
        err = L"Rule " + r.name + L": invalid conditions: " + err;
        return false;
    }
    if (rj["exclusions"].isObject()) {
        std::wstring excludeErr;
        if (!jsonToConditionGroup(rj["exclusions"], r.exclusions, excludeErr)) {
            err = L"Rule " + r.name + L": invalid exclusions: " + excludeErr;
            return false;
        }
    }

    if (rj["execution"].isObject()) {
        const Json& ex = rj["execution"];
        auto nonneg = [](const Json& j, const char* key, int def) {
            return std::max(0, j[key].asInt(def));
        };
        r.execution.triggerDelayMs = nonneg(ex, "trigger_delay_ms", 0);
        r.execution.cooldownMs = nonneg(ex, "cooldown_ms", 0);
        r.execution.reconnectGraceMs = nonneg(ex, "reconnect_grace_ms", 0);
        r.execution.maxTriggers = nonneg(ex, "max_triggers", 0);
        r.execution.rearmIntervalMs = nonneg(ex, "rearm_interval_ms", 0);
        r.execution.timeWindowEnabled = ex["time_window_enabled"].asBool(false);
        r.execution.startMinute = ParseHHMM(utils::Utf8ToWide(ex["time_window_start"].asString("09:00")), 9 * 60);
        r.execution.endMinute = ParseHHMM(utils::Utf8ToWide(ex["time_window_end"].asString("18:00")), 18 * 60);
        r.execution.daysMask = nonneg(ex, "time_window_days", 0x7F) & 0x7F;
    }

    if (rj["start_chain"].isObject()) {
        if (!chainFromJson(rj["start_chain"], r.startChain, err)) {
            err = L"Rule " + r.name + L": " + err;
            return false;
        }
    }
    if (rj["stop_chain"].isObject()) {
        if (!chainFromJson(rj["stop_chain"], r.stopChain, err)) {
            err = L"Rule " + r.name + L": " + err;
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------- 设置

Json settingsToJson(const Settings& s) {
    Json settings = Json::object();
    settings["start_with_windows"] = s.startWithWindows;
    settings["minimize_to_tray"] = s.minimizeToTrayOnStart;
    settings["close_to_tray"] = s.minimizeToTrayOnClose;
    settings["theme"] = utils::WideToUtf8(s.theme);
    settings["language"] = utils::WideToUtf8(s.language.empty() ? std::wstring(L"auto") : s.language);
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
    settings["filter_cast_devices"] = s.filterCastDevices;
    // hidden_device_types：字符串数组；空数组也写出，保证 UI 删除全部分类后能落盘清空。
    Json arr = Json::array();
    for (size_t i = 0; i < s.hiddenDeviceTypes.size(); ++i)
        arr[static_cast<size_t>(i)] = Json(s.hiddenDeviceTypes[i]);
    settings["hidden_device_types"] = arr;
    // MCP 服务端（v1.7.0）：开关/端口/token；token 仅在本机配置文件里，不出现在日志
    settings["mcp_enabled"] = s.mcpEnabled;
    settings["mcp_port"] = s.mcpPort;
    settings["mcp_token"] = utils::WideToUtf8(s.mcpToken);
    // Windows 通知（审计 1.11）：总开关 + 分项开关
    settings["notifications_enabled"] = s.notificationsEnabled;
    settings["notify_on_success"] = s.notifyOnSuccess;
    settings["notify_on_failure"] = s.notifyOnFailure;
    return settings;
}

void settingsFromJson(const Json& s, Settings& cfg) {
    if (!s.isObject()) return;

    // 增量覆盖语义：键缺失 = 保留 cfg 现值；键存在 = 用 JSON 里的值覆盖。
    //
    // 为什么必须逐键判断存在性，而不是直接 asInt(默认值)：
    //   1) settings.update 的契约是「客户端只发部分字段时，其余设置保持原值」。
    //      原实现对多数字段无条件写入硬编码默认值，客户端少发一个字段，
    //      该字段就被悄悄改回默认值 —— 契约与实现不符。
    //   2) 默认值有且只有一处来源：Settings 结构体字段初始值。
    //      原实现里残留着 enable_logging=true / log_retention_days=30 /
    //      minimize_to_tray=true 这套老版本默认值，与结构体默认值
    //      （日志默认关闭、只留 1 天、启动不最小化）冲突，
    //      于是「配置文件损坏时重置」与「设置页恢复默认」得到两套不同结果。
    //      现在缺键一律沿用 cfg 里的结构体默认值，两条路径口径统一。
    auto has = [&s](const char* key) { return s.contains(key); };

    if (has("start_with_windows"))
        cfg.startWithWindows = s["start_with_windows"].asBool(cfg.startWithWindows);
    if (has("minimize_to_tray"))
        cfg.minimizeToTrayOnStart = s["minimize_to_tray"].asBool(cfg.minimizeToTrayOnStart);
    if (has("close_to_tray"))
        cfg.minimizeToTrayOnClose = s["close_to_tray"].asBool(cfg.minimizeToTrayOnClose);
    if (has("theme"))
        cfg.theme = utils::Utf8ToWide(s["theme"].asString("system"));
    // 界面语言随设置存放在 rules.json（替代原先的注册表 UI\Language）。
    // 缺键保留现值（增量覆盖语义）；空串按 auto 处理。
    if (has("language")) {
        const std::wstring lang = utils::Utf8ToWide(s["language"].asString("auto"));
        cfg.language = lang.empty() ? std::wstring(L"auto") : lang;
    }
    if (has("enable_logging"))
        cfg.enableLogging = s["enable_logging"].asBool(cfg.enableLogging);
    if (has("log_level"))
        cfg.logLevel = std::max(0, std::min(3, s["log_level"].asInt(cfg.logLevel)));
    if (has("log_retention_days"))
        cfg.logRetentionDays = std::max(1, s["log_retention_days"].asInt(cfg.logRetentionDays));
    // 0=不限，上限 100 MiB，避免误填天文数字导致单文件过大。
    if (has("log_max_file_size_kb"))
        cfg.logMaxFileSizeKb = std::max(0, std::min(102400,
            s["log_max_file_size_kb"].asInt(cfg.logMaxFileSizeKb)));
    if (has("log_directory"))
        cfg.logDirectory = utils::Utf8ToWide(s["log_directory"].asString());
    if (has("usb_debounce_ms"))
        cfg.usbDebounceMs = std::max(0, s["usb_debounce_ms"].asInt(cfg.usbDebounceMs));
    if (has("bluetooth_debounce_ms"))
        cfg.bluetoothDebounceMs = std::max(0, s["bluetooth_debounce_ms"].asInt(cfg.bluetoothDebounceMs));
    if (has("display_debounce_ms"))
        cfg.displayDebounceMs = std::max(0, s["display_debounce_ms"].asInt(cfg.displayDebounceMs));
    if (has("pnp_debounce_ms"))
        cfg.pnpDebounceMs = std::max(0, s["pnp_debounce_ms"].asInt(cfg.pnpDebounceMs));
    if (has("network_debounce_ms"))
        cfg.networkDebounceMs = std::max(0, s["network_debounce_ms"].asInt(cfg.networkDebounceMs));
    if (has("state_stable_count"))
        cfg.stateStableCount = std::max(1, s["state_stable_count"].asInt(cfg.stateStableCount));
    if (has("duplicate_suppress_ms"))
        cfg.duplicateSuppressMs = std::max(0, s["duplicate_suppress_ms"].asInt(cfg.duplicateSuppressMs));
    if (has("filter_cast_devices"))
        cfg.filterCastDevices = s["filter_cast_devices"].asBool(cfg.filterCastDevices);
    // 隐藏分类：键存在时整体替换（空数组 = 清空）；键缺失时保留现值
    // （settings.update 增量覆盖语义，与 filterCastDevices 一致）。
    if (has("hidden_device_types")) {
        const Json& hidden = s["hidden_device_types"];
        if (hidden.isArray()) {
            cfg.hiddenDeviceTypes.clear();
            for (const auto& t : hidden.asArray()) {
                std::string name = t.asString("");
                if (!name.empty()) cfg.hiddenDeviceTypes.push_back(name);
            }
        }
    }
    // MCP 服务端（v1.7.0）：增量覆盖语义；端口夹取到合法范围
    if (has("mcp_enabled"))
        cfg.mcpEnabled = s["mcp_enabled"].asBool(cfg.mcpEnabled);
    if (has("mcp_port"))
        cfg.mcpPort = std::max(1, std::min(65535, s["mcp_port"].asInt(cfg.mcpPort)));
    if (has("mcp_token"))
        cfg.mcpToken = utils::Utf8ToWide(s["mcp_token"].asString());
    // Windows 通知（审计 1.11）：增量覆盖语义；缺键保留现值/结构体默认值
    if (has("notifications_enabled"))
        cfg.notificationsEnabled = s["notifications_enabled"].asBool(cfg.notificationsEnabled);
    if (has("notify_on_success"))
        cfg.notifyOnSuccess = s["notify_on_success"].asBool(cfg.notifyOnSuccess);
    if (has("notify_on_failure"))
        cfg.notifyOnFailure = s["notify_on_failure"].asBool(cfg.notifyOnFailure);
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

// ---------------------------------------------------------------- 场景（v3 新增）

Json sceneToJson(const SceneConfig& s) {
    Json j = Json::object();
    j["id"] = utils::WideToUtf8(s.id);
    j["name"] = utils::WideToUtf8(s.name);
    Json arr = Json::array();
    for (const auto& rid : s.ruleIds) arr.push_back(utils::WideToUtf8(rid));
    j["rule_ids"] = arr;
    return j;
}

bool sceneFromJson(const Json& sj, SceneConfig& s, std::wstring& err) {
    if (!sj.isObject()) { err = L"scene must be an object"; return false; }
    s.id = utils::Utf8ToWide(sj["id"].asString());
    s.name = utils::Utf8ToWide(sj["name"].asString());
    s.ruleIds.clear();
    const Json& arr = sj["rule_ids"];
    if (arr.isArray()) {
        for (const auto& r : arr.asArray()) {
            const std::wstring id = utils::Utf8ToWide(r.asString());
            if (!id.empty()) s.ruleIds.push_back(id);
        }
    }
    return true;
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

    // 动作链摘要（v3）
    Json stepSummary = Json::array();
    for (const auto& line : p.actionStepSummary)
        stepSummary.push_back(utils::WideToUtf8(line));
    j["action_steps"] = stepSummary;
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
