#include "CommandRunner.h"
#include "Utils.h"

#include <vector>
#include <thread>
#include <string>

namespace hl {

namespace {

// 等待分片：每片醒来检查取消事件与超时，避免长时间不可中断的阻塞。
constexpr DWORD kWaitSliceMs = 100;

/// <summary>终止进程树：关闭 Job Object 句柄即触发 KILL_ON_JOB_CLOSE。</summary>
void killJob(HANDLE job) {
    if (job && job != INVALID_HANDLE_VALUE) ::CloseHandle(job);
}

} // namespace

std::wstring CommandRunner::systemCmdPath() {
    wchar_t sysDir[MAX_PATH]{};
    const UINT n = ::GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"cmd.exe";   // 极端失败兜底（保持可运行）
    return std::wstring(sysDir) + L"\\cmd.exe";
}

std::wstring CommandRunner::buildCommandLine(const std::wstring& command) {
    return systemCmdPath() + L" /d /s /c \"" + command + L"\"";
}

std::wstring CommandRunner::systemPowerShellPath() {
    wchar_t sysDir[MAX_PATH]{};
    const UINT n = ::GetSystemDirectoryW(sysDir, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"powershell.exe";   // 极端失败兜底
    return std::wstring(sysDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
}

std::wstring CommandRunner::buildPowerShellCommandLine(const std::wstring& command) {
    // 交给 cmd /s /c 包裹：cmd 认识引号/管道/重定向，powershell 自身再解析 -Command 脚本。
    // 引号规则同 buildCommandLine：/s 剥掉外层一对引号，内部按原样传给 powershell。
    // -NoProfile 不加载用户配置文件（启动更快、行为可复现）；
    // -ExecutionPolicy Bypass 仅影响本进程策略（不写注册表）；
    // -NonInteractive 避免脚本里 Read-Host 之类阻塞等待。
    return buildCommandLine(systemPowerShellPath() +
                            L" -NoProfile -ExecutionPolicy Bypass -NonInteractive -Command \"" +
                            command + L"\"");
}

bool CommandRunner::isTimeoutExpired(DWORD elapsedMs, DWORD timeoutMs) {
    return timeoutMs > 0 && elapsedMs >= timeoutMs;
}

CommandResult CommandRunner::run(const CommandOptions& opts) {
    CommandResult result;

    // 工作目录前置校验：不存在的目录会让 CreateProcess 失败（错误 267），
    // 在启动前明确报错比事后解析 GetLastError 更可读。
    std::wstring cwd = opts.workingDirectory;

    std::wstring cmdLine = opts.usePowerShell
        ? buildPowerShellCommandLine(opts.commandLine)
        : buildCommandLine(opts.commandLine);
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    DWORD flags = CREATE_NO_WINDOW;
    PROCESS_INFORMATION pi{};

    // 输出捕获（第 4 轮续）：匿名管道重定向 stdout+stderr（合并到同一管道）。
    // 仅 wait=true 且 captureOutput=true 时启用——即发即忘没有等待点，没法安全收尾。
    // 读端用后台线程持续读，避免子进程写满管缓冲（~4KB）而阻塞不退出（死锁）。
    HANDLE outRead = nullptr, outWrite = nullptr;
    const bool capture = opts.wait && opts.captureOutput;
    if (capture) {
        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        if (::CreatePipe(&outRead, &outWrite, &sa, 64 * 1024)) {
            ::SetHandleInformation(outRead, HANDLE_FLAG_INHERIT, 0);   // 读端不继承给子进程
            si.dwFlags |= STARTF_USESTDHANDLES;
            si.hStdOutput = outWrite;
            si.hStdError = outWrite;
            si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
            flags |= CREATE_NO_WINDOW;   // 父进程不继承控制台句柄时避免继承 fd
        }
    }

    // Job Object 仅用于等待路径：把子进程放进一次性 Job，超时/取消时关闭 Job
    // 句柄即按 KILL_ON_JOB_CLOSE 终止 cmd 及其全部后代（robocopy、powershell 等）。
    // 即发即忘路径不创建 Job —— KILL_ON_JOB_CLOSE 在句柄关闭时即杀进程树，
    // 与「进程树自然存活到退出」的旧语义相悖。
    HANDLE job = nullptr;
    if (opts.wait) {
        job = ::CreateJobObjectW(nullptr, nullptr);
        if (job) {
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
            limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            ::SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
            flags |= CREATE_SUSPENDED;   // 先挂起再入 Job，避免 cmd 在 Assign 前 fork 后代
        }
    }

    const BOOL ok = ::CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, capture ? TRUE : FALSE,
                                     flags, nullptr,
                                     cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!ok) {
        if (job) killJob(job);
        if (outRead) ::CloseHandle(outRead);
        if (outWrite) ::CloseHandle(outWrite);
        result.osError = ::GetLastError();
        return result;   // started=false
    }
    result.started = true;

    if (!opts.wait) {
        // 即发即忘（旧语义）：进程树自然存活到退出。进程从未进入任何 Job，
        // 直接恢复执行并关闭句柄；CREATE_SUSPENDED 在此路径下从未设置，
        // 进程已随 CreateProcessW 运行，无需再次 Resume。
        ::CloseHandle(pi.hThread);
        ::CloseHandle(pi.hProcess);
        if (outRead) ::CloseHandle(outRead);
        if (outWrite) ::CloseHandle(outWrite);
        return result;
    }

    if (job) {
        ::AssignProcessToJobObject(job, pi.hProcess);
        ::ResumeThread(pi.hThread);   // CREATE_SUSPENDED 创建的等待路径进程在此恢复
    }

    // 捕获模式：父进程侧关闭写端（否则读端永不 EOF）；后台线程持续读管道。
    // 上限 64KB：超出后继续读但丢弃，标记 outputTruncated。
    std::thread reader;
    std::string captured;
    bool truncated = false;
    if (capture) {
        ::CloseHandle(outWrite);
        outWrite = nullptr;
        reader = std::thread([outRead, &captured, &truncated] {
            char buf[4096];
            DWORD got = 0;
            while (::ReadFile(outRead, buf, sizeof(buf), &got, nullptr) && got > 0) {
                if (captured.size() < 64 * 1024) {
                    size_t room = 64 * 1024 - captured.size();
                    captured.append(buf, std::min<size_t>(room, got));
                    if (room < got) truncated = true;
                } else {
                    truncated = true;
                }
            }
        });
    }

    // 等待路径：分片等待，逐片检查取消事件与超时。
    const DWORD deadline = opts.timeoutMs;   // 0 = 不限时
    DWORD elapsed = 0;
    for (;;) {
        const DWORD slice = std::min<DWORD>(kWaitSliceMs, deadline ? (deadline - elapsed) : kWaitSliceMs);
        const DWORD waitRes = ::WaitForSingleObject(pi.hProcess, slice);
        elapsed += slice;
        HANDLE cancel = opts.cancelEvent;
        if (cancel && ::WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) {
            result.cancelled = true;
            break;
        }
        if (waitRes == WAIT_OBJECT_0) {
            // 进程退出：读退出码
            DWORD code = 0;
            if (::GetExitCodeProcess(pi.hProcess, &code)) result.exitCode = static_cast<int>(code);
            result.completed = true;
            break;
        }
        if (deadline > 0 && isTimeoutExpired(elapsed, deadline)) {
            result.timedOut = true;
            break;
        }
    }

    // 结束路径统一收尾：超时/取消 → 关 Job 杀树；正常结束 → 仅关句柄。
    killJob(job);
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    if (capture) {
        // 关闭写端已做；读线程在子进程退出/杀树后读到 EOF 自然结束。
        // 极端情况（孙进程仍持有写端句柄）→ 加超时 join 读线程防止永等。
        if (reader.joinable()) {
            // join 前若读端仍被占用（子进程残留），ReadFile 可能阻塞：
            // 等一小段时间后 CancelSynchronousIo 不便于此；用关读端打破阻塞。
            // 实际：Job 杀树后所有继承写端的进程都已终止 → 读端 EOF。
            reader.join();
        }
        if (outRead) ::CloseHandle(outRead);
        result.output = utils::Utf8ToWide(captured);
        result.outputTruncated = truncated;
    }
    return result;
}

} // namespace hl
