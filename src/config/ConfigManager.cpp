#include "ConfigManager.h"
#include "ModelJson.h"
#include "Json.h"
#include "Utils.h"
#include "Logger.h"
#include "MatchPattern.h"
#include <fstream>
#include <iterator>
#include <sstream>
#include <filesystem>
#include <algorithm>
#include <unordered_map>

namespace fs = std::filesystem;
using hl::json::Json;

namespace hl {
namespace {

// 递归校验条件树中的正则模式：非法模式降级为「不限」（空 pattern），
// 避免一条坏正则让规则永远失配或拖垮后台。返回修正条数。
int SanitizeRegexPatterns(ConditionGroup& g) {
    int fixed = 0;
    for (auto& node : g.children) {
        if (node.isGroup) {
            fixed += SanitizeRegexPatterns(node.group);
            continue;
        }
        // 事件源条件的匹配模式（进程名 / 窗口标题 / 窗口类名）同样需要正则校验。
        for (MatchPattern* p : { &node.name, &node.property, &node.ssid,
                                 &node.source.process, &node.source.windowTitle, &node.source.windowClass }) {
            const std::wstring err = matcher::Validate(*p);
            if (!err.empty()) {
                HL_LOG(1, EventType::Warning, L"", L"", L"Config migration",
                       L"Invalid regex downgraded to unrestricted: " + p->pattern + L" (" + err + L"）");
                p->pattern.clear();
                ++fixed;
            }
        }
    }
    return fixed;
}

// 配置版本迁移（加载后、入内存前执行）。
// v1 → v2：exclusions / 类别属性匹配 / 设备属性快照均为新增字段，
// 旧配置按默认值解析即可；此处补齐的是「必须主动处理」的正则合法性校验，
// 并把版本号提升到当前版本（下次保存即落盘为 v2 格式）。
int MigrateConfig(Config& cfg) {
    int fixed = 0;
    if (cfg.version < 2) {
        for (auto& r : cfg.rules) {
            fixed += SanitizeRegexPatterns(r.conditions);
            fixed += SanitizeRegexPatterns(r.exclusions);
        }
        HL_LOG(2, EventType::Info, L"", L"", L"Config migration",
               L"v1 -> v2 done" + (fixed > 0
                   ? L" (fixed " + std::to_wstring(fixed) + L" invalid regex pattern(s))" : L""));
        cfg.version = 2;
    }
    if (cfg.version < 3) {
        // v2 → v3：事件源条件 / 动作链 / 场景均为新增字段，旧配置按默认值解析即可；
        // 这里只对事件源与设备条件的正则做一次兜底校验（旧配置没有事件源，通常无修正）。
        for (auto& r : cfg.rules) {
            fixed += SanitizeRegexPatterns(r.conditions);
            fixed += SanitizeRegexPatterns(r.exclusions);
        }
        HL_LOG(2, EventType::Info, L"", L"", L"Config migration", L"v2 -> v3 done");
        cfg.version = 3;
    }
    return fixed;
}

// 无法解析的配置文件另存副本，保留用户原始内容。
// 返回副本路径；复制失败时返回空串（不阻断主流程）。
std::wstring PreserveUnparsableConfig(const std::wstring& path) {
    try {
        // 时间戳后缀：同一份坏配置反复触发时不会互相覆盖，
        // 也不会与既有的 .bak 轮转文件混淆。
        SYSTEMTIME st{};
        GetLocalTime(&st);
        wchar_t stamp[32];
        swprintf(stamp, 32, L"%04d%02d%02d-%02d%02d%02d",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        const std::wstring dest = path + L".corrupt-" + stamp;
        std::error_code ec;
        fs::copy_file(path, dest, fs::copy_options::overwrite_existing, ec);
        if (ec) return {};
        return dest;
    } catch (...) {
        return {};
    }
}

// 读取并解析一份配置文件，执行与 load() 相同的版本迁移。
// 成功返回 true，migrationFixed 输出迁移修正条数；失败返回 false 并填充 err。
bool ReadConfigFile(const std::wstring& path, Config& out, std::wstring& err,
                    int* migrationFixed = nullptr) {
    if (migrationFixed) *migrationFixed = 0;
    // 用 ReadTextFileUtf8 而不是直接读字节流：用户手工编辑的配置文件可能带 BOM
    // 或存成 UTF-16，这些都会让 JSON 解析失败，而解析失败的后果是
    // 「全部规则与设置被重置为默认值」—— 用户只是换了个编辑器就丢掉配置。
    std::string text;
    if (!utils::ReadTextFileUtf8(path, text, err)) return false;
    if (!ConfigManager::deserialize(text, out, err)) {
        err = L"Config validation failed: " + err;
        return false;
    }
    if (migrationFixed) *migrationFixed = ConfigManager::ApplyMigrations(out);
    else ConfigManager::ApplyMigrations(out);
    return true;
}

// 设置字段名（JSON 键）→ 人可读标签，用于导入差异展示。
const wchar_t* SettingLabel(const std::string& key) {
    static const std::unordered_map<std::string, const wchar_t*> kLabels = {
        {"start_with_windows", L"Start with Windows"},
        {"minimize_to_tray", L"Minimize to tray on startup"},
        {"close_to_tray", L"Minimize to tray on close"},
        {"theme", L"Theme"},
        {"language", L"Language"},
        {"enable_logging", L"Enable logging"},
        {"log_level", L"Log level"},
        {"log_retention_days", L"Log retention days"},
        {"log_max_file_size_kb", L"Max log file size (KB)"},
        {"log_directory", L"Log directory"},
        {"usb_debounce_ms", L"USB debounce (ms)"},
        {"bluetooth_debounce_ms", L"Bluetooth debounce (ms)"},
        {"display_debounce_ms", L"Display debounce (ms)"},
        {"pnp_debounce_ms", L"PnP debounce (ms)"},
        {"network_debounce_ms", L"Network debounce (ms)"},
        {"state_stable_count", L"State stable count"},
        {"duplicate_suppress_ms", L"Duplicate suppression (ms)"},
    };
    auto it = kLabels.find(key);
    return it == kLabels.end() ? nullptr : it->second;
}

} // namespace

// 公开入口：供单测与导入路径直接复用迁移逻辑
int ConfigManager::ApplyMigrations(Config& cfg) {
    return MigrateConfig(cfg);
}

static const int kCurrentVersion = 3;

ConfigManager& ConfigManager::instance() {
    static ConfigManager inst;
    return inst;
}

std::wstring ConfigManager::configDir() {
    // 环境变量优先：真机验收脚本用它把配置隔离到临时档案目录，
    // 避免污染用户真实配置。
    wchar_t buf[1024]{};
    DWORD n = GetEnvironmentVariableW(L"HL_CONFIG_DIR", buf, 1024);
    if (n > 0 && n < 1024) {
        std::wstring dir(buf, n);
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
        if (!dir.empty()) return dir;
    }
    return utils::GetModuleDir() + L"\\config";
}

std::wstring ConfigManager::configPath() const {
    return configDir() + L"\\rules.json";
}

void ConfigManager::resetToDefault() {
    std::lock_guard<std::mutex> lk(mu_);
    Config c;
    // 与 Settings 结构体默认值、UI「恢复默认」保持单一口径：
    // 原先这里残留老版本默认值（minimizeToTrayOnStart/enableLogging=true、
    // logRetentionDays=30），导致「配置文件损坏时重置」与「设置页恢复默认」
    // 得到两套完全不同的默认配置。
    c.version = kCurrentVersion;
    c.settings = Settings{};
    config_ = c;
}

bool ConfigManager::load(std::wstring& err) {
    std::wstring path = configPath();
    // 默认配置优先级：配置目录内的 rules.default.json > 程序目录内的同名文件。
    std::wstring defaultInDir = configDir() + L"\\rules.default.json";
    std::wstring moduleDefault = utils::GetModuleDir() + L"\\config\\rules.default.json";
    std::wstring target;
    if (utils::FileExists(path)) target = path;
    else if (utils::FileExists(defaultInDir)) target = defaultInDir;
    else target = moduleDefault;
    if (!utils::FileExists(target)) {
        resetToDefault();
        err = L"Config file not found; using default config";
        return false;
    }
    Config parsed;
    // 读取 + 反序列化 + 版本迁移（v1 -> v2 等）统一走 ReadConfigFile，
    // 与 importFrom / previewFile / validateFile 保持单一解析语义。
    if (!ReadConfigFile(target, parsed, err)) {
        // 解析失败绝不能「静默重置」：默认配置会被写回 rules.json，
        // 用户手工编辑出来的规则就这样被彻底覆盖，且当时毫无提示。
        // 这里先把无法解析的原文件另存一份（带时间戳，保留用户原始内容），
        // 再退回默认配置运行；损坏副本路径随错误信息一起报出来，便于找回。
        const std::wstring kept = PreserveUnparsableConfig(target);
        resetToDefault();
        err = L"Invalid config file: " + err;
        if (!kept.empty()) err += L" (original preserved as: " + kept + L")";
        HL_LOG(0, EventType::Error, L"", L"", L"Config load failed",
               err);
        return false;
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        config_ = parsed;
    }
    return true;
}

bool ConfigManager::save(std::wstring& err) const {
    std::string json;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!serialize(config_, json)) { err = L"Config serialization failed"; return false; }
    }
    std::wstring path = configPath();
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);

    // 内容未变直接返回：设置保存、规则开关、设备元数据等都会触发 save，
    // 若每次都无条件轮转备份，3 份历史备份很快被无意义的重复保存挤掉，
    // 反而削弱误操作后的恢复能力（也省去无谓的磁盘写入）。
    {
        std::ifstream ifs(utils::WideToUtf8(path), std::ios::binary);
        if (ifs.is_open()) {
            const std::string existing((std::istreambuf_iterator<char>(ifs)),
                                       std::istreambuf_iterator<char>());
            if (existing == json) return true;
        }
    }

    // 备份轮转：.bak.3 <- .bak.2 <- .bak.1 <- .bak <- 当前 rules.json。
    // 保留最近 3 份，避免一次误保存把唯一可恢复的备份覆盖掉。
    // fs::rename 在 Windows 上目标已存在时会失败（不覆盖），旧实现因此永远停在
    // 第一份 .bak.3、.bak.1/.bak.2 从不更新；改用 MoveFileExW 原子覆盖。
    for (int i = 3; i >= 1; --i) {
        const std::wstring src = (i == 1) ? (path + L".bak") : (path + L".bak." + std::to_wstring(i - 1));
        const std::wstring dst = path + L".bak." + std::to_wstring(i);
        ec.clear();
        if (!fs::exists(src, ec)) continue;
        if (!::MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
            err = L"Failed to rotate config backup: " + std::to_wstring(::GetLastError());
            return false;
        }
    }
    // 备份现有有效配置
    ec.clear();
    if (utils::FileExists(path)) {
        fs::copy_file(path, path + L".bak", fs::copy_options::overwrite_existing, ec);
    }
    // 原子写入：写临时文件后替换
    std::wstring tmp = path + L".tmp";
    {
        std::ofstream ofs(utils::WideToUtf8(tmp), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) { err = L"Cannot write temp config file: " + tmp; return false; }
        ofs << json;
        ofs.flush();
        if (!ofs.good()) { err = L"Error writing config file"; return false; }
    }
    // 原子替换：Win32 MoveFileExW 在同卷上原子覆盖目标（rename 在目标存在时会失败，
    // 旧实现先 remove 再 rename 会在两者之间留下短暂的无配置窗口，第二次失败即丢配置）。
    if (!::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        err = L"Failed to replace config file: " + std::to_wstring(::GetLastError());
        return false;   // 失败时保留 .bak 与 .tmp，不删除现有 rules.json
    }
    return true;
}

