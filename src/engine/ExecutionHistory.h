#pragma once
// 结构化执行历史：规则触发的动作结果按 JSONL 追加落盘，供回看与排错。
// 与 Logger（人读文本）互补：本模块写机器可读记录，一行一条 JSON。
// 设计参照 Logger 的异步批量模式；记录失败只丢弃不阻塞引擎（历史是尽力而为）。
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

/// <summary>一条结构化执行记录。</summary>
struct ExecutionRecord {
    TimePoint time{};
    std::wstring ruleId;      // 规则 Id（稳定标识，显示名可能变更）
    std::wstring ruleName;    // 规则名（人读）
    std::wstring eventKind;   // 触发形态（如 Device.Usb.Connected / rule.test / manual）
    std::wstring action;      // 动作摘要（如 Launch app / Run command / Service start）
    bool success = false;
    std::wstring detail;      // 结果详情（退出码、错误消息等；不含命令行参数之外的敏感内容）
};

/// <summary>纯函数：把一条记录序列化为单行 JSON（不含换行符），便于单测。</summary>
std::wstring FormatExecutionRecord(const ExecutionRecord& r);

/// <summary>纯函数：按保留天数判断历史文件是否过期（文件名含 YYYYMMDD）。</summary>
bool IsHistoryFileExpired(const std::wstring& fileName, const std::wstring& todayStamp, int retentionDays);

class ExecutionHistory {
public:
    static ExecutionHistory& instance();

    /// <summary>初始化（daemon 启动时调用一次；directory 为空则用 exe 同级 logs）。</summary>
    void initialize(const std::wstring& directory, int retentionDays, int maxFileSizeKb);
    void shutdown();

    /// <summary>记录一条执行结果（线程安全；未初始化时只进内存环形缓冲）。</summary>
    void record(const ExecutionRecord& r);

    /// <summary>读取最近 N 条（旧→新）供 IPC 查询。</summary>
    std::vector<ExecutionRecord> recent(size_t count) const;

    /// <summary>清空内存环形缓冲（测试隔离 / 无副作用清理）。不影响已落盘文件。</summary>
    void clear();

    /// <summary>设置热更新（目录/保留天数/大小上限）。</summary>
    void applySettings(const std::wstring& directory, int retentionDays, int maxFileSizeKb);

private:
    ExecutionHistory() = default;
    ~ExecutionHistory() = default;
    ExecutionHistory(const ExecutionHistory&) = delete;
    ExecutionHistory& operator=(const ExecutionHistory&) = delete;

    void threadLoop();
    void flushBatch(const std::vector<ExecutionRecord>& batch);
    void rotateIfNeeded(const std::wstring& dateStamp);

    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::queue<ExecutionRecord> queue_;
    std::deque<ExecutionRecord> history_;
    std::thread thread_;
    std::atomic<bool> running_{false};
    bool initialized_ = false;
    std::wstring dir_;
    std::wstring currentFile_;
    int retentionDays_ = 30;
    std::atomic<int> maxFileSizeKb_{2048};
    static constexpr size_t kHistoryMax = 500;
};

} // namespace hl
