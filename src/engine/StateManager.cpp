#include "StateManager.h"
#include "ExecutionHistory.h"
#include "Utils.h"
#include "Json.h"
#include <fstream>
#include <filesystem>

namespace fs = std::filesystem;

namespace hl {

using json::Json;

StateManager& StateManager::instance() {
    static StateManager inst;
    return inst;
}

// ---------------------------------------------------------------- 持久化（R4）

void StateManager::setPersistDirectory(const std::wstring& dir) {
    std::lock_guard<std::mutex> lk(mu_);
    persistDir_ = dir;
}

std::wstring StateManager::persistFile() const {
    std::lock_guard<std::mutex> lk(mu_);
    if (persistDir_.empty()) return {};
    return persistDir_ + L"\\runtime-state.json";
}

int StateManager::loadFromDisk() {
    std::wstring file;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (persistDir_.empty()) return 0;
        file = persistDir_ + L"\\runtime-state.json";
    }
    std::string text;
    std::wstring err;
    if (!utils::ReadTextFileUtf8(file, text, err)) return 0;
    Json root;
    std::string parseErr;
    if (!Json::parse(text, root, parseErr) || !root.isObject()) return 0;

    std::unordered_map<std::wstring, RuleRuntimeState> states;
    std::unordered_map<std::wstring, uint64_t> triggers;
    {
        const Json& arr = root["rules"];
        if (arr.isArray()) {
            for (size_t i = 0; i < arr.size(); ++i) {
                const Json& j = arr[i];
                if (!j.isObject()) continue;
                const std::wstring id = utils::Utf8ToWide(j["id"].asString(""));
                if (id.empty()) continue;
                RuleRuntimeState s;
                s.status = static_cast<RuleStatus>(j["status"].asInt(0));
                s.lastResultSuccess = j["last_result_success"].asBool(false);
                s.lastResultMessage = utils::Utf8ToWide(j["last_result_message"].asString(""));
                const auto ms = static_cast<long long>(j["last_executed_ms"].asDouble(0.0));
                s.lastExecuted = TimePoint(std::chrono::milliseconds(ms));
                s.executeCount = j["execute_count"].asInt(0);
                states[id] = s;
                triggers[id] = static_cast<uint64_t>(j["trigger_count"].asDouble(0.0));
            }
        }
    }
    std::lock_guard<std::mutex> lk(mu_);
    states_ = std::move(states);
    triggerCounts_ = std::move(triggers);
    if (root.contains("paused")) paused_ = root["paused"].asBool(paused_);
    // 计数：返回恢复的规则条数
    return static_cast<int>(states_.size());
}

void StateManager::saveToDisk() const {
    std::wstring file;
    Json root = Json::object();
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (persistDir_.empty()) return;
        file = persistDir_ + L"\\runtime-state.json";
        root["version"] = 1;
        root["paused"] = paused_;
        Json arr = Json::array();
        // 合并 states_ 与 triggerCounts_ 的键（triggerCounts_ 可能有独立条目）
        std::unordered_map<std::wstring, bool> seen;
        for (const auto& kv : states_) {
            const auto& id = kv.first;
            const auto& s = kv.second;
            Json j = Json::object();
            j["id"] = utils::WideToUtf8(id);
            j["status"] = static_cast<int>(s.status);
            j["last_result_success"] = s.lastResultSuccess;
            j["last_result_message"] = utils::WideToUtf8(s.lastResultMessage);
            j["last_executed_ms"] = static_cast<double>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    s.lastExecuted.time_since_epoch()).count());
            j["execute_count"] = s.executeCount;
            auto tc = triggerCounts_.find(id);
            j["trigger_count"] = static_cast<double>(tc == triggerCounts_.end() ? 0 : tc->second);
            arr.push_back(j);
            seen[id] = true;
        }
        for (const auto& kv : triggerCounts_) {
            if (seen.count(kv.first)) continue;
            Json j = Json::object();
            j["id"] = utils::WideToUtf8(kv.first);
            j["status"] = 0;
            j["last_result_success"] = false;
            j["last_result_message"] = "";
            j["last_executed_ms"] = 0.0;
            j["execute_count"] = 0;
            j["trigger_count"] = static_cast<double>(kv.second);
            arr.push_back(j);
        }
        root["rules"] = arr;
    }
    // 锁外写盘（原子替换：tmp + rename，避免写一半被读到）
    std::error_code ec;
    fs::create_directories(persistDir_, ec);
    const std::wstring tmp = file + L".tmp";
    {
        std::ofstream ofs(utils::WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) return;
        ofs << root.dump(1);
    }
    fs::rename(tmp, file, ec);
    if (ec) {
        // rename 失败（Windows 上目标存在时可能需先删）：回退为先删再改名
        std::error_code ec2;
        fs::remove(file, ec2);
        fs::rename(tmp, file, ec2);
    }
}