bool ConfigManager::importFrom(const std::wstring& path, std::wstring& err) {
    Config parsed;
    // 与 load() 一致：导入低版本配置也必须执行迁移（非法正则降级、版本号升级）。
    if (!ReadConfigFile(path, parsed, err)) return false;
    Config previous;
    {
        std::lock_guard<std::mutex> lk(mu_);
        previous = config_;
        config_ = parsed;
    }
    // 导入即落盘：配置导入/备份还原必须持久化，不能只改内存等下一次保存。
    // 写盘失败同样回滚内存，避免界面报「导入失败」却已切到导入的配置。
    if (!save(err)) {
        std::lock_guard<std::mutex> lk(mu_);
        config_ = std::move(previous);
        return false;
    }
    notifyChanged();
    return true;
}

// 只读对比当前配置与待导入配置，生成人可读的差异摘要（不修改任何状态）。
static ConfigPreview BuildPreview(const Config& current, const Config& imported, int migrationFixed) {
    ConfigPreview out;
    out.version = imported.version;
    out.currentRuleCount = static_cast<int>(current.rules.size());
    out.importedRuleCount = static_cast<int>(imported.rules.size());
    out.currentMetaCount = static_cast<int>(current.deviceMetas.size());
    out.importedMetaCount = static_cast<int>(imported.deviceMetas.size());

    std::unordered_map<std::wstring, const RuleConfig*> byId;
    byId.reserve(imported.rules.size() * 2 + 1);
    for (const auto& r : imported.rules) byId.emplace(r.id, &r);
    for (const auto& r : current.rules) {
        auto it = byId.find(r.id);
        if (it == byId.end()) {
            ++out.removedRules;
            out.ruleChanges.push_back(L"- removed rule \"" + r.name + L"\"");
        } else {
            const bool same = modeljson::ruleToJson(r).dump() ==
                              modeljson::ruleToJson(*it->second).dump();
            if (!same) {
                ++out.changedRules;
                out.ruleChanges.push_back(L"~ modified rule \"" + r.name + L"\"");
            }
            byId.erase(it);
        }
    }
    // 剩余的是导入文件里新增的规则
    for (const auto& kv : byId) {
        ++out.addedRules;
        out.ruleChanges.push_back(L"+ added rule \"" + kv.second->name + L"\"");
    }

    const Json curSettings = modeljson::settingsToJson(current.settings);
    const Json impSettings = modeljson::settingsToJson(imported.settings);
    for (const auto& kv : impSettings.asObject()) {
        if (!curSettings.contains(kv.first) || curSettings[kv.first].dump() != kv.second.dump()) {
            ++out.changedSettings;
            const wchar_t* label = SettingLabel(kv.first);
            const std::wstring name = label ? std::wstring(label)
                                            : utils::Utf8ToWide(kv.first);
            const std::wstring oldVal = curSettings.contains(kv.first)
                ? utils::Utf8ToWide(curSettings[kv.first].dump()) : L" (default)";
            const std::wstring newVal = utils::Utf8ToWide(kv.second.dump());
            out.settingChanges.push_back(name + L"：" + oldVal + L" → " + newVal);
        }
    }
    if (migrationFixed > 0) {
        out.warnings.push_back(L"Legacy config auto-fixed " + std::to_wstring(migrationFixed) +
                               L" invalid regex pattern(s)");
    }
    return out;
}

