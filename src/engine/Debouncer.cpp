#include "Debouncer.h"
#include <algorithm>

namespace hl {

Debouncer& Debouncer::instance() {
    static Debouncer inst;
    return inst;
}

void Debouncer::start() {
    if (running_.exchange(true)) return;
    threads_.emplace_back([this] { workerLoop(); });
}

void Debouncer::stop() {
    if (!running_.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        entries_.clear(); // 取消所有未执行的延迟任务
    }
    cv_.notify_all();
    for (auto& t : threads_) if (t.joinable()) t.join();
    threads_.clear();
}

Debouncer::Token Debouncer::schedule(int delayMs, Task task) {
    Token token = nextToken_.fetch_add(1);
    Entry e;
    e.token = token;
    // 负数延迟钳制为 0，避免构造出已过期时间点导致行为不确定。
    if (delayMs < 0) delayMs = 0;
    e.due = std::chrono::steady_clock::now() + std::chrono::milliseconds(delayMs);
    e.task = std::move(task);
    {
        std::lock_guard<std::mutex> lk(mu_);
        entries_.push_back(std::move(e));
    }
    cv_.notify_one();
    return token;
}

void Debouncer::cancel(Token token) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& e : entries_) {
        if (e.token == token) e.cancelled = true;
    }
}

void Debouncer::workerLoop() {
    for (;;) {
        std::vector<Entry> ready;
        {
            std::unique_lock<std::mutex> lk(mu_);
            if (!entries_.empty()) {
                auto minDue = std::min_element(entries_.begin(), entries_.end(),
                    [](const Entry& a, const Entry& b) { return a.due < b.due; })->due;
                // 谓词中必须取"当前"时间；原实现捕获了进入循环时的旧 now，
                // 导致谓词永远看不到时间推进，只能靠超时唤醒。
                cv_.wait_until(lk, minDue, [this] {
                    if (!running_.load()) return true;
                    auto n = std::chrono::steady_clock::now();
                    for (auto& e : entries_) if (!e.cancelled && e.due <= n) return true;
                    return false;
                });
            } else {
                cv_.wait(lk, [this] { return !running_.load() || !entries_.empty(); });
            }

            // 停止即丢弃所有待执行任务。原实现要求 entries_ 为空才 break，
            // 若退出时存在未到期任务，会陷入 100% CPU 空转且 join 永不返回。
            if (!running_.load()) {
                entries_.clear();
                break;
            }

            auto n = std::chrono::steady_clock::now();
            for (auto it = entries_.begin(); it != entries_.end();) {
                bool take = (!it->cancelled && it->due <= n);
                if (it->cancelled || it->due <= n) {
                    if (take) ready.push_back(*it);
                    it = entries_.erase(it);
                } else {
                    ++it;
                }
            }
        }
        // 任务回调在锁外执行：回调内部可能再次调用 schedule/cancel。
        for (auto& e : ready) {
            if (e.task) e.task();
        }
    }
}

} // namespace hl
