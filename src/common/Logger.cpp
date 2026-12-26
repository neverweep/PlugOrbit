#include "Logger.h"
#include "Utils.h"
#include <fstream>
#include <filesystem>
#include <algorithm>

namespace fs = std::filesystem;
namespace hl {

Logger& Logger::instance() {
    static Logger inst;
    return inst;
}

std::wstring LogDateStamp(const TimePoint& t) {
    const auto tt = Clock::to_time_t(t);
    std::tm tm{};
    localtime_s(&tm, &tt);
    wchar_t name[32];
    swprintf_s(name, L"%04d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return name;
}

std::wstring FormatLogLine(const LogEntry& e) {
    std::wstring line = L"[" + utils::FormatTime(e.time) + L"] [" + std::to_wstring(e.level) + L"] ";
    switch (e.type) {
    case EventType::DeviceArrival: line += L"[DEV-IN] "; break;
    case EventType::DeviceRemove: line += L"[DEV-OUT] "; break;
    case EventType::VolumeMounted: line += L"[VOL-IN] "; break;
    case EventType::VolumeUnmounted: line += L"[VOL-OUT] "; break;
    case EventType::NetworkConnected: line += L"[NET-IN] "; break;
    case EventType::NetworkDisconnected: line += L"[NET-OUT] "; break;
    case EventType::SsidChanged: line += L"[SSID] "; break;
    case EventType::DeviceEnabled: line += L"[DEV-ON] "; break;
    case EventType::DeviceDisabled: line += L"[DEV-OFF] "; break;
    case EventType::RuleTriggered: line += L"[RULE] "; break;
    case EventType::AppLaunched: line += L"[LAUNCH] "; break;
    case EventType::AppLaunchFailed: line += L"[LAUNCH-FAIL] "; break;
    case EventType::Error: line += L"[ERROR] "; break;
    case EventType::Warning: line += L"[WARN] "; break;
    default: line += L"[INFO] "; break;
    }
    if (!e.device.empty()) line += L"dev=" + e.device + L" ";
    if (!e.rule.empty()) line += L"rule=" + e.rule + L" ";
    if (!e.action.empty()) line += L"action=" + e.action + L" ";
    if (!e.result.empty()) line += L"result=" + e.result;
    return line;
}

bool RotateLogFileIfNeeded(const std::wstring& dir, std::wstring& currentFile,
                           size_t maxBytes, const std::wstring& dateStamp,
                           size_t incomingBytes) {
    if (maxBytes == 0 || currentFile.empty()) return false;
    std::error_code ec;
    const size_t sz = fs::file_size(currentFile, ec);
    if (ec || sz == 0 || sz + incomingBytes <= maxBytes) return false;

    // 轮转序号从 001 递增，最多 999 份；全部占用时覆盖最旧的一份（-999）。
    std::wstring target;
    for (int i = 1; i <= 999; ++i) {
        wchar_t suffix[16];
        swprintf_s(suffix, L"-%03d.log", i);
        const std::wstring cand = dir + L"\\hardware-launcher-" + dateStamp + suffix;
        ec.clear();
        if (!fs::exists(cand, ec)) { target = cand; break; }
        if (i == 999) {
            fs::remove(cand, ec);
            target = cand;
        }
    }
    if (target.empty()) return false;
    ec.clear();
    fs::rename(currentFile, target, ec);
    if (ec) return false;
    currentFile = dir + L"\\hardware-launcher-" + dateStamp + L".log";
    return true;
}

void Logger::initialize(const std::wstring& directory, int level, bool enabled, int retentionDays,
                        int maxFileSizeKb) {
    std::lock_guard<std::mutex> lk(mu_);
    if (initialized_) return;
    dir_ = directory.empty() ? (utils::GetModuleDir() + L"\\logs") : directory;
    level_.store(level);
    enabled_.store(enabled);
    retentionDays_ = retentionDays;
    maxFileSizeKb_.store(maxFileSizeKb > 0 ? maxFileSizeKb : 0);
    std::error_code ec;
    fs::create_directories(dir_, ec);
    rotateIfNeeded();
    initialized_ = true;
    running_.store(true);
    thread_ = std::thread([this] { threadLoop(); });
}

void Logger::applySettings(const Settings& s) {
    std::lock_guard<std::mutex> lk(mu_);
    level_.store(s.logLevel);
    enabled_.store(s.enableLogging);
    maxFileSizeKb_.store(s.logMaxFileSizeKb > 0 ? s.logMaxFileSizeKb : 0);
    retentionDays_ = s.logRetentionDays;
    const std::wstring dir = s.logDirectory.empty()
        ? (utils::GetModuleDir() + L"\\logs") : s.logDirectory;
    if (initialized_ && dir != dir_) {
        dir_ = dir;
        std::error_code ec;
        fs::create_directories(dir_, ec);
        rotateIfNeeded();   // 更新 currentFile_ 并清理过期日志
    }
}

void Logger::shutdown() {
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (!running_.exchange(false)) return;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void Logger::setSink(std::function<void(const LogEntry&)> sink) {
    std::lock_guard<std::mutex> lk(mu_);
    sink_ = std::move(sink);
}

void Logger::log(int level, EventType type, const std::wstring& device,
                 const std::wstring& rule, const std::wstring& action, const std::wstring& result) {
    if (!enabled_.load() || level > level_.load()) return;
    LogEntry e;
    e.time = utils::Now();
    e.type = type;
    e.level = level;
    e.device = device;
    e.rule = rule;
    e.action = action;
    e.result = result;
    std::function<void(const LogEntry&)> sink;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (history_.size() >= kHistoryMax) history_.pop_front();
        history_.push_back(e);
        sink = sink_;
        if (running_.load()) queue_.push(e);
    }
    cv_.notify_one();
    // sink 由 UI 提供，回调内可能调用 Logger::recent() 等再次加锁的方法。
    // 必须在锁外调用，否则自死锁。
    if (sink) sink(e);
}

std::vector<LogEntry> Logger::recent(size_t count) const {
    std::lock_guard<std::mutex> lk(mu_);
    if (count == 0) return {};
    if (count >= history_.size()) return std::vector<LogEntry>(history_.begin(), history_.end());
    return std::vector<LogEntry>(history_.end() - static_cast<std::ptrdiff_t>(count), history_.end());
}

void Logger::clearHistory() {
    std::lock_guard<std::mutex> lk(mu_);
    history_.clear();
}

void Logger::threadLoop() {
    std::vector<LogEntry> batch;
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
        std::vector<LogEntry> rest;
        {
            std::lock_guard<std::mutex> lk(mu_);
            while (!queue_.empty()) { rest.push_back(queue_.front()); queue_.pop(); }
        }
        if (rest.empty()) break;
        flushBatch(rest);
    }
}

void Logger::rotateIfNeeded() {
    currentFile_ = dir_ + L"\\hardware-launcher-" + LogDateStamp(Clock::now()) + L".log";

    // 清理过期日志；只处理本程序自己的日志文件，避免误删同目录其它文件。
    if (retentionDays_ > 0) {
        std::error_code ec;
        for (const auto& entry : fs::directory_iterator(dir_, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::wstring name = entry.path().filename().wstring();
            if (name.rfind(L"hardware-launcher-", 0) != 0 || name.size() < 5 ||
                name.compare(name.size() - 4, 4, L".log") != 0) continue;
            auto ftime = entry.last_write_time(ec);
            auto age = std::chrono::duration_cast<std::chrono::hours>(
                fs::file_time_type::clock::now() - ftime).count() / 24;
            if (age > retentionDays_) fs::remove(entry.path(), ec);
        }
    }
}

void Logger::flushBatch(const std::vector<LogEntry>& batch) {
    if (batch.empty()) return;
    // 设置热更新可能在 IPC 会话线程改 dir_/currentFile_，这里只在锁内取快照，
    // 文件 IO 全部在锁外执行，避免阻塞 log()/recent() 也不产生数据竞争。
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
    const std::wstring want = dir + L"\\hardware-launcher-" + stamp + L".log";
    if (want != currentFile) currentFile = want;

    // 单文件大小上限：按本批预估字节判断，超限先滚动再写，避免单个文件无限增长。
    std::wstring lines;
    for (const auto& e : batch) lines += FormatLogLine(e) + L"\r\n";
    const size_t approxBytes = lines.size() * 4;   // UTF-8 最坏 4 字节/宽字符
    if (kb > 0) {
        RotateLogFileIfNeeded(dir, currentFile, static_cast<size_t>(kb) * 1024, stamp, approxBytes);
    }

    std::ofstream ofs(utils::WideToUtf8(currentFile), std::ios::app | std::ios::binary);
    if (!ofs.is_open()) return;
    ofs << utils::WideToUtf8(lines);
    {
        std::lock_guard<std::mutex> lk(mu_);
        // 若期间目录被热更新，保留新目录的 currentFile_，不要把旧目录路径写回去。
        if (dir == dir_) currentFile_ = currentFile;
    }
}

} // namespace hl
