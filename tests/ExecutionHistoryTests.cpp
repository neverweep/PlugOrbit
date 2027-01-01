// 执行历史测试：格式化纯函数 / 过期判定纯函数 / 真实落盘往返。
// 只依赖 ExecutionHistory 与临时目录，不依赖引擎。
#include "TestCommon.h"
#include "ExecutionHistory.h"
#include "Logger.h"
#include "Utils.h"
#include <windows.h>
#include <filesystem>
#include <fstream>

using namespace hl;

namespace fs = std::filesystem;

namespace {

// 轮询等待谓词成立（默认上限 5s），应对异步落盘。
template <typename Pred>
bool waitFor(Pred&& pred, int timeoutMs = 5000) {
    for (int waited = 0; waited < timeoutMs; waited += 50) {
        if (pred()) return true;
        ::Sleep(50);
    }
    return pred();
}

std::wstring MakeTempDir(const wchar_t* tag) {
    wchar_t temp[MAX_PATH]{};
    ::GetTempPathW(MAX_PATH, temp);
    const std::wstring dir = std::wstring(temp) + L"plugorbit_hist_" + tag;
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

} // namespace

TTEST(exechist_format_record_json_shape) {
    ExecutionRecord r;
    r.time = Clock::now();
    r.ruleId = L"rule-1";
    r.ruleName = L"Backup rule";
    r.eventKind = L"action.result";
    r.action = L"Run command";
    r.success = false;
    r.detail = L"exit 42";
    const std::wstring line = FormatExecutionRecord(r);
    // 关键字段都在一行 JSON 里，且无换行（JSONL 安全）
    EXPECT(line.find(L"\"rule_id\":\"rule-1\"") != std::wstring::npos);
    EXPECT(line.find(L"\"rule_name\":\"Backup rule\"") != std::wstring::npos);
    EXPECT(line.find(L"\"event_kind\":\"action.result\"") != std::wstring::npos);
    EXPECT(line.find(L"\"success\":false") != std::wstring::npos);
    EXPECT(line.find(L"exit 42") != std::wstring::npos);
    EXPECT(line.find(L'\n') == std::wstring::npos);
    return true;
}

TTEST(exechist_expiry_pure_function) {
    // 文件名形如 execution-history-YYYYMMDD.jsonl
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261228.jsonl", L"20261228", 30));
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261228.jsonl", L"20261228", 0));   // 0 = 永不过期
    EXPECT(IsHistoryFileExpired(L"execution-history-20260101.jsonl", L"20261228", 30));
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261201.jsonl", L"20261228", 30)); // 差 27 天
    EXPECT(IsHistoryFileExpired(L"execution-history-20261101.jsonl", L"20261228", 30));  // 差 57 天
    EXPECT(!IsHistoryFileExpired(L"other-file.log", L"20261228", 30));                   // 非历史文件
    EXPECT(!IsHistoryFileExpired(L"execution-history-20271228.jsonl", L"20261228", 30)); // 未来日期
    // 跨月/跨年真实日历天数差：原 YYYYMMDD 数字近似会把 1 天前误算成 70 天
    EXPECT(!IsHistoryFileExpired(L"execution-history-20270131.jsonl", L"20270201", 30)); // 差 1 天
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261231.jsonl", L"20270101", 30)); // 差 1 天
    EXPECT(IsHistoryFileExpired(L"execution-history-20261201.jsonl", L"20270101", 30));  // 差 31 天
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261202.jsonl", L"20270101", 30)); // 差 30 天
    // 畸形文件名不得抛异常（曾在 daemon 启动清理时导致 0xc0000005）
    EXPECT(!IsHistoryFileExpired(L"execution-history-abcdefgh.jsonl", L"20261228", 30));
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261345.jsonl", L"20261228", 30));
    EXPECT(!IsHistoryFileExpired(L"execution-history-20261228-001.jsonl", L"20261228", 30));
    return true;
}

TTEST(exechist_record_and_persist_roundtrip) {
    const std::wstring dir = MakeTempDir(L"rt");
    // 其他测试（StateManagerPersistTests 的 setResult 汇聚点）可能已在这之前
    // 往 ExecutionHistory 内存环写入记录；本测试断言「恰好 2 条」，先清空。
    ExecutionHistory::instance().clear();
    ExecutionHistory::instance().initialize(dir, 30, 0);   // 0 = 不按大小轮转
    ExecutionHistory::instance().record([] {
        ExecutionRecord r;
        r.time = Clock::now();   // 不赋 time 会落到 epoch(1970)，文件名与断言不符
        r.ruleId = L"hist-rule";
        r.ruleName = L"History rule";
        r.eventKind = L"rule.triggered";
        r.action = L"Rule triggered";
        r.success = true;
        r.detail = L"Trigger count 1";
        return r;
    }());
    ExecutionHistory::instance().record([] {
        ExecutionRecord r;
        r.time = Clock::now();
        r.ruleId = L"hist-rule";
        r.eventKind = L"action.result";
        r.action = L"Launch app";
        r.success = true;
        r.detail = L"Started Notepad";
        return r;
    }());

    // 内存查询立即可见（旧→新），ruleName 反查在此目录下退回 Id（配置里没有该规则）
    const auto recents = ExecutionHistory::instance().recent(10);
    EXPECT(recents.size() == 2);
    EXPECT(recents[0].eventKind == L"rule.triggered");
    EXPECT(recents[1].eventKind == L"action.result");
    EXPECT(recents[1].ruleName == L"hist-rule");   // 反查失败 → 回退 Id

    // 异步落盘后文件存在且含两条 JSONL 行
    const std::wstring todayFile = dir + L"\\execution-history-" + LogDateStamp(Clock::now()) + L".jsonl";
    EXPECT(waitFor([&] {
        std::error_code ec;
        return fs::file_size(todayFile, ec) > 0;
    }));
    EXPECT(waitFor([&] {
        std::ifstream ifs(utils::WideToUtf8(todayFile));
        int lines = 0;
        std::string l;
        while (std::getline(ifs, l)) if (!l.empty()) ++lines;
        return lines == 2;
    }));

    ExecutionHistory::instance().shutdown();
    std::error_code ec;
    fs::remove_all(dir, ec);
    return true;
}

void registerExecutionHistoryTests() {}