bool ConfigManager::previewFile(const std::wstring& path, ConfigPreview& out, std::wstring& err) {
    Config parsed;
    int fixed = 0;
    if (!ReadConfigFile(path, parsed, err, &fixed)) return false;
    out = BuildPreview(instance().snapshot(), parsed, fixed);
    err.clear();
    return true;
}

bool ConfigManager::validateFile(const std::wstring& path, ConfigValidation& out, std::wstring& err) {
    const std::wstring target = path.empty() ? instance().configPath() : path;
    Config parsed;
    int fixed = 0;
    out = ConfigValidation{};
    if (!ReadConfigFile(target, parsed, err, &fixed)) {
        out.errors.push_back(err);
        return false;
    }
    out.valid = true;
    out.version = parsed.version;
    out.ruleCount = static_cast<int>(parsed.rules.size());
    out.metaCount = static_cast<int>(parsed.deviceMetas.size());
    if (fixed > 0) out.warnings.push_back(L"Auto-fixed " + std::to_wstring(fixed) + L" invalid regex pattern(s)");
    return true;
}

bool ConfigManager::exportTo(const std::wstring& path, std::wstring& err) const {
    std::string json;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!serialize(config_, json)) { err = L"Config serialization failed"; return false; }
    }
    std::ofstream ofs(utils::WideToUtf8(path), std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) { err = L"Cannot write export file"; return false; }
    ofs << json;
    ofs.flush();
    if (!ofs.good()) { err = L"Error writing export file"; return false; }
    return true;
}

