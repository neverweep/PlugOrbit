// 轻量单元测试运行器（无第三方框架）
#include "TestCommon.h"
#include <windows.h>

// 由于全局 -municode，测试程序入口为 wWinMain；在这里转发到 main
int main();
int WINAPI wWinMain(HINSTANCE, HINSTANCE, wchar_t*, int) { return main(); }

void registerJsonTests();
void registerConditionTests();
void registerStateMachineTests();
void registerRegressionTests();

int main() {
    registerJsonTests();
    registerConditionTests();
    registerStateMachineTests();
    registerRegressionTests();

    int passed = 0, failed = 0;
    for (auto& t : TestRunner::tests()) {
        bool ok = false;
        try { ok = t.second(); }
        catch (const std::exception& e) {
            std::cerr << "  EXCEPTION in " << t.first << ": " << e.what() << "\n";
        }
        if (ok) { std::cout << "[PASS] " << t.first << std::endl; ++passed; }
        else { std::cout << "[FAIL] " << t.first << std::endl; ++failed; }
    }
    std::cout << "\n==== " << passed << " passed, " << failed << " failed ====\n";
    return failed == 0 ? 0 : 1;
}
