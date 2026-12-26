#pragma once
// 可取消的延迟任务调度器：用于设备防抖与程序启动延迟。
// 单后台线程 + 条件变量，无轮询。每个任务有 token，可取消。
#include <functional>
#include <chrono>
#include <mutex>
#include <condition_variable>
#include <queue>
#include <vector>
#include <atomic>
#include <cstdint>
#include <thread>

namespace hl {

class Debouncer {
public:
    using Token = uint64_t;
    using Task = std::function<void()>;

    static Debouncer& instance();

    void start();
    void stop();

    // 调度任务，delayMs 后执行；返回 token 供取消。
    Token schedule(int delayMs, Task task);

    // 取消任务（取消后不会执行）。
    void cancel(Token token);

    // 总线程数（应为 1）。
    size_t threadCount() const { return threads_.size(); }

private:
    Debouncer() = default;
    ~Debouncer() = default;
    Debouncer(const Debouncer&) = delete;
    Debouncer& operator=(const Debouncer&) = delete;

    struct Entry {
        Token token = 0;
        std::chrono::steady_clock::time_point due;
        Task task;
        bool cancelled = false;
    };

    void workerLoop();

    std::mutex mu_;
    std::condition_variable cv_;
    std::vector<Entry> entries_;
    std::atomic<Token> nextToken_{1};
    std::atomic<bool> running_{false};
    std::vector<std::thread> threads_;
};

} // namespace hl
