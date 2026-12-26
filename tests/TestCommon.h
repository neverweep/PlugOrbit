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

#define TTEST(name) \
    static bool test_##name(); \
    static bool reg_##name = (TestRunner::add(#name, test_##name), true); \
    static bool test_##name()

#define EXPECT(cond) do { if (!(cond)) { std::cerr << "    FAIL at line " << __LINE__ << ": " #cond "\n"; return false; } } while(0)
