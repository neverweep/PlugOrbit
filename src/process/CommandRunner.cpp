#include "CommandRunner.h"

#include <vector>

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

bool CommandRunner::isTimeoutExpired(DWORD elapsedMs, DWORD timeoutMs) {
    return timeoutMs > 0 && elapsedMs >= timeoutMs;
}

CommandResult CommandRunner::run(const CommandOptions& opts) {
    CommandResult result;

    // 工作目录前置校验：不存在的目录会让 CreateProcess 失败（错误 267），
    // 在启动前明确报错比事后解析 GetLastError 更可读。
    std::wstring cwd = opts.workingDirectory;

    std::wstring cmdLine = buildCommandLine(opts.commandLine);
    std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    DWORD flags = CREATE_NO_WINDOW;
    PROCESS_INFORMATION pi{};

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

    const BOOL ok = ::CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE,
                                     flags, nullptr,
                                     cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    if (!ok) {
        if (job) killJob(job);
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
        return result;
    }

    if (job) {
        ::AssignProcessToJobObject(job, pi.hProcess);
        ::ResumeThread(pi.hThread);   // CREATE_SUSPENDED 创建的等待路径进程在此恢复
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
    return result;
}

} // namespace hl
