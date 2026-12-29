// 命令执行器测试：纯函数断言 + 真实进程集成验证（退出码 / 超时杀树 / 取消 / 无效目录）。
// 只依赖 CommandRunner 与 ModelJson，不依赖 daemon / 规则引擎。
#include "TestCommon.h"
#include "CommandRunner.h"
#include "ModelJson.h"
#include <windows.h>
#include <chrono>

using namespace hl;

namespace {

// 轮询等待谓词成立（默认上限 5s），避免固定 sleep 造成慢机器上的偶发失败。
template <typename Pred>
bool waitFor(Pred&& pred, int timeoutMs = 5000) {
    for (int waited = 0; waited < timeoutMs; waited += 50) {
        if (pred()) return true;
        ::Sleep(50);
    }
    return pred();
}

} // namespace

// ---------------------------------------------------------------- 纯函数

TTEST(cmdline_explicit_system32_path) {
    const std::wstring line = CommandRunner::buildCommandLine(L"echo hi");
    // 必须 ::= 绝对 System32 路径开头，而不是 "cmd.exe"（PATH 解析 = 劫持面）
    EXPECT(line.rfind(L"\\" , 0) != 0);
    EXPECT(line.find(L"cmd.exe") != std::wstring::npos);
    EXPECT(line.find(L":\\") != std::wstring::npos || line[0] == L'\\');   // 绝对路径形态
    EXPECT(line.find(L"/d /s /c ") != std::wstring::npos);
    EXPECT(line.back() == L'"');
    // 命令体原样保留
    EXPECT(line.find(L"echo hi") != std::wstring::npos);
    return true;
}

TTEST(cmdline_timeout_pure_function) {
    EXPECT(CommandRunner::isTimeoutExpired(30000, 30000));    // 恰好到期
    EXPECT(CommandRunner::isTimeoutExpired(30001, 30000));    // 超过
    EXPECT(!CommandRunner::isTimeoutExpired(29999, 30000));   // 未到期
    EXPECT(!CommandRunner::isTimeoutExpired(999999, 0));      // 0 = 不限时
    return true;
}

// ---------------------------------------------------------------- 真实进程集成

TTEST(cmd_run_wait_exit_code_zero_and_nonzero) {
    CommandOptions ok;
    ok.commandLine = L"exit /b 0";
    ok.wait = true;
    ok.timeoutMs = 10000;
    const CommandResult rok = CommandRunner::run(ok);
    EXPECT(rok.started);
    EXPECT(rok.completed);
    EXPECT(!rok.timedOut);
    EXPECT(!rok.cancelled);
    EXPECT(rok.exitCode == 0);

    CommandOptions fail;
    fail.commandLine = L"exit /b 42";
    fail.wait = true;
    fail.timeoutMs = 10000;
    const CommandResult rf = CommandRunner::run(fail);
    EXPECT(rf.started);
    EXPECT(rf.completed);
    EXPECT(rf.exitCode == 42);
    return true;
}

TTEST(cmd_run_fire_and_forget_returns_immediately) {
    const auto t0 = std::chrono::steady_clock::now();
    CommandOptions opts;
    opts.commandLine = L"ping -n 30 127.0.0.1 >nul";   // 长命令：不等就不能阻塞
    opts.wait = false;
    const CommandResult r = CommandRunner::run(opts);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    EXPECT(r.started);
    EXPECT(!r.completed);          // 未等待，无完成语义
    EXPECT(elapsedMs < 3000);      // 立即返回（远小于 30s 命令时长）
    // 清理：不留 30s 的孤儿 ping —— 杀掉由该 cmd 派生的 ping 树。
    // 简化做法：再跑一条 taskkill（等待模式，确保清理完成）。
    CommandOptions kill;
    kill.commandLine = L"taskkill /f /im ping.exe >nul 2>&1";
    kill.wait = true;
    kill.timeoutMs = 10000;
    (void)CommandRunner::run(kill);
    return true;
}

TTEST(cmd_run_timeout_kills_tree) {
    const auto t0 = std::chrono::steady_clock::now();
    CommandOptions opts;
    // ping 派生为 cmd 的子进程：超时必须连树一起终止（不留孤儿）
    opts.commandLine = L"ping -n 60 127.0.0.1 >nul";
    opts.wait = true;
    opts.timeoutMs = 700;
    const CommandResult r = CommandRunner::run(opts);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    EXPECT(r.started);
    EXPECT(r.timedOut);
    EXPECT(!r.completed);
    EXPECT(elapsedMs >= 600 && elapsedMs < 4000);   // ≈700ms，不是 60s
    // 验证进程树确实被终止：等 ping 进程消失
    CommandOptions probe;
    probe.commandLine = L"tasklist /fi \"imagename eq ping.exe\" | find /i \"ping.exe\" >nul";
    probe.wait = true;
    probe.timeoutMs = 10000;
    // find 未命中返回退出码 1 → ping 已被杀
    EXPECT(waitFor([&] {
        const CommandResult p = CommandRunner::run(probe);
        return p.completed && p.exitCode != 0;
    }));
    return true;
}

