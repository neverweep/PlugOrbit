#pragma once
// 异步批量文件日志：后台线程批量落盘，避免阻塞工作线程。
#include "Types.h"
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <queue>
#include <vector>
#include <atomic>
#include <functional>

namespace hl {

/// <summary>日志日期戳（YYYYMMDD），供主文件与轮转文件命名共用。</summary>
std::wstring LogDateStamp(const TimePoint& t);

/// <summary>格式化单条日志行（纯函数，便于单测验证内容）。</summary>
std::wstring FormatLogLine(const LogEntry& e);

/// <summary>
/// 按单文件大小上限轮转当天日志：当前文件加 incomingBytes 后超过 maxBytes 时，
/// 把它改名为 hardware-launcher-YYYYMMDD-001.log（-002 递增），并让 currentFile
/// 重新指向当天主文件。maxBytes==0 表示不限；未轮转返回 false。
/// </summary>
bool RotateLogFileIfNeeded(const std::wstring& dir, std::wstring& currentFile,
                           size_t maxBytes, const std::wstring& dateStamp,
                           size_t incomingBytes = 0);

class Logger {
public:
    static Logger& instance();

    void initialize(const std::wstring& directory, int level, bool enabled, int retentionDays,
                    int maxFileSizeKb = 1024);
    void shutdown();

    void log(int level, EventType type, const std::wstring& device,
             const std::wstring& rule, const std::wstring& action, const std::wstring& result);

    // UI 订阅最近的日志（回调在工作线程触发，UI 端需自行 Post 到主线程）
    void setSink(std::function<void(const LogEntry&)> sink);

    // 读取最近 N 条日志供日志页显示
    std::vector<LogEntry> recent(size_t count) const;

    // 清空内存中的历史日志（不影响已落盘文件；IPC log.clear 使用）
    void clearHistory();

    int level() const { return level_.load(); }
    void setLevel(int l) { level_.store(l); }
    // 设置变更热更新：无需重启 daemon 即生效（0=不限）
    void setMaxFileSizeKb(int kb) { maxFileSizeKb_.store(kb > 0 ? kb : 0); }
    /// <summary>设置保存/导入后整体热更新日志配置（开关、等级、目录、保留天数、大小上限）。</summary>
    void applySettings(const Settings& s);

private:
    Logger() = default;
    ~Logger() = default;
    Logger(const Logger&) = delete;
    Logger& operator=(const Logger&) = delete;

    void threadLoop();
    void flushBatch(const std::vector<LogEntry>& batch);
    void rotateIfNeeded();

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::queue<LogEntry> queue_;
    // 历史用双端队列：满时 pop_front() 是 O(1)。
    // 原先用 vector + erase(begin())，每写一条日志都要整体前移 2000 个
    // LogEntry（每个含 5 个 wstring）—— 日志高频写入时这里是明显的 CPU 热点。
    std::deque<LogEntry> history_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<int> level_{2};
    std::atomic<bool> enabled_{true};
    bool initialized_ = false;
    std::wstring dir_;
    int retentionDays_ = 30;
    std::atomic<int> maxFileSizeKb_{1024};
    std::wstring currentFile_;
    std::function<void(const LogEntry&)> sink_;
    static constexpr size_t kHistoryMax = 2000;
};

// 便捷宏
#define HL_LOG(level, type, dev, rule, action, result) \
    ::hl::Logger::instance().log(level, type, dev, rule, action, result)

} // namespace hl