void ConfigManager::notifyChanged() {
    auto cb = onChanged_;
    if (!cb) return;
    // 回调在读配置期间，别的会话线程可能已经再次 mutate → 传一份加锁快照，
    // 而不是 config_ 的引用（否则回调里遍历 rules 时会踩到原地修改）。
    Config snap;
    {
        std::lock_guard<std::mutex> lk(mu_);
        snap = config_;
    }
    cb(snap);
}

bool ConfigManager::applySettings(const Settings& settings, std::wstring& err) {
    Settings previous;
    {
        std::lock_guard<std::mutex> lk(mu_);
        previous = config_.settings;
        config_.settings = settings;
    }
    if (!save(err)) {
        // 写盘失败必须把内存状态也还原：否则 UI 显示"保存失败"，
        // 但 get-settings / 设置页重新加载时却读到未落盘的新值。
        {
            std::lock_guard<std::mutex> lk(mu_);
            config_.settings = previous;
        }
        return false;
    }
    notifyChanged();
    return true;
}

bool ConfigManager::mutateRules(const std::function<bool(std::vector<RuleConfig>&)>& fn,
                                std::wstring& err) {
    // fn 返回 false 表示业务校验失败（err 由 fn 填充），不落盘不通知
    std::vector<RuleConfig> backup;
    {
        std::lock_guard<std::mutex> lk(mu_);
        backup = config_.rules;
        if (!fn(config_.rules)) return false;
    }
    if (!save(err)) {
        // 与 applySettings 同理：写盘失败必须回滚内存，否则界面报「保存失败」，
        // 下一次任意成功保存却会把这次失败的改动一并落盘。
        std::lock_guard<std::mutex> lk(mu_);
        config_.rules = std::move(backup);
        return false;
    }
    notifyChanged();
    return true;
}

