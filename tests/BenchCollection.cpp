// daemon 采集层 micro-benchmark（第 6 轮 A：CPU/内存优化）
//
// 目的：为「每秒轮询的开销到底花在哪」提供可复现的实测数据，
// 而不是凭直觉改代码。用法：
//   PlugOrbitBench            # 默认 3 轮 × 200 次
//   PlugOrbitBench 5 500      # 5 轮 × 500 次
//
// 被测量的三段成本（与 daemon 的 1 秒轮询一一对应）：
//   1) ProcessDetector::snapshot()      —— Toolhelp32 全量进程快照 + 逐个 OpenProcess 取路径
//   2) ConfigManager::snapshot()        —— 整份配置的深拷贝（含所有规则/条件/字符串）
//   3) 小写化 + SourceContext 构造       —— 每秒为每个进程/路径分配新字符串
//
// 判读标准：1 秒轮询的三个成本之和必须显著低于 1ms（daemon 空闲 CPU 的预算），
// 否则说明采集层是空闲 CPU 的主要来源，需要改为「按需采集 + 缓存」。
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "common/Types.h"
#include "common/Utils.h"
#include "config/ConfigManager.h"
#include "process/ProcessDetector.h"

#ifdef HL_WITH_SOURCE_NEEDS
#include "engine/SourceNeeds.h"
#endif

namespace {

using Clock = std::chrono::steady_clock;

double msSince(Clock::time_point t0) {
    return std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
}

struct Stats {
    double ms = 0;
    size_t bytes = 0;
};

template <typename Fn>
Stats measure(int rounds, int iterations, Fn&& fn) {
    Stats s;
    const auto t0 = Clock::now();
    for (int r = 0; r < rounds; ++r) {
        for (int i = 0; i < iterations; ++i) {
            fn();
        }
    }
    s.ms = msSince(t0) / (rounds * iterations);
    return s;
}

// ---- ContainsI 的两种实现（直接内联，保证基线/新版 bench 测的是同一段代码）----
// 旧实现：ToLower(haystack).find(ToLower(needle)) —— 每次调用两次堆分配 + 两次小写化。
bool ContainsIOld(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    return hl::utils::ToLower(haystack).find(hl::utils::ToLower(needle)) != std::wstring::npos;
}

// 新实现：零分配手写扫描，逐字符用 towlower 折叠大小写。
bool ContainsINew(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    const size_t n = needle.size();
    if (n > haystack.size()) return false;
    const wchar_t* h = haystack.c_str();
    const wchar_t* nd = needle.c_str();
    const size_t last = haystack.size() - n;
    for (size_t i = 0; i <= last; ++i) {
        size_t j = 0;
        for (; j < n; ++j) {
            if (h[i + j] == nd[j]) continue;
            if (::towlower(h[i + j]) != ::towlower(nd[j])) break;
        }
        if (j == n) return true;
    }
    return false;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const int rounds = (argc > 1) ? _wtoi(argv[1]) : 3;
    const int iterations = (argc > 2) ? _wtoi(argv[2]) : 200;

    std::printf("=== daemon collection-layer micro-benchmark ===\n");
    std::printf("rounds=%d iterations=%d\n\n", rounds, iterations);

    // ---- 1) Toolhelp32 全量进程快照 ----
    size_t procCount = 0;
    {
        const auto t0 = Clock::now();
        const auto procs = hl::ProcessDetector::snapshot();
        const double ms = msSince(t0);
        procCount = procs.size();
        std::printf("[1] ProcessDetector::snapshot()\n");
        std::printf("    processes=%zu  first call=%.3f ms\n", procCount, ms);
    }

    // ---- 1b) 细分：纯 Toolhelp32 遍历（不逐进程 OpenProcess 取路径）----
    // 若这部分显著低于完整快照，说明开销集中在「逐进程 OpenProcess +
    // QueryFullProcessImageNameW」，优化方向就是少取路径。
    {
        const int iters = 50;
        const auto t0 = Clock::now();
        size_t n = 0;
        for (int i = 0; i < iters; ++i) {
            HANDLE h = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (::Process32FirstW(h, &pe)) {
                do { ++n; } while (::Process32NextW(h, &pe));
            }
            ::CloseHandle(h);
        }
        const double ms = msSince(t0) / iters;
        std::printf("\n[1b] Toolhelp32 walk only (no OpenProcess / no path)\n");
        std::printf("    per call = %.4f ms  (%zu entries)\n", ms, n / iters);
    }

    // ---- 1c) 细分：Toolhelp32 + 逐进程只取路径字符串（不取创建时间）----
    {
        const int iters = 50;
        const auto t0 = Clock::now();
        size_t n = 0;
        for (int i = 0; i < iters; ++i) {
            HANDLE h = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (::Process32FirstW(h, &pe)) {
                do {
                    ++n;
                    if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
                    HANDLE hp = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                              pe.th32ProcessID);
                    if (hp) {
                        DWORD len = MAX_PATH;
                        wchar_t path[MAX_PATH]{};
                        if (::QueryFullProcessImageNameW(hp, 0, path, &len)) { /* path */ }
                        ::CloseHandle(hp);
                    }
                } while (::Process32NextW(h, &pe));
            }
            ::CloseHandle(h);
        }
        const double ms = msSince(t0) / iters;
        std::printf("\n[1c] Toolhelp32 + OpenProcess + QueryFullProcessImageName (no times)\n");
        std::printf("    per call = %.4f ms  (%zu entries)\n", ms, n / iters);
    }

