#include "ExecutionHistory.h"
#include "Logger.h"
#include "ConfigManager.h"
#include "Utils.h"
#include "../config/ModelJson.h"
#include <fstream>
#include <filesystem>

namespace fs = std::filesystem;
namespace hl {

ExecutionHistory& ExecutionHistory::instance() {
    static ExecutionHistory inst;
    return inst;
}

// 按 Id 反查规则显示名；查不到（规则已删除/草稿）回退 Id 本身。
// 第 6 轮 A：用窄快照按 Id 直查，不再为此深拷贝整份配置。
static std::wstring RuleNameForId(const std::wstring& ruleId) {
    if (ruleId.empty()) return L"";
    const std::wstring name = ConfigManager::instance().ruleNameById(ruleId);
    return name.empty() ? ruleId : name;
}

std::wstring FormatExecutionRecord(const ExecutionRecord& r) {
    // 单行 JSON：复用 logEntryToJson 的字段命名习惯，加 success 布尔与事件形态。
    json::Json j = json::Json::object();
    j["time_ms"] = modeljson::timeToJson(r.time);
    j["rule_id"] = utils::WideToUtf8(r.ruleId);
    j["rule_name"] = utils::WideToUtf8(r.ruleName);
    j["event_kind"] = utils::WideToUtf8(r.eventKind);
    j["action"] = utils::WideToUtf8(r.action);
    j["success"] = r.success;
    j["detail"] = utils::WideToUtf8(r.detail);
    return utils::Utf8ToWide(j.dump());
}

// 严格解析 YYYYMMDD：非 8 位数字或非法月日返回 false，绝不抛异常。
// 历史文件名来自日志目录，可能混入手工改名/损坏文件；原实现用 std::stoll
// 直接解析会在 daemon 启动清理时抛未捕获异常并导致进程崩溃。
static bool ParseDateStamp(const std::wstring& s, int& y, unsigned& m, unsigned& d) {
    if (s.size() != 8) return false;
    int digits[8];
    for (int i = 0; i < 8; ++i) {
        if (s[i] < L'0' || s[i] > L'9') return false;
        digits[i] = s[i] - L'0';
    }
    y = digits[0] * 1000 + digits[1] * 100 + digits[2] * 10 + digits[3];
    m = static_cast<unsigned>(digits[4] * 10 + digits[5]);
    d = static_cast<unsigned>(digits[6] * 10 + digits[7]);
    return y >= 1970 && y <= 9999 && m >= 1 && m <= 12 && d >= 1 && d <= 31;
}

// 公历日期 → 距 1970-01-01 的天数（Howard Hinnant days_from_civil，纯整数、无 DST 误差）。
static long long DaysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const long long era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<long long>(doe) - 719468;
}

bool IsHistoryFileExpired(const std::wstring& fileName, const std::wstring& todayStamp, int retentionDays) {
    // 文件名形如 execution-history-YYYYMMDD.jsonl；0 = 永不过期。
    if (retentionDays <= 0) return false;
    const std::wstring prefix = L"execution-history-";
    const std::wstring suffix = L".jsonl";
    if (fileName.length() < prefix.length() + 8 + suffix.length()) return false;
    if (fileName.compare(0, prefix.length(), prefix) != 0) return false;
    if (fileName.compare(fileName.length() - suffix.length(), suffix.length(), suffix) != 0) return false;
    // 带轮转序号的文件（-001.jsonl）中间不是 8 位日期，安全跳过而非崩溃。
    const std::wstring stamp = fileName.substr(prefix.length(), 8);
    int fy, ty;
    unsigned fm, fd, tm, td;
    if (!ParseDateStamp(stamp, fy, fm, fd) || !ParseDateStamp(todayStamp, ty, tm, td)) return false;
    // 真实日历天数差：原 YYYY*10000+MM*100+DD 近似在跨月时会把 1 天前算成 70 天，
    // 例如 02-01 相对 01-31，导致误删保留期内的历史文件。
    const long long diff = DaysFromCivil(ty, tm, td) - DaysFromCivil(fy, fm, fd);
    return diff > retentionDays;
}

void ExecutionHistory::initialize(const std::wstring& directory, int retentionDays, int maxFileSizeKb) {
    std::lock_guard<std::mutex> lk(mu_);
    if (initialized_) return;
    dir_ = directory.empty() ? (utils::GetModuleDir() + L"\\logs") : directory;
    retentionDays_ = retentionDays;
    maxFileSizeKb_.store(maxFileSizeKb > 0 ? maxFileSizeKb : 0);
    std::error_code ec;
    fs::create_directories(dir_, ec);
    rotateIfNeeded(LogDateStamp(Clock::now()));
    initialized_ = true;
    running_.store(true);
    thread_ = std::thread([this] { threadLoop(); });
}

void ExecutionHistory::applySettings(const std::wstring& directory, int retentionDays, int maxFileSizeKb) {
    std::lock_guard<std::mutex> lk(mu_);
    retentionDays_ = retentionDays;
    maxFileSizeKb_.store(maxFileSizeKb > 0 ? maxFileSizeKb : 0);
    const std::wstring dir = directory.empty() ? (utils::GetModuleDir() + L"\\logs") : directory;
    if (initialized_ && dir != dir_) {
        dir_ = dir;
        std::error_code ec;
        fs::create_directories(dir_, ec);
        rotateIfNeeded(LogDateStamp(Clock::now()));
    }
}