bool ConfigManager::mutateDeviceMetas(const std::function<bool(std::vector<DeviceMeta>&)>& fn,
                                      std::wstring& err) {
    std::vector<DeviceMeta> backup;
    {
        std::lock_guard<std::mutex> lk(mu_);
        backup = config_.deviceMetas;
        if (!fn(config_.deviceMetas)) return false;
    }
    if (!save(err)) {
        std::lock_guard<std::mutex> lk(mu_);
        config_.deviceMetas = std::move(backup);
        return false;
    }
    notifyChanged();
    return true;
}

bool ConfigManager::mutateScenes(const std::function<bool(std::vector<SceneConfig>&)>& fn,
                                 std::wstring& err) {
    std::vector<SceneConfig> backup;
    {
        std::lock_guard<std::mutex> lk(mu_);
        backup = config_.scenes;
        if (!fn(config_.scenes)) return false;
    }
    if (!save(err)) {
        std::lock_guard<std::mutex> lk(mu_);
        config_.scenes = std::move(backup);
        return false;
    }
    notifyChanged();
    return true;
}
// ------------------------------------------------------------------ 序列化
// 字段映射统一由 modeljson 提供（ConfigManager 与 daemon IPC 数据面共用，
// 保证配置文件 JSON 与 IPC JSON 永不漂移）。

bool ConfigManager::serialize(const Config& cfg, std::string& outJson) {
    Json root = Json::object();
    root["version"] = cfg.version;
    root["settings"] = modeljson::settingsToJson(cfg.settings);
    Json rules = Json::array();
    for (const auto& r : cfg.rules) rules.push_back(modeljson::ruleToJson(r));
    root["rules"] = rules;
    Json metas = Json::array();
    for (const auto& m : cfg.deviceMetas) metas.push_back(modeljson::deviceMetaToJson(m));
    root["device_meta"] = metas;
    // v3：场景（模式）列表；旧配置缺失时为空数组，不影响 v2 兼容
    Json scenes = Json::array();
    for (const auto& s : cfg.scenes) scenes.push_back(modeljson::sceneToJson(s));
    root["scenes"] = scenes;
    outJson = root.dump(2);
    return true;
}

