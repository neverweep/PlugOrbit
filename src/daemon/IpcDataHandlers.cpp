// PlugOrbit - daemon IPC 数据面处理器
// 实现 IPC v1 的设备/规则/程序/监控/设置/日志/配置消息（任务 8）。
// 字段映射全部走 modeljson（与配置文件单一来源）。
// 本文件运行在 IPC 会话线程：所有业务单例调用需线程安全
// （ConfigManager::mutateRules / applySettings 提供锁保护）。
#include "../ipc/IpcServer.h"
#include "IpcDataHandlers.h"

#include "ConfigManager.h"
#include "ModelJson.h"
#include "Logger.h"
#include "ExecutionHistory.h"
#include "DeviceRegistry.h"
#include "DeviceMonitor.h"
#include "EventDispatcher.h"
#include "RuleEngine.h"
#include "DryRun.h"
#include "StateManager.h"
#include "ServiceManager.h"
#include "ProcessManager.h"
#include "ProcessDetector.h"
#include "Utils.h"
#include "WindowsNotifier.h"

#include <windows.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <unordered_map>

namespace {

using namespace hl;
using hl::ipc::Message;
using hl::json::Json;

// 监控暂停状态变化回调（由 DaemonMain 装配时注册；IPC 会话线程调用）
std::function<void(bool)> g_monitoringPausedCallback;

// 生成规则 Id（UI 未指定时）。多个 IPC 会话线程可能并发调用，计数须原子。
std::wstring newRuleId() {
    static std::atomic<unsigned> seq{0};
    return L"rule_" + std::to_wstring(::GetTickCount64()) + L"_" + std::to_wstring(++seq);
}

// 生成程序 Id
std::wstring newAppId(const std::wstring& ruleId) {
    static std::atomic<unsigned> seq{0};
    return ruleId + L"_app_" + std::to_wstring(::GetTickCount64()) + L"_" + std::to_wstring(++seq);
}

// 配置类变更广播（规则/场景列表被 daemon 侧改动后通知所有 UI 会话刷新）。
void broadcastConfigEvent(const char* type) {
    hl::ipc::Message ev;
    ev.type = type;
    hl::ipc::IpcServer::instance().broadcast(ev);
}

// 规则运行状态的一句话文案（rule.get_list 与 rule.diagnose 的 runtime 段共用）
static const wchar_t* RuleStatusText(RuleStatus s) {
    switch (s) {
    case RuleStatus::Disabled: return L"Disabled";
    case RuleStatus::Waiting: return L"Waiting for conditions";
    case RuleStatus::Matched: return L"Conditions met";
    case RuleStatus::Delaying: return L"Waiting for start delay";
    case RuleStatus::Executing: return L"Executing actions";
    case RuleStatus::Active: return L"Active";
    case RuleStatus::Error: return L"Execution error";
    }
    return L"Unknown";
}

// 规则 + 运行状态打包（rule.get_list 用）
Json ruleWithStateToJson(const RuleConfig& r) {
    Json j = modeljson::ruleToJson(r);
    const RuleRuntimeState st = StateManager::instance().state(r.id);
    Json runtime = Json::object();
    runtime["status"] = static_cast<int>(st.status);
    // 与 rule.diagnose 的 runtime 段保持同一组字段（UI 概览「规则实时状态」卡片依赖它们）
    runtime["status_text"] = utils::WideToUtf8(RuleStatusText(st.status));
    runtime["last_result_success"] = st.lastResultSuccess;
    runtime["last_result_message"] = utils::WideToUtf8(st.lastResultMessage);
    runtime["last_executed_ms"] = modeljson::timeToJson(st.lastExecuted);
    runtime["execute_count"] = st.executeCount;
    j["runtime"] = runtime;
    return j;
}

// ---------------------------------------------------------------- 设备

bool handleDevice(const Message& req, Message& resp) {
    using namespace hl::ipc;
    if (req.type == msg::kDeviceList) {
        auto devices = DeviceRegistry::instance().list();
        const auto metas = ConfigManager::instance().deviceMetasSnapshot();
        // 可选筛选（不传时全量返回，向后兼容）：
        //   state: connected | disconnected | ignored | all
        //   ignored: true/false（显式按忽略标记过滤）
        //   category: DeviceCategory 整数（按设备类型派生分类匹配）
        //   group: device_meta 里的分组名
        //   keyword: 大小写不敏感子串（匹配 id / 实例 ID / 友好名 / 描述 / 别名）
        const std::string stateFilter = req.payload["state"].asString("all");
        const bool hasIgnored = req.payload.contains("ignored");
        const bool ignoredFilter = req.payload["ignored"].asBool(false);
        const bool hasCategory = req.payload.contains("category");
        const int categoryFilter = req.payload["category"].asInt(-1);
        const std::wstring groupFilter = utils::Utf8ToWide(req.payload["group"].asString());
        const std::wstring keyword = utils::ToLower(
            utils::Utf8ToWide(req.payload["keyword"].asString()));

        std::unordered_map<std::wstring, std::wstring> aliasByDevice;
        std::unordered_map<std::wstring, std::vector<std::wstring>> groupsByDevice;
        for (const auto& m : metas) {
            if (!m.alias.empty()) aliasByDevice.emplace(m.deviceId, m.alias);
            if (!m.group.empty()) groupsByDevice[m.deviceId].push_back(m.group);
        }

        Json arr = Json::array();
        int connected = 0;
        int matched = 0;
        for (const auto& d : devices) {
            if (d.state == DeviceState::Connected && !d.ignored) ++connected;
            if (stateFilter == "connected" && (d.state != DeviceState::Connected || d.ignored)) continue;
            if (stateFilter == "disconnected" && (d.state == DeviceState::Connected || d.ignored)) continue;
            if (stateFilter == "ignored" && !d.ignored) continue;
            if (hasIgnored && d.ignored != ignoredFilter) continue;
            if (hasCategory && categoryFilter >= 0 &&
                static_cast<int>(CategoryOfType(d.identity.type)) != categoryFilter) continue;
            if (!groupFilter.empty()) {
                auto it = groupsByDevice.find(d.identity.id);
                bool inGroup = false;
                if (it != groupsByDevice.end()) {
                    for (const auto& g : it->second) if (g == groupFilter) { inGroup = true; break; }
                }
                if (!inGroup) continue;
            }
            if (!keyword.empty()) {
                std::wstring alias;
                auto ait = aliasByDevice.find(d.identity.id);
                if (ait != aliasByDevice.end()) alias = ait->second;
                const std::wstring hay = utils::ToLower(d.identity.id + L" " +
                    d.identity.instanceId + L" " + d.identity.friendlyName + L" " +
                    d.identity.description + L" " + alias);
                if (hay.find(keyword) == std::wstring::npos) continue;
            }
            arr.push_back(modeljson::deviceToJson(d));
            ++matched;
        }
        resp.type = msg::kDeviceList;
        resp.payload["devices"] = arr;
        resp.payload["connected_count"] = connected;   // 全量已连接非忽略数（兼容旧客户端）
        resp.payload["total_count"] = static_cast<int>(devices.size());
        resp.payload["matched_count"] = matched;
        return true;
    }
    if (req.type == msg::kDeviceRescan) {
        DeviceMonitor::instance().rescan();
        // 重扫只重建快照不产生事件，这里补一次规则重算：
        // 否则手动重扫后新出现的设备虽然进了列表，却不会按已满足条件触发规则。
        RuleEngine::instance().evaluateAll(false);
        resp.type = msg::kDeviceRescan;
        resp.payload["ok"] = true;
        return true;
    }
    if (req.type == msg::kDeviceResolve) {
        const std::wstring id = utils::Utf8ToWide(req.payload["device_id"].asString());
        DeviceInfo dev;
        resp.type = msg::kDeviceResolve;
        if (DeviceRegistry::instance().get(id, dev)) {
            resp.payload["found"] = true;
            resp.payload["device"] = modeljson::deviceToJson(dev);
        } else {
            resp.payload["found"] = false;
        }
        return true;
    }
    if (req.type == msg::kDeviceSetIgnored) {
        const std::wstring id = utils::Utf8ToWide(req.payload["device_id"].asString());
        const bool ignored = req.payload["ignored"].asBool(false);
        DeviceRegistry::instance().setIgnored(id, ignored);
        // 求值器会跳过 ignored 设备：忽略/取消忽略后必须立即重算规则，
        // 否则要等下一次设备事件才反映（用户看起来像「忽略没生效」）。
        RuleEngine::instance().evaluateAll(false);
        resp.type = msg::kDeviceSetIgnored;
        resp.payload["ok"] = true;
        return true;
    }
    if (req.type == msg::kDeviceGetMeta) {
        auto& cm = ConfigManager::instance();
        Json arr = Json::array();
        // 会话线程读、其它会话线程写（mutateDeviceMetas）→ 必须取加锁快照。
        const auto cfg = cm.snapshot();
        for (const auto& m : cfg.deviceMetas) arr.push_back(modeljson::deviceMetaToJson(m));
        resp.type = msg::kDeviceGetMeta;
        resp.payload["metas"] = arr;
        return true;
    }
    if (req.type == msg::kDeviceSetMeta) {
        auto& cm = ConfigManager::instance();
        const std::wstring id = utils::Utf8ToWide(req.payload["device_id"].asString());
        const std::wstring aliasVal = utils::Utf8ToWide(req.payload["alias"].asString());
        const std::wstring groupVal = utils::Utf8ToWide(req.payload["group"].asString());
        const bool remove = req.payload["remove"].asBool(false);
        // 启动策略已迁到规则条件（ConditionNode::startupPolicy），不再作为设备全局属性
        // 经 device_meta 读写；旧客户端若仍携带 startup_policy 字段直接忽略。
        if (id.empty()) { resp.type = msg::kDeviceSetMeta; resp.payload["ok"] = false; return true; }
        std::wstring err;
        bool ok = cm.mutateDeviceMetas([&](std::vector<DeviceMeta>& metas) {
            auto it = std::find_if(metas.begin(), metas.end(),
                [&](const DeviceMeta& m) { return m.deviceId == id; });
            if (remove) {
                if (it != metas.end()) metas.erase(it);
                return true;
            }
            if (it != metas.end()) {
                it->alias = aliasVal;
                it->group = groupVal;
            } else {
                DeviceMeta m;
                m.deviceId = id;
                m.alias = aliasVal;
                m.group = groupVal;
                metas.push_back(m);
            }
            return true;
        }, err);
        // 别名/分组参与规则条件（group:分组名）与名称匹配：改完必须立即差分重算，
        // 否则规则要等下一次设备事件才反映，用户看起来像「分组没生效」。
        if (ok) RuleEngine::instance().evaluateAll(false);
        resp.type = msg::kDeviceSetMeta;
        resp.payload["ok"] = ok;
        if (!ok) resp.payload["detail"] = utils::WideToUtf8(err);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 规则

bool handleRule(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    auto& cm = ConfigManager::instance();

    // 只读求值上下文（试运行 / 诊断共用）：一次加锁快照 + 一次进程索引，
    // 保证规则、设备、元数据与程序状态不会来自不同版本。
    auto prepareCtx = [&](const std::vector<RuleConfig>& rules, DryRunContext& ctx) {
        const auto cfg = cm.snapshot();
        ctx.devices = DeviceRegistry::instance().list();
        ctx.metas = cfg.deviceMetas;
        ctx.owned = ProcessManager::instance().all();
        // 事件源上下文：与规则引擎共享同一份最新快照（进程/窗口/时间），
        // 保证试运行与实际触发的求值结果一致。
        ctx.source = RuleEngine::instance().sourceContext();
        std::vector<std::wstring> paths;
        for (const auto& r : rules)
            for (const auto& a : r.applicationsOf(ChainPhase::Start)) if (!a.path.empty()) paths.push_back(a.path);
        std::sort(paths.begin(), paths.end());
        paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
        if (!paths.empty()) {
            const ProcessIndex procIdx = ProcessIndex::build();
            for (const auto& path : paths) {
                ctx.running[path] = static_cast<uint32_t>(procIdx.firstPid(path));
            }
        }
    };

    if (req.type == msg::kRuleList) {
        Json arr = Json::array();
        // 多个 IPC 会话线程并发（rule.get_list 与 rule.update 可同时进行）→ 快照读取。
        const auto cfg = cm.snapshot();
        for (const auto& r : cfg.rules) arr.push_back(ruleWithStateToJson(r));
        resp.type = msg::kRuleList;
        resp.payload["rules"] = arr;
        return true;
    }

    // CRUD 共用：payload.rule 携带规则 JSON
    if (req.type == msg::kRuleCreate || req.type == msg::kRuleUpdate) {
        const Json& rj = req.payload["rule"];
        if (!rj.isObject()) { err = L"payload.rule must be an object"; return true; }
        RuleConfig r;
        if (!modeljson::ruleFromJson(rj, r, err)) return true;
        if (r.id.empty()) r.id = newRuleId();
        if (r.name.empty()) r.name = r.id;
        for (auto& it : r.startChain.items) if (it.kind == ChainItemKind::Application && it.app.id.empty()) it.app.id = newAppId(r.id);
        const bool created = req.type == msg::kRuleCreate;
        err.clear();
        bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
            for (auto& existing : rules) {
                if (existing.id == r.id) {
                    if (created) { err = L"Rule id already exists: " + r.id; return false; }
                    existing = r;
                    return true;
                }
            }
            if (!created) { err = L"Rule not found: " + r.id; return false; }
            rules.push_back(r);
            return true;
        }, err);
        if (!ok) return true;
        resp.type = req.type;
        resp.payload["ok"] = true;
        resp.payload["id"] = utils::WideToUtf8(r.id);
        resp.payload["rule"] = modeljson::ruleToJson(r);
        broadcastConfigEvent(msg::kRulesChanged);
        return true;
    }

    if (req.type == msg::kRuleDelete) {
        const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
        bool removed = false;
        bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
            for (size_t i = 0; i < rules.size(); ++i) {
                if (rules[i].id == id) { rules.erase(rules.begin() + i); removed = true; break; }
            }
            if (!removed) err = L"Rule not found: " + id;
            return removed;
        }, err);
        resp.type = msg::kRuleDelete;
        resp.payload["ok"] = ok;
        if (ok) {
            // 删除规则后清理各场景 ruleIds 里的残留引用，否则场景计数虚高、
            // 后续应用场景还会引用到已不存在的规则 Id。
            bool sceneChanged = false;
            std::wstring serr;
            cm.mutateScenes([&](std::vector<SceneConfig>& scenes) {
                for (auto& s : scenes) {
                    const size_t before = s.ruleIds.size();
                    s.ruleIds.erase(std::remove(s.ruleIds.begin(), s.ruleIds.end(), id),
                                    s.ruleIds.end());
                    if (s.ruleIds.size() != before) sceneChanged = true;
                }
                return sceneChanged;
            }, serr);
            broadcastConfigEvent(msg::kRulesChanged);
            if (sceneChanged) broadcastConfigEvent(msg::kScenesChanged);
        }
        return true;
    }

    if (req.type == msg::kRuleEnable || req.type == msg::kRuleDisable) {
        const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
        const bool enabled = req.type == msg::kRuleEnable;
        bool found = false;
        bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
            for (auto& r : rules) if (r.id == id) { r.enabled = enabled; found = true; break; }
            if (!found) err = L"Rule not found: " + id;
            return found;
        }, err);
        if (!ok) return true;
        // 启用状态立即反映到引擎（不等重建）
        RuleEngine::instance().setRuleEnabled(id, enabled);
        resp.type = req.type;
        resp.payload["ok"] = true;
        broadcastConfigEvent(msg::kRulesChanged);
        return true;
    }

    if (req.type == msg::kRuleTest) {
        const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
        RuleEngine::instance().evaluateRule(id, true);
        resp.type = msg::kRuleTest;
        resp.payload["ok"] = true;
        resp.payload["status"] = static_cast<int>(RuleEngine::instance().statusOf(id));
        return true;
    }

    if (req.type == msg::kRuleDryRun) {
        // 只读求值：不调用 RuleEngine 的执行路径，不声明进程需求，不启动任何程序。
        const auto cfg = cm.snapshot();
        // payload.rule 可选：规则编辑器试运行未保存的草稿。
        std::vector<RuleConfig> drafts;
        const Json& rj = req.payload["rule"];
        if (rj.isObject()) {
            RuleConfig draft;
            if (!modeljson::ruleFromJson(rj, draft, err)) return true;
            if (draft.id.empty()) draft.id = L"draft";
            if (draft.name.empty()) draft.name = L"Draft rule";
            drafts.push_back(draft);
        }
        DryRunContext ctx;
        prepareCtx(drafts.empty() ? cfg.rules : drafts, ctx);

        auto plans = drafts.empty()
            ? BuildDryRun(cfg, ctx)
            : BuildDryRunForRules(drafts, ctx, cfg.deviceMetas);

        Json arr = Json::array();
        for (const auto& p : plans) arr.push_back(modeljson::rulePlanToJson(p));
        resp.type = msg::kRuleDryRun;
        resp.payload["rules"] = arr;
        resp.payload["device_count"] = static_cast<int>(ctx.devices.size());
        resp.payload["dry_run"] = true;
        return true;
    }

    if (req.type == msg::kRuleDiagnose) {
        // 只读诊断：与试运行共用求值器，额外附上引擎运行状态、最近触发/失败原因
        // 及该规则最近的相关日志。payload.id 可选，用于只诊断单条规则。
        const auto cfg = cm.snapshot();
        const std::wstring onlyId = utils::Utf8ToWide(req.payload["id"].asString());
        std::vector<RuleConfig> targets;
        for (const auto& r : cfg.rules) {
            if (onlyId.empty() || r.id == onlyId) targets.push_back(r);
        }
        if (!onlyId.empty() && targets.empty()) {
            err = L"Rule not found: " + onlyId;
            return true;
        }
        DryRunContext ctx;
        prepareCtx(targets, ctx);
        const auto plans = BuildDryRunForRules(targets, ctx, cfg.deviceMetas);
        const auto recentLogs = Logger::instance().recent(200);

        Json arr = Json::array();
        for (const auto& p : plans) {
            Json j = modeljson::rulePlanToJson(p);
            const auto st = StateManager::instance().state(p.id);
            Json rt = Json::object();
            rt["status"] = static_cast<int>(st.status);
            rt["status_text"] = utils::WideToUtf8(RuleStatusText(st.status));
            rt["last_result_success"] = st.lastResultSuccess;
            rt["last_result_message"] = utils::WideToUtf8(st.lastResultMessage);
            rt["last_executed_ms"] = modeljson::timeToJson(st.lastExecuted);
            rt["execute_count"] = st.executeCount;
            j["runtime"] = rt;

            Json logs = Json::array();
            int collected = 0;
            for (auto it = recentLogs.rbegin(); it != recentLogs.rend() && collected < 5; ++it) {
                if (it->rule == p.id) { logs.push_back(modeljson::logEntryToJson(*it)); ++collected; }
            }
            j["recent_logs"] = logs;

            // 一句话诊断：说明为什么现在触发/没触发，以及最近一次失败原因。
            std::wstring diag;
            if (!p.enabled) diag = L"Rule disabled";
            else if (p.matched) {
                diag = L"Conditions met";
                if (st.status == RuleStatus::Delaying) diag += L"; waiting for start delay";
                else if (st.status == RuleStatus::Executing) diag += L"; executing actions";
                else if (st.status == RuleStatus::Error) diag += L"; engine state is error";
            } else if (p.exclusions.met) {
                diag = L"Trigger conditions met but vetoed by exclusions";
            } else {
                diag = L"Conditions not met: " + p.conditions.detail;
            }
            if (!st.lastResultMessage.empty() && !st.lastResultSuccess)
                diag += L"; last failure: " + st.lastResultMessage;
            j["diagnosis"] = utils::WideToUtf8(diag);
            arr.push_back(j);
        }
        resp.type = msg::kRuleDiagnose;
        resp.payload["rules"] = arr;
        resp.payload["device_count"] = static_cast<int>(ctx.devices.size());
        resp.payload["diagnose"] = true;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 单条规则导出 / 导入（v3）

// 导出：按 id 取一条规则，返回完整规则 JSON（含 action_steps / source 条件等 v3 字段）。
bool handleRuleExport(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
    if (id.empty()) { err = L"payload.id must not be empty"; return false; }
    const auto cfg = ConfigManager::instance().snapshot();
    for (const auto& r : cfg.rules) {
        if (r.id != id) continue;
        resp.type = msg::kRuleExport;
        resp.payload["ok"] = true;
        resp.payload["rule"] = modeljson::ruleToJson(r);
        return true;
    }
    err = L"Rule not found: " + id;
    return false;
}

// 导入：把 payload.rule（单条规则 JSON，可来自导出文件）并入配置。
// 冲突处理：Id 已存在或未提供时自动生成新 Id（避免覆盖现有规则），名称重复加「 (导入)」后缀。
bool handleRuleImport(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    const Json& rj = req.payload["rule"];
    if (!rj.isObject()) { err = L"payload.rule must be an object"; return true; }
    RuleConfig r;
    if (!modeljson::ruleFromJson(rj, r, err)) return true;
    auto& cm = ConfigManager::instance();
    // 检查 Id 冲突：冲突则重新生成；名称冲突则追加后缀，便于用户辨识
    bool idConflict = false;
    {
        const auto cfg = cm.snapshot();
        for (const auto& existing : cfg.rules) {
            if (!r.id.empty() && existing.id == r.id) { idConflict = true; break; }
        }
    }
    if (r.id.empty() || idConflict) r.id = newRuleId();
    if (r.name.empty()) r.name = r.id;
    // 名称去重：
    {
        const auto cfg = cm.snapshot();
        const std::wstring baseName = r.name;
        int suffix = 1;
        bool dupName = true;
        while (dupName) {
            dupName = false;
            for (const auto& existing : cfg.rules) {
                if (existing.name == r.name) { dupName = true; break; }
            }
            if (dupName) r.name = baseName + L" (" + std::to_wstring(++suffix) + L")";
        }
    }
    for (auto& it : r.startChain.items) if (it.kind == ChainItemKind::Application && it.app.id.empty()) it.app.id = newAppId(r.id);
    const bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
        rules.push_back(r);
        return true;
    }, err);
    if (!ok) return true;
    resp.type = msg::kRuleImport;
    resp.payload["ok"] = true;
    resp.payload["id"] = utils::WideToUtf8(r.id);
    resp.payload["name"] = utils::WideToUtf8(r.name);
    resp.payload["rule"] = modeljson::ruleToJson(r);
    broadcastConfigEvent(msg::kRulesChanged);
    return true;
}