// ---------------------------------------------------------------- 状态 API

RuleRuntimeState StateManager::state(const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = states_.find(ruleId);
    return it == states_.end() ? RuleRuntimeState{} : it->second;
}

void StateManager::update(const std::wstring& ruleId, const RuleRuntimeState& state) {
    std::lock_guard<std::mutex> lk(mu_);
    states_[ruleId] = state;
}

void StateManager::setMonitoringPaused(bool p) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        paused_ = p;
    }
    saveToDisk();
}

void StateManager::setStatus(const std::wstring& ruleId, RuleStatus status) {
    std::lock_guard<std::mutex> lk(mu_);
    states_[ruleId].status = status;
}

void StateManager::setResult(const std::wstring& ruleId, bool success, const std::wstring& message,
                             const std::wstring& action) {
    ResultObserver observer;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto& s = states_[ruleId];
        s.lastResultSuccess = success;
        s.lastResultMessage = message;
        s.lastExecuted = utils::Now();
        ++s.executeCount;
        observer = resultObserver_;
    }
    if (observer) {
        try { observer(ruleId, success, message, action); } catch (...) { /* 观察者异常不得影响引擎 */ }
    }
    // 结构化执行历史（尽力而为，失败不影响引擎）：
    // setResult 是引擎全部动作结果的汇聚点，在此伴随写入可覆盖启动程序、
    // 动作链、服务动作、断开策略等所有成功/失败路径，无需逐调用点插桩。
    // 规则名由执行历史内部按 Id 反查（本类不依赖 ConfigManager，避免环）。
    ExecutionRecord rec;
    rec.time = utils::Now();
    rec.ruleId = ruleId;
    rec.action = action;
    rec.eventKind = L"action.result";
    rec.success = success;
    rec.detail = message;
    ExecutionHistory::instance().record(rec);
    // R4：结果变化落盘（文件很小，调用频度低；写失败静默）
    saveToDisk();
}

void StateManager::setResultObserver(ResultObserver cb) {
    std::lock_guard<std::mutex> lk(mu_);
    resultObserver_ = std::move(cb);
}

void StateManager::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    states_.clear();
    triggerCounts_.clear();
}

// ---------------------------------------------------------------- 触发计数

uint64_t StateManager::triggerCount(const std::wstring& ruleId) const {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = triggerCounts_.find(ruleId);
    return it == triggerCounts_.end() ? 0 : it->second;
}

void StateManager::setTriggerCount(const std::wstring& ruleId, uint64_t count) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        triggerCounts_[ruleId] = count;
    }
    saveToDisk();
}

void StateManager::bumpTriggerCount(const std::wstring& ruleId) {
    {
        std::lock_guard<std::mutex> lk(mu_);
        ++triggerCounts_[ruleId];
    }
    saveToDisk();
}

void StateManager::clearTriggerCounts() {
    std::lock_guard<std::mutex> lk(mu_);
    triggerCounts_.clear();
}

} // namespace hl