    // ---- 1d) 细分：GetProcessTimes 单独成本 ----
    {
        const int iters = 50;
        const auto t0 = Clock::now();
        for (int i = 0; i < iters; ++i) {
            HANDLE h = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (::Process32FirstW(h, &pe)) {
                do {
                    if (pe.th32ProcessID == 0 || pe.th32ProcessID == 4) continue;
                    HANDLE hp = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                              pe.th32ProcessID);
                    if (hp) {
                        FILETIME c{}, e{}, k{}, u{};
                        ::GetProcessTimes(hp, &c, &e, &k, &u);
                        ::CloseHandle(hp);
                    }
                } while (::Process32NextW(h, &pe));
            }
            ::CloseHandle(h);
        }
        const double ms = msSince(t0) / iters;
        std::printf("\n[1d] Toolhelp32 + OpenProcess + GetProcessTimes (no path)\n");
        std::printf("    per call = %.4f ms\n", ms);
    }

    // ---- 2) 整份配置深拷贝 ----
    // 构造一份有代表性的配置：20 条规则 × 每条 3 个条件 + 2 个应用，
    // 接近真实使用规模（配置越大，snapshot 越贵）。
    {
        hl::Config cfg;
        cfg.version = 3;
        for (int i = 0; i < 20; ++i) {
            hl::RuleConfig r;
            r.id = L"rule-" + std::to_wstring(i);
            r.name = L"Rule " + std::to_wstring(i);
            r.enabled = true;
            for (int c = 0; c < 3; ++c) {
                hl::ConditionNode n;
                n.category = hl::DeviceCategory::Storage;
                n.type = hl::DeviceType::UsbFlashDrive;
                n.name.pattern = L"Kingston DataTraveler";
                n.propertyKey = L"volume_label";
                n.property.pattern = L"BACKUP";
                r.conditions.children.push_back(n);
            }
            for (int a = 0; a < 2; ++a) {
                hl::ApplicationConfig app;
                app.id = L"app-" + std::to_wstring(a);
                app.path = L"C:\\Program Files\\Example\\app" + std::to_wstring(a) + L".exe";
                app.name = L"Example App " + std::to_wstring(a);
                r.addApplication(app);
            }
            cfg.rules.push_back(r);
        }
        // 用 20 条规则的配置做深拷贝基准
        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iterations; ++i) {
            hl::Config copy = cfg;
            sink += copy.rules.size();
        }
        const double ms = msSince(t0) / iterations;
        std::printf("\n[2] Config deep copy (20 rules x 3 conditions x 2 apps)\n");
        std::printf("    per copy = %.4f ms  (%.1f copies/s headroom = %.0f)\n",
                    ms, 1000.0 / ms, 1000.0 / ms);
        (void)sink;
    }

    // ---- 3) 真实 ConfigManager 快照（当前生效配置）----
    {
        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iterations; ++i) {
            auto cfg = hl::ConfigManager::instance().snapshot();
            sink += cfg.rules.size();
        }
        const double ms = msSince(t0) / iterations;
        const size_t ruleCount = hl::ConfigManager::instance().snapshot().rules.size();
        std::printf("\n[3] ConfigManager::snapshot()  (live config, %zu rules)\n",
                    ruleCount);
        std::printf("    per copy = %.4f ms\n", ms);
        (void)sink;
    }

    // ---- 4) 小写化 + SourceContext 构造（daemon 每秒为每个进程做一遍）----
    {
        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iterations; ++i) {
            const auto procs = hl::ProcessDetector::snapshot();
            hl::SourceContext ctx;
            // v1.8.3 shared_ptr 快照：先填本地 vector，再一次 make_shared 包装
            // （与 daemon 采集侧形态一致，避免逐条经 Mutable helper 的判空开销）
            auto vec = std::make_shared<std::vector<hl::ProcessEntry>>();
            vec->reserve(procs.size());
            for (const auto& p : procs) {
                hl::ProcessEntry e;
                e.name = hl::utils::ToLower(p.processName);
                e.path = hl::utils::ToLower(p.executablePath);
                vec->push_back(std::move(e));
            }
            ctx.processes = std::move(vec);
            sink += ctx.processes->size();
        }
        const double ms = msSince(t0) / iterations;
        std::printf("\n[4] snapshot + lowercase + SourceContext build\n");
        std::printf("    per round = %.4f ms   -> at 1 Hz this is %.2f%% of one core\n",
                    ms, ms * 1.0);
        (void)sink;
    }

    // ---- 5) 完整 1 秒轮询的组合成本（daemon 实际做的事）----
    {
        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iterations; ++i) {
            // daemon 的 collectSourceContext：进程快照 + 配置快照 + 小写化
            const auto procs = hl::ProcessDetector::snapshot();
            hl::SourceContext ctx;
            auto vec = std::make_shared<std::vector<hl::ProcessEntry>>();
            for (const auto& p : procs) {
                hl::ProcessEntry e;
                e.name = hl::utils::ToLower(p.processName);
                e.path = hl::utils::ToLower(p.executablePath);
                vec->push_back(std::move(e));
            }
            ctx.processes = std::move(vec);
            auto cfg = hl::ConfigManager::instance().snapshot();
            sink += cfg.rules.size() + ctx.processes->size();
        }
        const double ms = msSince(t0) / iterations;
        std::printf("\n[5] FULL 1-second poll cost (processes + config + lowercase)\n");
        std::printf("    per poll = %.4f ms  -> at 1 Hz = %.3f%% of one core\n",
                    ms, ms * 0.1);
        std::printf("    CPU time per 10 s idle = %.1f ms\n", ms * 10.0);
        (void)sink;
    }

    // ---- 6) ContainsI：旧实现（两次堆分配）vs 新实现（零分配）----
    // 条件求值的热路径：进程数 × 规则数 次调用。老实现每次 ToLower 两个字符串
    // 各分配一次堆内存，新实现完全不分配。
    {
        const auto procs = hl::ProcessDetector::snapshot();
        // 拿真实的可执行路径当 haystack（长度接近实际），进程名片段当 needle
        std::vector<std::wstring> haystacks;
        for (const auto& p : procs) {
            if (!p.executablePath.empty()) haystacks.push_back(p.executablePath);
        }
        if (haystacks.empty()) haystacks.push_back(L"C:\\Program Files\\Example\\app.exe");
        const std::wstring needle = L"program files";
        const int iters = 20000;

        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iters; ++i) {
            for (const auto& h : haystacks) {
                if (ContainsIOld(h, needle)) ++sink;
            }
        }
        const double msOld = msSince(t0) / iters;

        const auto t1 = Clock::now();
        for (int i = 0; i < iters; ++i) {
            for (const auto& h : haystacks) {
                if (ContainsINew(h, needle)) ++sink;
            }
        }
        const double msNew = msSince(t1) / iters;

        std::printf("\n[6] ContainsI on %zu real paths (needle=\"%ls\")\n",
                    haystacks.size(), needle.c_str());
        std::printf("    old (ToLower+find, 2 allocs) = %.5f ms per scan\n", msOld);
        std::printf("    new (zero-alloc scan)         = %.5f ms per scan\n", msNew);
        std::printf("    speedup                       = %.2fx\n",
                    msOld > 0 ? msOld / msNew : 0.0);
        (void)sink;
    }

    // ---- 7) 窄快照：整份配置深拷贝 vs 只取 settings ----
    // daemon 的 EventDispatcher 在「每个设备事件」上取一次 settings；
    // 旧实现顺带深拷贝了整份配置（所有规则/条件/字符串），新实现只拷 settings。
    {
        hl::Config cfg;
        cfg.version = 3;
        for (int i = 0; i < 20; ++i) {
            hl::RuleConfig r;
            r.id = L"rule-" + std::to_wstring(i);
            r.name = L"Rule " + std::to_wstring(i);
            r.enabled = true;
            for (int c = 0; c < 3; ++c) {
                hl::ConditionNode n;
                n.category = hl::DeviceCategory::Storage;
                n.type = hl::DeviceType::UsbFlashDrive;
                n.name.pattern = L"Kingston DataTraveler";
                n.propertyKey = L"volume_label";
                n.property.pattern = L"BACKUP";
                r.conditions.children.push_back(n);
            }
            for (int a = 0; a < 2; ++a) {
                hl::ApplicationConfig app;
                app.id = L"app-" + std::to_wstring(a);
                app.path = L"C:\\Program Files\\Example\\app" + std::to_wstring(a) + L".exe";
                app.name = L"Example App " + std::to_wstring(a);
                r.addApplication(app);
            }
            cfg.rules.push_back(r);
        }
        const int iters = 20000;

        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iters; ++i) {
            hl::Config copy = cfg;
            sink += copy.rules.size();
        }
        const double msFull = msSince(t0) / iters;

        const auto t1 = Clock::now();
        for (int i = 0; i < iters; ++i) {
            hl::Settings s = cfg.settings;
            sink += s.usbDebounceMs;
        }
        const double msNarrow = msSince(t1) / iters;

        std::printf("\n[7] narrow snapshot (settings only) vs full config deep copy\n");
        std::printf("    full deep copy        = %.5f ms\n", msFull);
        std::printf("    settings only          = %.5f ms\n", msNarrow);
        std::printf("    saving                = %.2fx\n",
                    msNarrow > 0 ? msFull / msNarrow : 0.0);
        (void)sink;
    }