// ---------------------------------------------------------------- 场景 / 模式（v3）

Json sceneToJsonIpc(const SceneConfig& s) {
    Json j = Json::object();
    j["id"] = utils::WideToUtf8(s.id);
    j["name"] = utils::WideToUtf8(s.name);
    Json ids = Json::array();
    for (const auto& rid : s.ruleIds) ids.push_back(utils::WideToUtf8(rid));
    j["rule_ids"] = ids;
    return j;
}

// 当前各规则启用状态（场景切换后 UI 需要刷新规则卡片）
Json ruleEnableStatesToJson(const Config& cfg) {
    Json arr = Json::array();
    for (const auto& r : cfg.rules) {
        Json j = Json::object();
        j["id"] = utils::WideToUtf8(r.id);
        j["enabled"] = r.enabled;
        arr.push_back(j);
    }
    return arr;
}

bool handleScene(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    auto& cm = ConfigManager::instance();

    if (req.type == msg::kSceneList) {
        const auto cfg = cm.snapshot();
        Json arr = Json::array();
        for (const auto& s : cfg.scenes) arr.push_back(sceneToJsonIpc(s));
        resp.type = msg::kSceneList;
        resp.payload["scenes"] = arr;
        resp.payload["rules"] = ruleEnableStatesToJson(cfg);
        return true;
    }

    // 新建/更新场景：payload.scene 携带 {id?, name, rule_ids}
    if (req.type == msg::kSceneSave) {
        const Json& sj = req.payload["scene"];
        if (!sj.isObject()) { err = L"payload.scene must be an object"; return true; }
        SceneConfig s;
        std::wstring serr;
        if (!modeljson::sceneFromJson(sj, s, serr)) { err = serr; return true; }
        if (s.id.empty()) s.id = L"scene_" + std::to_wstring(::GetTickCount64());
        if (s.name.empty()) s.name = s.id;
        const bool created = req.payload["scene"]["id"].asString().empty();
        bool ok = cm.mutateScenes([&](std::vector<SceneConfig>& scenes) {
            for (auto& existing : scenes) {
                if (existing.id == s.id) {
                    if (created) { err = L"Scene id already exists: " + s.id; return false; }
                    existing = s;
                    return true;
                }
            }
            if (!created) { err = L"Scene not found: " + s.id; return false; }
            scenes.push_back(s);
            return true;
        }, err);
        if (!ok) return true;
        resp.type = msg::kSceneSave;
        resp.payload["ok"] = true;
        resp.payload["scene"] = sceneToJsonIpc(s);
        // 场景清单变化：通知其它已打开界面刷新场景下拉（本端调用方还会自行 ReloadScenes）
        broadcastConfigEvent(msg::kScenesChanged);
        return true;
    }

    if (req.type == msg::kSceneDelete) {
        const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
        bool removed = false;
        bool ok = cm.mutateScenes([&](std::vector<SceneConfig>& scenes) {
            for (size_t i = 0; i < scenes.size(); ++i) {
                if (scenes[i].id == id) { scenes.erase(scenes.begin() + i); removed = true; break; }
            }
            if (!removed) err = L"Scene not found: " + id;
            return removed;
        }, err);
        if (!ok) return true;
        resp.type = msg::kSceneDelete;
        resp.payload["ok"] = true;
        broadcastConfigEvent(msg::kScenesChanged);
        return true;
    }

    // 应用场景：被场景包含的规则启用、其余规则禁用（互斥）；随后让引擎重新求值。
    if (req.type == msg::kSceneApply) {
        const std::wstring id = utils::Utf8ToWide(req.payload["id"].asString());
        if (!hl::daemonipc::applyScene(id, err)) return true;
        const auto after = cm.snapshot();
        resp.type = msg::kSceneApply;
        resp.payload["ok"] = true;
        resp.payload["active_scene_id"] = utils::WideToUtf8(id);
        resp.payload["rules"] = ruleEnableStatesToJson(after);
        return true;
    }

    return false;
}

