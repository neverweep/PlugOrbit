#pragma once
#include <iostream>
#include <vector>
#include <functional>
#include <string>
#include <utility>

namespace TestRunner {
    // 函数内静态，避免跨翻译单元初始化顺序问题
    inline std::vector<std::pair<std::string, std::function<bool()>>>& tests() {
        static std::vector<std::pair<std::string, std::function<bool()>>> v;
        return v;
    }
    inline void add(const char* name, std::function<bool()> fn) {
        tests().emplace_back(name, std::move(fn));
    }
}

// 用法：TTEST(name) { ...; return true; }
// 注意：宏展开为 `static bool test_##name() { ... }`，测试体末尾必须显式 `return true;`。
// 缺 return 时返回值未定义，Release(-O2) 下会被判为失败 —— 但所有断言其实都通过了，
// 症状是「测试莫名失败且没有失败详情」，极难定位。
#define TTEST(name) \
    static bool test_##name(); \
    static bool reg_##name = (TestRunner::add(#name, test_##name), true); \
    static bool test_##name()

// 失败详情与测试名走同一个流（std::cout）并立即 flush：
// 否则 cerr（无缓冲）与 cout（缓冲）交错会把「详情」和「所属测试名」错位一格，
// 读起来像是别的测试挂了，排查时极易被带偏。
#define EXPECT(cond) do { if (!(cond)) { std::cout << "    FAIL at line " << __LINE__ << ": " #cond << std::endl; return false; } } while(0)