#ifdef HL_WITH_SOURCE_NEEDS
    // ---- 8) 按需采集 vs 无条件采集（daemon 每秒轮询的真实取舍）----
    // 无条件：不管配置里有没有事件源条件，每秒都做进程快照 + 小写化。
    // 按需  ：由 SourceNeeds 推导「实际要采什么」，没进程条件就整段跳过。
    {
        hl::Config cfg;   // 空配置：没有任何事件源条件
        const auto needs = hl::ComputeSourceNeeds(cfg);
        const int iters = 200;

        const auto t0 = Clock::now();
        volatile size_t sink = 0;
        for (int i = 0; i < iters; ++i) {
            const auto procs = hl::ProcessDetector::snapshot();
            hl::SourceContext ctx;
            auto vec = std::make_shared<std::vector<hl::ProcessEntry>>();
            vec->reserve(procs.size());
            for (const auto& p : procs) {
                hl::ProcessEntry e;
                e.name = hl::utils::ToLower(p.processName);
                e.path = hl::utils::ToLower(p.executablePath);
                vec->push_back(std::move(e));
            }
            ctx.processes = std::move(vec);
            sink += ctx.processes->size();
        }
        const double msUncond = msSince(t0) / iters;

        const auto t1 = Clock::now();
        for (int i = 0; i < iters; ++i) {
            hl::SourceContext ctx;
            if (needs.processes) {
                const auto procs = hl::ProcessDetector::snapshot();
                auto vec = std::make_shared<std::vector<hl::ProcessEntry>>();
                vec->reserve(procs.size());
                for (const auto& p : procs) {
                    hl::ProcessEntry e;
                    e.name = hl::utils::ToLower(p.processName);
                    e.path = hl::utils::ToLower(p.executablePath);
                    vec->push_back(std::move(e));
                }
                ctx.processes = std::move(vec);
            }
            sink += ctx.processes ? ctx.processes->size() : 0;
        }
        const double msCond = msSince(t1) / iters;

        std::printf("\n[8] needs-driven vs unconditional collection (empty config)\n");
        std::printf("    unconditional = %.4f ms per poll  -> %.3f%% of one core at 1 Hz\n",
                    msUncond, msUncond * 0.1);
        std::printf("    needs-driven  = %.4f ms per poll  -> %.3f%% of one core at 1 Hz\n",
                    msCond, msCond * 0.1);
        std::printf("    needs.processes = %d (empty config => nothing to collect)\n",
                    (int)needs.processes);
        (void)sink;
    }
#endif

    std::printf("\n=== done ===\n");
    return 0;
}