// ---------------------------------------------------------------- 程序

bool handleApplication(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    auto& cm = ConfigManager::instance();

    if (req.type == msg::kAppList) {
        Json arr = Json::array();
        const auto cfg = cm.snapshot();
        // 受管进程与系统进程各取一次快照：原实现是每个应用做一次 findByExe（线性扫）
        // 加一次 findByPath（全量 Toolhelp32 快照），应用越多 IPC 响应越慢。
        const auto owned = ProcessManager::instance().all();
        std::unordered_map<std::wstring, const OwnedProcess*> ownedByPath;
        ownedByPath.reserve(owned.size() * 2 + 1);
        for (const auto& p : owned) {
            const std::wstring key = utils::ToLower(p.executablePath);
            if (ownedByPath.find(key) == ownedByPath.end()) ownedByPath.emplace(key, &p);
        }
        ProcessIndex procIdx;
        bool procIdxBuilt = false;
        for (const auto& r : cfg.rules) {
            for (const auto& a : r.applicationsOf(ChainPhase::Start)) {
                Json j = Json::object();
                j["id"] = utils::WideToUtf8(a.id);
                j["enabled"] = a.enabled;
                j["rule_id"] = utils::WideToUtf8(r.id);
                j["rule_name"] = utils::WideToUtf8(r.name);
                j["name"] = utils::WideToUtf8(a.name);
                j["path"] = utils::WideToUtf8(a.path);
                j["working_directory"] = utils::WideToUtf8(a.workingDirectory);
                j["arguments"] = utils::WideToUtf8(a.arguments);
                j["startup_delay_ms"] = a.startupDelayMs;
                j["minimize"] = a.minimize;
                j["hidden"] = a.hidden;
                j["wait_for_process"] = a.waitForProcess;
                j["run_as_admin"] = a.runAsAdmin;
                j["source_startup_category"] = a.sourceStartupCategoryInt;
                // 运行状态：受管进程优先，其次按路径检测
                auto ownedIt = ownedByPath.find(utils::ToLower(a.path));
                if (ownedIt != ownedByPath.end()) {
                    j["running"] = true;
                    j["pid"] = static_cast<double>(ownedIt->second->pid);
                    j["managed"] = true;
                } else {
                    // 非受管：按可执行路径检测系统进程（与 UI 侧应用页语义一致）
                    if (!procIdxBuilt) {
                        procIdx = ProcessIndex::build();
                        procIdxBuilt = true;
                    }
                    j["running"] = procIdx.isRunning(a.path);
                    j["managed"] = false;
                }
                arr.push_back(j);
            }
        }
        resp.type = msg::kAppList;
        resp.payload["applications"] = arr;
        return true;
    }

    // 增删改：payload.rule_id 定位规则，payload.application 为程序 JSON
    if (req.type == msg::kAppCreate || req.type == msg::kAppUpdate || req.type == msg::kAppDelete) {
        const std::wstring ruleId = utils::Utf8ToWide(req.payload["rule_id"].asString());
        const std::wstring appId = utils::Utf8ToWide(req.payload["id"].asString());
        const Json& aj = req.payload["application"];
        ApplicationConfig a;
        if (req.type != msg::kAppDelete) {
            if (!aj.isObject()) { err = L"payload.application must be an object"; return true; }
            // 复用 ruleFromJson 的程序解析：包一层最小规则 JSON。
            // 必须带合法的空 conditions 组，否则 ruleFromJson 会在 conditions
            // 校验处直接失败（application.create/update 永远返回「conditions 必须是数组」）。
            Json wrapper = Json::object();
            Json condGroup = Json::object();
            condGroup["logic"] = "AND";
            condGroup["conditions"] = Json::array();
            wrapper["conditions"] = condGroup;
            Json chain = Json::object();
            Json items = Json::array();
            Json item = Json::object();
            item["kind"] = "application";
            item["app"] = aj;
            items.push_back(item);
            chain["items"] = items;
            wrapper["start_chain"] = chain;
            RuleConfig tmp;
            std::wstring perr;
            if (!modeljson::ruleFromJson(wrapper, tmp, perr) || tmp.applicationsOf(ChainPhase::Start).empty()) {
                err = L"Failed to parse application: " + perr;
                return true;
            }
            a = tmp.applicationsOf(ChainPhase::Start).front();
            if (a.id.empty()) a.id = appId.empty() ? newAppId(ruleId) : appId;
        }

        bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
            for (auto& r : rules) {
                if (r.id != ruleId) continue;
                auto& items = r.startChain.items;
                if (req.type == msg::kAppDelete) {
                    for (size_t i = 0; i < items.size(); ++i) {
                        if (items[i].kind == ChainItemKind::Application && items[i].app.id == appId) {
                            items.erase(items.begin() + i);
                            return true;
                        }
                    }
                    err = L"Application not found: " + appId;
                    return false;
                }
                bool replaced = false;
                for (auto& existing : items) {
                    if (existing.kind == ChainItemKind::Application && existing.app.id == a.id) {
                        existing.app = a; replaced = true; break;
                    }
                }
                if (req.type == msg::kAppUpdate && !replaced) {
                    err = L"Application not found: " + a.id;
                    return false;
                }
                if (!replaced) {
                    ChainItem it; it.kind = ChainItemKind::Application; it.app = a;
                    it.enabled = a.enabled; it.askUser = a.askUser;
                    items.push_back(std::move(it));
                }
                return true;
            }
            err = L"Rule not found: " + ruleId;
            return false;
        }, err);
        if (!ok) return true;
        resp.type = req.type;
        resp.payload["ok"] = true;
        resp.payload["id"] = utils::WideToUtf8(a.id);
        broadcastConfigEvent(msg::kRulesChanged);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------- 监控 / 设置 / 日志 / 配置