void ExecutionHistory::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_.exchange(false)) return;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void ExecutionHistory::record(const ExecutionRecord& r) {
    ExecutionRecord full = r;
    if (full.ruleName.empty() && !full.ruleId.empty()) {
        full.ruleName = RuleNameForId(full.ruleId);   // 未带名时反查（snapshot 自带锁）
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (history_.size() >= kHistoryMax) history_.pop_front();
        history_.push_back(full);
        if (running_.load()) queue_.push(full);
    }
    cv_.notify_one();
}

std::vector<ExecutionRecord> ExecutionHistory::recent(size_t count) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (count == 0) return {};
    if (count >= history_.size()) return std::vector<ExecutionRecord>(history_.begin(), history_.end());
    return std::vector<ExecutionRecord>(history_.end() - static_cast<std::ptrdiff_t>(count), history_.end());
}

void ExecutionHistory::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    history_.clear();
}

void ExecutionHistory::threadLoop() {
    std::vector<ExecutionRecord> batch;
    for (;;) {
        {
            std::unique_lock<std::mutex> lk(mu_);
            cv_.wait(lk, [this] { return !queue_.empty() || !running_.load(); });
            while (!queue_.empty() && batch.size() < 64) {
                batch.push_back(queue_.front());
                queue_.pop();
            }
            if (batch.empty() && !running_.load()) break;
        }
        if (!batch.empty()) {
            flushBatch(batch);
            batch.clear();
        }
    }
    // 退出前清空剩余
    while (true) {
        std::vector<ExecutionRecord> rest;
        {
            std::lock_guard<std::mutex> lk(mu_);
            while (!queue_.empty()) { rest.push_back(queue_.front()); queue_.pop(); }
        }
        if (rest.empty()) break;
        flushBatch(rest);
    }
}

void ExecutionHistory::rotateIfNeeded(const std::wstring& dateStamp) {
    currentFile_ = dir_ + L"\\execution-history-" + dateStamp + L".jsonl";
    // 清理过期历史文件；只处理本程序自己的历史文件，避免误删同目录其它文件。
    if (retentionDays_ <= 0) return;
    std::error_code ec;
    const std::wstring today = LogDateStamp(Clock::now());
    for (const auto& entry : fs::directory_iterator(dir_, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(L"execution-history-", 0) != 0) continue;
        if (IsHistoryFileExpired(name, today, retentionDays_)) fs::remove(entry.path(), ec);
    }
}

void ExecutionHistory::flushBatch(const std::vector<ExecutionRecord>& batch) {
    if (batch.empty()) return;
    // 设置热更新可能在 IPC 会话线程改 dir_/currentFile_，这里只在锁内取快照，
    // 文件 IO 全部在锁外执行（与 Logger::flushBatch 相同的并发纪律）。
    std::wstring dir, currentFile;
    int kb;
    {
        std::lock_guard<std::mutex> lk(mu_);
        dir = dir_;
        currentFile = currentFile_;
        kb = maxFileSizeKb_.load();
    }
    if (currentFile.empty()) return;
    // 检测跨天：换到当天主文件
    const std::wstring stamp = LogDateStamp(batch.front().time);
    const std::wstring want = dir + L"\\execution-history-" + stamp + L".jsonl";
    if (want != currentFile) {
        currentFile = want;
        std::lock_guard<std::mutex> lk(mu_);
        if (dir == dir_) currentFile_ = currentFile;
    }

    std::wstring lines;
    for (const auto& r : batch) lines += FormatExecutionRecord(r) + L"\r\n";
    const size_t approxBytes = lines.size() * 4;   // UTF-8 最坏 4 字节/宽字符
    if (kb > 0) {
        // 复用 Logger 的按大小轮转（序号后缀不同：-001.jsonl 递增）
        std::wstring rotated = currentFile;
        std::error_code ec;
        const size_t sz = fs::file_size(currentFile, ec);
        if (!ec && sz > 0 && sz + approxBytes > static_cast<size_t>(kb) * 1024) {
            for (int i = 1; i <= 999; ++i) {
                wchar_t suffix[16];
                swprintf_s(suffix, L"-%03d.jsonl", i);
                const std::wstring cand = dir + L"\\execution-history-" + stamp + suffix;
                ec.clear();
                if (!fs::exists(cand, ec)) { rotated = cand; break; }
                if (i == 999) { fs::remove(cand, ec); rotated = cand; }
            }
            ec.clear();
            fs::rename(currentFile, rotated, ec);
            {
                std::lock_guard<std::mutex> lk(mu_);
                if (dir == dir_) currentFile_ = currentFile;   // 指回当天主文件
            }
        }
    }

    std::ofstream ofs(utils::WideToUtf8(currentFile), std::ios::app | std::ios::binary);
    if (!ofs.is_open()) return;
    ofs << utils::WideToUtf8(lines);
}

} // namespace hl
