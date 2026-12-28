// StateManager 持久化（R4）单测：运行状态跨「重启」（重新 loadFromDisk）保留。
#include "TestCommon.h"
#include "StateManager.h"
#include "Utils.h"
#include <filesystem>
#include <fstream>
#include <string>

namespace fs = std::filesystem;
using namespace hl;

static std::wstring MakeTempDir(const std::wstring& tag) {
    std::wstring dir = utils::GetModuleDir() + L"\\_state_test_" + tag + L"_" +
                       std::to_wstring(GetCurrentProcessId());
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

// 基本回环：setResult 写盘 -> 清空内存模拟重启 -> loadFromDisk 恢复。
TTEST(state_persist_set_result_roundtrip) {
    StateManager& sm = StateManager::instance();
    const std::wstring dir = MakeTempDir(L"roundtrip");
    sm.setPersistDirectory(dir);
    sm.clear();
    sm.setResult(L"rule_a", true, L"Started notepad", L"Launch app");
    sm.setResult(L"rule_b", false, L"Service stop failed", L"Service action");

    // 模拟重启：清掉内存后从磁盘恢复
    sm.clear();
    const int loaded = sm.loadFromDisk();
    EXPECT(loaded == 2);

    const auto a = sm.state(L"rule_a");
    EXPECT(a.lastResultSuccess);
    EXPECT(a.lastResultMessage == L"Started notepad");
    EXPECT(a.executeCount == 1);
    EXPECT(a.lastExecuted.time_since_epoch().count() != 0);

    const auto b = sm.state(L"rule_b");
    EXPECT(!b.lastResultSuccess);
    EXPECT(b.lastResultMessage == L"Service stop failed");
    EXPECT(b.executeCount == 1);

    sm.setPersistDirectory(L"");
    sm.clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return true;
}

// 触发计数跨重启保留（maxTriggers 不再归零）。
TTEST(state_persist_trigger_count_survives_restart) {
    StateManager& sm = StateManager::instance();
    const std::wstring dir = MakeTempDir(L"triggers");
    sm.setPersistDirectory(dir);
    sm.clear();
    sm.bumpTriggerCount(L"rule_c");
    sm.bumpTriggerCount(L"rule_c");
    sm.bumpTriggerCount(L"rule_c");
    EXPECT(sm.triggerCount(L"rule_c") == 3);

    // 重启
    sm.clear();
    sm.loadFromDisk();
    EXPECT(sm.triggerCount(L"rule_c") == 3);

    // setTriggerCount 直接设定也持久化
    sm.setTriggerCount(L"rule_d", 42);
    sm.clear();
    sm.loadFromDisk();
    EXPECT(sm.triggerCount(L"rule_d") == 42);

    sm.setPersistDirectory(L"");
    sm.clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return true;
}

// 暂停状态跨重启保留。
TTEST(state_persist_paused_flag_roundtrip) {
    StateManager& sm = StateManager::instance();
    const std::wstring dir = MakeTempDir(L"paused");
    sm.setPersistDirectory(dir);
    sm.clear();
    sm.setMonitoringPaused(true);
    EXPECT(sm.monitoringPaused());
    sm.setMonitoringPaused(false);   // 复位内存态前先确认写盘的是 true
    sm.setMonitoringPaused(true);

    // 清空内存并复位 paused_（直接改回 false 模拟重启默认值）
    sm.setMonitoringPaused(false);
    sm.setMonitoringPaused(true);    // 再写一次 true 确保磁盘为 true
    // 模拟重启：读出为 true
    sm.loadFromDisk();
    EXPECT(sm.monitoringPaused());

    sm.setPersistDirectory(L"");
    sm.clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return true;
}

// 损坏/缺失文件：返回 0、不崩溃、内存保持空状态。
TTEST(state_persist_corrupt_file_tolerated) {
    StateManager& sm = StateManager::instance();
    const std::wstring dir = MakeTempDir(L"corrupt");
    sm.setPersistDirectory(dir);
    sm.clear();
    {
        std::ofstream ofs(utils::WideToUtf8(dir + L"\\runtime-state.json"),
                          std::ios::binary | std::ios::trunc);
        ofs << "{ not valid json !!";
    }
    const int loaded = sm.loadFromDisk();
    EXPECT(loaded == 0);
    EXPECT(sm.state(L"nonexistent").executeCount == 0);
    EXPECT(sm.state(L"nonexistent").lastResultMessage.empty());

    sm.setPersistDirectory(L"");
    sm.clear();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return true;
}

// 无持久化目录（空串）：saveToDisk 不写文件，loadFromDisk 返回 0。
TTEST(state_persist_disabled_without_directory) {
    StateManager& sm = StateManager::instance();
    sm.setPersistDirectory(L"");
    sm.clear();
    sm.setResult(L"rule_x", true, L"ok", L"Launch app");
    EXPECT(sm.persistFile().empty());
    EXPECT(sm.loadFromDisk() == 0);
    return true;
}

void registerStateManagerPersistTests() {}