Json StringArrayToJson(const std::vector<std::wstring>& items) {
    Json arr = Json::array();
    for (const auto& s : items) arr.push_back(utils::WideToUtf8(s));
    return arr;
}

Json ConfigPreviewToJson(const ConfigPreview& p) {
    Json j = Json::object();
    j["version"] = p.version;
    j["current_rule_count"] = p.currentRuleCount;
    j["imported_rule_count"] = p.importedRuleCount;
    j["current_meta_count"] = p.currentMetaCount;
    j["imported_meta_count"] = p.importedMetaCount;
    j["added_rules"] = p.addedRules;
    j["removed_rules"] = p.removedRules;
    j["changed_rules"] = p.changedRules;
    j["changed_settings"] = p.changedSettings;
    j["rule_changes"] = StringArrayToJson(p.ruleChanges);
    j["setting_changes"] = StringArrayToJson(p.settingChanges);
    j["warnings"] = StringArrayToJson(p.warnings);
    return j;
}

bool handleSystem(const Message& req, Message& resp, std::wstring& err) {
    using namespace hl::ipc;
    auto& cm = ConfigManager::instance();

    if (req.type == msg::kMonitorPause || req.type == msg::kMonitorResume) {
        const bool paused = req.type == msg::kMonitorPause;
        StateManager::instance().setMonitoringPaused(paused);
        EventDispatcher::instance().setPaused(paused);
        DeviceMonitor::instance().setPaused(paused);
        RuleEngine::instance().setPaused(paused);
        // 托盘图标需与监控状态同步（IPC 会话线程 → 回调封送到主线程再改 NOTIFYICON）
        if (g_monitoringPausedCallback) g_monitoringPausedCallback(paused);
        resp.type = req.type;
        resp.payload["ok"] = true;
        resp.payload["monitoring_paused"] = paused;
        // 广播监控状态给所有界面，保证托盘等其它入口暂停/恢复时概览页同步刷新
        {
            ipc::Message ev;
            ev.type = ipc::msg::kDaemonStatusChanged;
            ev.payload["monitoring_paused"] = paused;
            hl::ipc::IpcServer::instance().broadcast(ev);
        }
        return true;
    }

    // Windows 服务列举（查询无需管理员权限）
    if (req.type == msg::kServiceList) {
        Json arr = Json::array();
        for (const auto& s : ServiceManager::ListServices()) {
            Json sj = Json::object();
            sj["name"] = utils::WideToUtf8(s.name);
            sj["display_name"] = utils::WideToUtf8(s.displayName);
            sj["state"] = s.state;
            sj["start_type"] = s.startType;
            arr.push_back(sj);
        }
        resp.type = msg::kServiceListResult;
        resp.payload["services"] = arr;
        return true;
    }
    // 单个服务启停：内部含 UAC 提权兜底（用户在系统弹框确认）
    if (req.type == msg::kServiceControl) {
        const std::wstring name = utils::Utf8ToWide(req.payload["name"].asString());
        const bool start = utils::Utf8ToWide(req.payload["action"].asString()) == L"start";
        if (name.empty()) { err = L"payload.name must not be empty"; return true; }
        const auto out = ServiceManager::Control(name, start);
        resp.type = msg::kServiceControlResult;
        resp.payload["ok"] = out.success;
        resp.payload["elevated"] = out.usedElevation;
        resp.payload["detail"] = utils::WideToUtf8(out.detail);
        return true;
    }

    if (req.type == msg::kSettingsGet) {
        const Json full = modeljson::settingsToJson(cm.snapshot().settings);
        const std::string single = req.payload["field"].asString();
        const Json& multi = req.payload["fields"];
        Json result = Json::object();
        if (single.empty() && !multi.isArray()) {
            result = full;   // 不传筛选参数 → 全量返回（向后兼容）
        } else {
            std::vector<std::string> keys;
            if (!single.empty()) keys.push_back(single);
            if (multi.isArray()) {
                for (const auto& k : multi.asArray()) keys.push_back(k.asString());
            }
            for (const auto& k : keys) {
                if (!full.contains(k)) {
                    err = L"Unknown setting field: " + utils::Utf8ToWide(k);
                    return true;
                }
                result[k] = full[k];
            }
        }
        resp.type = msg::kSettingsGet;
        resp.payload["settings"] = result;
        resp.payload["field_count"] = static_cast<int>(result.size());
        return true;
    }
    if (req.type == msg::kSettingsUpdate) {
        const Json& sj = req.payload["settings"];
        if (!sj.isObject()) { err = L"payload.settings must be an object"; return true; }
        // 以当前设置为底做增量覆盖：客户端只发部分字段时，其余设置保持原值，
        // 不被 Settings 默认值悄悄重置（UI 发全量时行为不变）。
        Settings s = cm.snapshot().settings;
        modeljson::settingsFromJson(sj, s);
        if (!cm.applySettings(s, err)) return true;
        resp.type = msg::kSettingsUpdate;
        resp.payload["ok"] = true;
        return true;
    }

    if (req.type == msg::kNotificationTest) {
        // 绕过总开关：让用户即使尚未启用通知也能验证系统通知权限/快捷方式注册。
        const auto& st = cm.snapshot().settings;
        const bool ok = WindowsNotifier::sendTest(st.language == L"en-US");
        resp.type = msg::kNotificationTest;
        resp.payload["ok"] = ok;
        return true;
    }

    if (req.type == msg::kLogGet) {
        int count = req.payload["count"].asInt(200);
        auto logs = Logger::instance().recent(count > 0 ? static_cast<size_t>(count) : 10000);
        Json arr = Json::array();
        for (const auto& e : logs) arr.push_back(modeljson::logEntryToJson(e));
        resp.type = msg::kLogGet;
        resp.payload["logs"] = arr;
        return true;
    }
    if (req.type == msg::kLogClear) {
        Logger::instance().clearHistory();
        resp.type = msg::kLogClear;
        resp.payload["ok"] = true;
        return true;
    }

    if (req.type == msg::kHistoryGet) {
        int count = req.payload["count"].asInt(200);
        auto records = ExecutionHistory::instance().recent(count > 0 ? static_cast<size_t>(count) : 500);
        Json arr = Json::array();
        for (const auto& r : records) {
            Json j = Json::object();
            j["time_ms"] = modeljson::timeToJson(r.time);
            j["rule_id"] = utils::WideToUtf8(r.ruleId);
            j["rule_name"] = utils::WideToUtf8(r.ruleName);
            j["event_kind"] = utils::WideToUtf8(r.eventKind);
            j["action"] = utils::WideToUtf8(r.action);
            j["success"] = r.success;
            j["detail"] = utils::WideToUtf8(r.detail);
            arr.push_back(j);
        }
        resp.type = msg::kHistoryGet;
        resp.payload["records"] = arr;
        return true;
    }

    if (req.type == msg::kConfigExport) {
        const std::wstring path = utils::Utf8ToWide(req.payload["path"].asString());
        if (!cm.exportTo(path, err)) return true;
        resp.type = msg::kConfigExport;
        resp.payload["ok"] = true;
        return true;
    }
    if (req.type == msg::kConfigImport) {
        const std::wstring path = utils::Utf8ToWide(req.payload["path"].asString());
        if (!cm.importFrom(path, err)) return true;
        resp.type = msg::kConfigImport;
        resp.payload["ok"] = true;
        resp.payload["rule_count"] = static_cast<int>(cm.snapshot().rules.size());
        // 整份配置被替换：规则与场景列表都已变化，通知所有界面刷新
        broadcastConfigEvent(msg::kRulesChanged);
        broadcastConfigEvent(msg::kScenesChanged);
        return true;
    }
    if (req.type == msg::kConfigPreview) {
        // 只读预览：对比导入文件与当前配置的差异，不修改内存或磁盘。
        const std::wstring path = utils::Utf8ToWide(req.payload["path"].asString());
        resp.type = msg::kConfigPreview;
        if (path.empty()) {
            resp.payload["ok"] = false;
            resp.payload["error"] = "payload.path must not be empty";
            return true;
        }
        ConfigPreview preview;
        std::wstring perr;
        const bool ok = ConfigManager::previewFile(path, preview, perr);
        resp.payload["ok"] = ok;
        if (!ok) resp.payload["error"] = utils::WideToUtf8(perr);
        else resp.payload["preview"] = ConfigPreviewToJson(preview);
        return true;
    }
    if (req.type == msg::kConfigValidate) {
        // 只读校验：path 缺省时校验当前正在使用的配置文件。
        const std::wstring path = utils::Utf8ToWide(req.payload["path"].asString());
        ConfigValidation cv;
        std::wstring verr;
        const bool ok = ConfigManager::validateFile(path, cv, verr);
        resp.type = msg::kConfigValidate;
        resp.payload["ok"] = ok;
        resp.payload["valid"] = cv.valid;
        resp.payload["version"] = cv.version;
        resp.payload["rule_count"] = cv.ruleCount;
        resp.payload["device_meta_count"] = cv.metaCount;
        resp.payload["errors"] = StringArrayToJson(cv.errors);
        resp.payload["warnings"] = StringArrayToJson(cv.warnings);
        return true;
    }
    return false;
}

} // namespace