TTEST(cmd_run_cancel_event_aborts_wait) {
    // 预置位取消事件：等待路径应立即返回 cancelled 并杀树
    HANDLE cancel = ::CreateEventW(nullptr, TRUE, TRUE, nullptr);   // 初始即置位
    EXPECT(cancel != nullptr);
    CommandOptions opts;
    opts.commandLine = L"ping -n 60 127.0.0.1 >nul";
    opts.wait = true;
    opts.timeoutMs = 60000;   // 不给超时，只能靠取消退出
    opts.cancelEvent = cancel;
    const auto t0 = std::chrono::steady_clock::now();
    const CommandResult r = CommandRunner::run(opts);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    EXPECT(r.cancelled);
    EXPECT(!r.completed);
    EXPECT(elapsedMs < 3000);   // 立即中止，不等 60s
    ::CloseHandle(cancel);
    CommandOptions kill;
    kill.commandLine = L"taskkill /f /im ping.exe >nul 2>&1";
    kill.wait = true;
    kill.timeoutMs = 10000;
    (void)CommandRunner::run(kill);
    return true;
}

TTEST(cmd_run_invalid_working_directory_fails) {
    CommandOptions opts;
    opts.commandLine = L"echo hi";
    opts.workingDirectory = L"Z:\\__no_such_dir_plugorbit__";
    opts.wait = true;
    const CommandResult r = CommandRunner::run(opts);
    EXPECT(!r.started);
    EXPECT(r.osError != 0);   // ERROR_DIRECTORY (267) 或同族错误
    return true;
}

TTEST(cmd_run_working_directory_is_used) {
    // 在指定工作目录里写文件，再读回来：证明 cwd 传给了子进程
    wchar_t temp[MAX_PATH]{};
    ::GetTempPathW(MAX_PATH, temp);
    const std::wstring dir = std::wstring(temp) + L"plugorbit_cmd_cwd_test";
    ::CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring file = dir + L"\\marker.txt";
    ::DeleteFileW(file.c_str());

    CommandOptions opts;
    opts.commandLine = L"echo ok > marker.txt";
    opts.workingDirectory = dir;
    opts.wait = true;
    opts.timeoutMs = 10000;
    const CommandResult r = CommandRunner::run(opts);
    EXPECT(r.started);
    EXPECT(r.completed);
    EXPECT(r.exitCode == 0);
    EXPECT(::GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES);
    ::DeleteFileW(file.c_str());
    ::RemoveDirectoryW(dir.c_str());
    return true;
}

// ---------------------------------------------------------------- JSON 往返与兼容

TTEST(cmd_step_new_fields_json_roundtrip_and_legacy_defaults) {
    // 新字段写入并读回
    RuleConfig r;
    r.id = L"cmd_fields";
    ActionStep waitStep;
    waitStep.kind = ActionStepKind::RunCommand;
    waitStep.commandLine = L"robocopy C:\\src D:\\dst /mir";
    waitStep.workingDirectory = L"C:\\src";
    waitStep.waitCompletion = true;
    waitStep.timeoutMs = 120000;
    r.addAction(waitStep);

    const auto j = modeljson::ruleToJson(r);
    EXPECT(j.contains("start_chain"));
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].waitCompletion);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].timeoutMs == 120000);
    EXPECT(back.actionsOf(ChainPhase::Start)[0].commandLine == L"robocopy C:\\src D:\\dst /mir");

    // 旧配置（无新字段）→ 缺省 wait=false + timeout=30000，行为与历史一致
    // 注意条件组结构：logic 是字符串枚举，children 数组名是 "conditions"（与 ModelJson 一致）
    const char* legacyJson =
        "{\"id\":\"old_rule\",\"name\":\"old\",\"enabled\":true,\"priority\":0,"
        "\"conditions\":{\"logic\":\"AND\",\"conditions\":[]},"
        "\"exclusions\":{\"logic\":\"AND\",\"conditions\":[]},"
        "\"start_chain\":{\"parallel\":true,\"items\":[]},"
        "\"start_chain\":{\"parallel\":true,\"items\":[{\"kind\":\"action\",\"action\":{\"kind\":\"run_command\",\"enabled\":true,"
        "\"command_line\":\"echo legacy\",\"working_directory\":\"\",\"ask_user\":false}}]}}";
    RuleConfig old;
    json::Json legacy;
    std::string jerr;
    EXPECT(json::Json::parse(legacyJson, legacy, jerr));
    EXPECT(modeljson::ruleFromJson(legacy, old, err));
    EXPECT(old.actionsOf(ChainPhase::Start).size() == 1);
    EXPECT(!old.actionsOf(ChainPhase::Start)[0].waitCompletion);        // 关键兼容断言
    EXPECT(old.actionsOf(ChainPhase::Start)[0].timeoutMs == 30000);     // 缺省 30s
    return true;
}