bool ConfigManager::deserialize(const std::string& jsonText, Config& out, std::wstring& err) {
    Json root;
    std::string parseErr;
    if (!Json::parse(jsonText, root, parseErr)) {
        err = utils::Utf8ToWide(parseErr);
        return false;
    }
    if (!root.isObject()) { err = L"Config root must be an object"; return false; }

    Config cfg;
    cfg.version = root["version"].asInt(1);
    if (cfg.version > kCurrentVersion) {
        err = L"Config version (" + std::to_wstring(cfg.version) + L") is newer than supported version (" +
              std::to_wstring(kCurrentVersion) + L")";
        return false;
    }
    // 向前兼容：旧版本缺失字段使用默认值（Config 构造函数已提供默认值）。

    modeljson::settingsFromJson(root["settings"], cfg.settings);

    const Json& rules = root["rules"];
    if (!rules.isNull() && !rules.isArray()) { err = L"rules must be an array"; return false; }
    if (rules.isArray()) {
        for (size_t i = 0; i < rules.size(); ++i) {
            const Json& rj = rules[i];
            if (!rj.isObject()) { err = L"Rule #" + std::to_wstring(i) + L" must be an object"; return false; }
            RuleConfig r;
            if (!modeljson::ruleFromJson(rj, r, err)) {
                return false;
            }
            if (r.id.empty()) r.id = L"rule_" + std::to_wstring(i);
            if (r.name.empty()) r.name = r.id;
            // 启动链中程序项的 id / path 补齐与校验（配置文件层的容错，IPC 层同样受益）
            size_t appIndex = 0;
            for (auto& it : r.startChain.items) {
                if (it.kind != ChainItemKind::Application) continue;
                if (it.app.id.empty()) it.app.id = r.id + L"_app_" + std::to_wstring(appIndex);
                if (it.app.path.empty()) {
                    err = L"Rule " + r.name + L" app " + it.app.name + L" missing path";
                    return false;
                }
                ++appIndex;
            }
            // 同一 ID 去重
            bool dup = false;
            for (const auto& existing : cfg.rules) if (existing.id == r.id) { dup = true; break; }
            if (!dup) cfg.rules.push_back(r);
        }
    }

    // 设备别名/分组：旧配置缺失该字段时保持为空，向前兼容。
    const Json& metas = root["device_meta"];
    if (!metas.isNull() && !metas.isArray()) { err = L"device_meta must be an array"; return false; }
    if (metas.isArray()) {
        for (size_t i = 0; i < metas.size(); ++i) {
            DeviceMeta m;
            if (!modeljson::deviceMetaFromJson(metas[i], m)) {
                err = L"Device meta #" + std::to_wstring(i) + L" missing device_id";
                return false;
            }
            // 同一设备只保留最后一条，避免重复项导致分组聚合重复计数。
            auto it = std::find_if(cfg.deviceMetas.begin(), cfg.deviceMetas.end(),
                [&](const DeviceMeta& x) { return x.deviceId == m.deviceId; });
            if (it != cfg.deviceMetas.end()) *it = m;
            else cfg.deviceMetas.push_back(m);
        }
    }

    // 场景（v3）：旧配置缺失该字段 → 空列表，向前兼容。
    const Json& scenes = root["scenes"];
    if (!scenes.isNull() && !scenes.isArray()) { err = L"scenes must be an array"; return false; }
    if (scenes.isArray()) {
        for (size_t i = 0; i < scenes.size(); ++i) {
            SceneConfig s;
            std::wstring serr;
            if (!modeljson::sceneFromJson(scenes[i], s, serr)) {
                err = L"Scene #" + std::to_wstring(i) + L": " + serr;
                return false;
            }
            if (s.id.empty()) s.id = L"scene_" + std::to_wstring(i);
            if (s.name.empty()) s.name = s.id;
            // 同一场景 Id 去重：后者覆盖前者（与 device_meta 一致）
            auto it = std::find_if(cfg.scenes.begin(), cfg.scenes.end(),
                [&](const SceneConfig& x) { return x.id == s.id; });
            if (it != cfg.scenes.end()) *it = s;
            else cfg.scenes.push_back(s);
        }
    }

    out = cfg;
    err.clear();
    return true;
}

} // namespace hl