// ---------------------------------------------------------------- 入口与推送桥

namespace hl {
namespace daemonipc {

// 应用场景：被场景包含的规则启用、其余规则禁用（互斥）；随后让引擎重新求值。
// IPC scene.apply 与 daemon 托盘右键菜单共用同一路径。
bool applyScene(const std::wstring& id, std::wstring& err) {
    auto& cm = ConfigManager::instance();
    if (id.empty()) { err = L"payload.id must not be empty"; return false; }
    const auto cfg = cm.snapshot();
    const SceneConfig* scene = nullptr;
    for (const auto& s : cfg.scenes) if (s.id == id) { scene = &s; break; }
    if (!scene) { err = L"Scene not found: " + id; return false; }
    std::vector<std::wstring> enabledIds = scene->ruleIds;
    // 事务式修改规则启用状态：mutateRules 失败会回滚
    bool ok = cm.mutateRules([&](std::vector<RuleConfig>& rules) {
        for (auto& r : rules) {
            const bool want = std::find(enabledIds.begin(), enabledIds.end(), r.id) != enabledIds.end();
            r.enabled = want;
        }
        return true;
    }, err);
    if (!ok) return false;
    // 逐条把启用状态同步到引擎（与 rule.enable/disable 相同路径）；再全量求值
    const auto after = cm.snapshot();
    for (const auto& r : after.rules) RuleEngine::instance().setRuleEnabled(r.id, r.enabled);
    RuleEngine::instance().evaluateAll(false);
    // 托盘切换场景时没有 UI 发起方，必须主动推送让已打开的主界面失效规则缓存并刷新开关
    ipc::Message ev;
    ev.type = ipc::msg::kRulesChanged;
    hl::ipc::IpcServer::instance().broadcast(ev);
    return true;
}

void setMonitoringPausedCallback(std::function<void(bool paused)> cb) {
    g_monitoringPausedCallback = std::move(cb);
}

// 数据面请求分发。处理成功返回 true（resp 已填充）；返回 false 表示不认识该消息。
bool handleDataRequest(const ipc::Message& req, ipc::Message& resp) {
    using namespace hl::ipc;
    std::wstring err;
    const auto fail = [&](const char* type) {
        resp = makeError(msg::kErrorInternal, utils::WideToUtf8(err), req.messageId);
        resp.type = type;   // 保留请求类型，便于客户端定位
        return true;
    };
    if (handleDevice(req, resp)) return true;
    if (req.type == msg::kRuleExport) {
        if (handleRuleExport(req, resp, err)) return true;
        return fail(req.type.c_str());
    }
    if (req.type == msg::kRuleImport) {
        if (handleRuleImport(req, resp, err)) { if (!err.empty()) return fail(req.type.c_str()); return true; }
        return fail(req.type.c_str());
    }
    if (handleRule(req, resp, err)) { if (!err.empty()) return fail(req.type.c_str()); return true; }
    if (handleScene(req, resp, err)) { if (!err.empty()) return fail(req.type.c_str()); return true; }
    if (handleApplication(req, resp, err)) { if (!err.empty()) return fail(req.type.c_str()); return true; }
    if (handleSystem(req, resp, err)) { if (!err.empty()) return fail(req.type.c_str()); return true; }
    return false;
}

// 事件推送桥：设备变化 / 规则状态 / 新日志 -> broadcast。
// 在 daemon 装配完成后调用一次（这些回调是单槽，勿在装配流程中重复设置）。
void installEventBridges() {
    DeviceRegistry::instance().setOnChanged([](const DeviceInfo& d) {
        using namespace hl::ipc;
        Message ev;
        ev.type = d.state == DeviceState::Connected ? msg::kDeviceConnected
                : d.state == DeviceState::Disconnected ? msg::kDeviceDisconnected
                : msg::kDeviceUpdated;
        ev.payload = modeljson::deviceToJson(d);
        IpcServer::instance().broadcast(ev);
    });

    RuleEngine::instance().setOnStateChanged([](const std::wstring& ruleId, RuleStatus status) {
        using namespace hl::ipc;
        Message ev;
        ev.type = msg::kRuleStateChanged;
        ev.payload["rule_id"] = utils::WideToUtf8(ruleId);
        ev.payload["status"] = static_cast<int>(status);
        IpcServer::instance().broadcast(ev);
    });

    Logger::instance().setSink([](const LogEntry& e) {
        using namespace hl::ipc;
        Message ev;
        ev.type = msg::kLogCreated;
        ev.payload = modeljson::logEntryToJson(e);
        IpcServer::instance().broadcast(ev);
    });
}

} // namespace daemonipc
} // namespace hl