TTEST(cmd_step_timeout_clamped) {
    // 超限 timeout 被钳制到 0..600000（写入与读出双向）
    RuleConfig r;
    r.id = L"cmd_clamp";
    ActionStep a;
    a.kind = ActionStepKind::RunCommand;
    a.commandLine = L"echo x";
    a.timeoutMs = 99999999;
    r.addAction(a);
    ActionStep b = a;
    b.timeoutMs = -50;
    r.addAction(b);

    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start)[0].timeoutMs == 600000);
    EXPECT(back.actionsOf(ChainPhase::Start)[1].timeoutMs == 0);
    return true;
}

// ---------------------------------------------------------------- 输出捕获（第 4 轮续）

TTEST(cmd_capture_output_success) {
    CommandOptions opts;
    opts.commandLine = L"echo hello-capture && echo world-capture";
    opts.wait = true;
    opts.timeoutMs = 10000;
    opts.captureOutput = true;
    const CommandResult cr = CommandRunner::run(opts);
    EXPECT(cr.started && cr.completed && cr.exitCode == 0);
    EXPECT(cr.output.find(L"hello-capture") != std::wstring::npos);
    EXPECT(cr.output.find(L"world-capture") != std::wstring::npos);
    EXPECT(!cr.outputTruncated);
    return true;
}

TTEST(cmd_capture_output_stderr_merged) {
    CommandOptions opts;
    // stderr 输出（1>&2）应与 stdout 合并到 output
    opts.commandLine = L"echo err-line 1>&2";
    opts.wait = true;
    opts.timeoutMs = 10000;
    opts.captureOutput = true;
    const CommandResult cr = CommandRunner::run(opts);
    EXPECT(cr.started && cr.completed);
    EXPECT(cr.output.find(L"err-line") != std::wstring::npos);
    return true;
}

TTEST(cmd_capture_output_off_by_default) {
    CommandOptions opts;
    opts.commandLine = L"echo nope";
    opts.wait = true;
    opts.timeoutMs = 10000;
    // captureOutput 缺省 false：output 必须为空
    const CommandResult cr = CommandRunner::run(opts);
    EXPECT(cr.started && cr.completed);
    EXPECT(cr.output.empty());
    return true;
}

TTEST(cmd_step_capture_output_json_roundtrip) {
    RuleConfig r;
    r.id = L"cmd_cap";
    ActionStep a;
    a.kind = ActionStepKind::RunCommand;
    a.commandLine = L"echo x";
    a.captureOutput = true;
    r.addAction(a);
    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start)[0].captureOutput);
    // 旧配置缺字段 → 缺省 false 兼容
    ActionStep legacy;
    legacy.kind = ActionStepKind::RunCommand;
    legacy.commandLine = L"echo y";
    EXPECT(!legacy.captureOutput);
    return true;
}

// ---------------------------------------------------------------- PowerShell 专用步骤（第 4 轮续，审计 1.12）

TTEST(ps_cmdline_uses_powershell_path) {
    const std::wstring line = CommandRunner::buildPowerShellCommandLine(L"Write-Output hi");
    // System32\WindowsPowerShell\v1.0\powershell.exe（绝对路径，不经 PATH）
    EXPECT(line.find(L"WindowsPowerShell") != std::wstring::npos);
    EXPECT(line.find(L"powershell.exe") != std::wstring::npos);
    EXPECT(line.find(L"cmd.exe") != std::wstring::npos);          // 仍由 System32 cmd /s /c 包裹
    EXPECT(line.find(L"-NoProfile") != std::wstring::npos);
    EXPECT(line.find(L"-Command") != std::wstring::npos);
    EXPECT(line.find(L"Write-Output hi") != std::wstring::npos);
    return true;
}

TTEST(ps_run_wait_exit_code_and_output) {
    CommandOptions ok;
    ok.commandLine = L"Write-Output 'ps-probe-ok'";
    ok.wait = true;
    ok.timeoutMs = 20000;
    ok.captureOutput = true;
    ok.usePowerShell = true;
    const CommandResult cr = CommandRunner::run(ok);
    EXPECT(cr.started);
    EXPECT(cr.completed);
    EXPECT(cr.exitCode == 0);
    EXPECT(cr.output.find(L"ps-probe-ok") != std::wstring::npos);

    CommandOptions fail;
    fail.commandLine = L"exit 7";
    fail.wait = true;
    fail.timeoutMs = 20000;
    fail.usePowerShell = true;
    const CommandResult rf = CommandRunner::run(fail);
    EXPECT(rf.started && rf.completed);
    EXPECT(rf.exitCode == 7);
    return true;
}

TTEST(cmd_step_powershell_json_roundtrip) {
    RuleConfig r;
    r.id = L"ps_cfg";
    ActionStep a;
    a.kind = ActionStepKind::RunCommand;
    a.commandLine = L"Get-Date";
    a.usePowerShell = true;
    r.addAction(a);
    const auto j = modeljson::ruleToJson(r);
    RuleConfig back;
    std::wstring err;
    EXPECT(modeljson::ruleFromJson(j, back, err));
    EXPECT(back.actionsOf(ChainPhase::Start)[0].usePowerShell);
    // 旧配置缺字段 → 缺省 false 兼容（仍走 cmd）
    ActionStep legacy;
    EXPECT(!legacy.usePowerShell);
    return true;
}

void registerCommandRunnerTests() {}
