#pragma once
// 命令执行器：动作链 RunCommand 的执行内核。
//
// 设计目标（对应审计 R1/R2）：
//   1. cmd.exe 显式取自 GetSystemDirectory，不经 PATH 解析 —— 消除劫持面；
//   2. CREATE_NO_WINDOW —— 后台 daemon 触发时不闪控制台窗口
//      （旧实现仅 STARTF_USESHOWWINDOW/SW_HIDE，对控制台子系统进程不可靠）；
//   3. 可选等待：分片等待退出 + 取消事件 + 超时；超时经 Job Object
//      终止整个进程树（cmd /c 派生的子进程一并回收，不留孤儿）；
//   4. 退出码即结果：0 = 成功，非 0 = 失败（带码）。
//
// 命令语义保持与「运行」对话框一致：完整命令行字符串交给 cmd 解释
// （重定向、&&、环境变量展开均可用）。这是设计选择而非疏漏：
// 本命令来自用户在规则编辑器里亲手填写的内容，与自启动项命令同级别信任，
// 不做白名单（会破坏既有用法）；可选的执行前确认由 ActionStep.askUser 承担。
//
// 纯逻辑边界：buildCommandLine / isTimeoutExpired 为纯函数，供单元测试。
// Job Object 与等待路径只在真实进程上生效（集成验证见 CommandRunnerTests）。
#include <string>
#include <windows.h>

namespace hl {

struct CommandResult {
    bool started = false;      // CreateProcess 是否成功
    bool completed = false;    // 等待路径：进程是否在超时前退出（wait=false 恒 false）
    bool timedOut = false;     // 等待路径：是否因超时终止进程树
    bool cancelled = false;    // 等待路径：是否因取消事件中止（进程树同样被终止）
    int exitCode = 0;          // completed 时的进程退出码；其余为 0
    DWORD osError = 0;         // started=false 时的 GetLastError()
    // 输出捕获（第 4 轮续新增）：captureOutput=true 且 wait=true 时，stdout+stderr 合并
    // 捕获为 UTF-8 解码后的文本（上限 64KB，超出截断并标记）。其余情况为空。
    std::wstring output;
    bool outputTruncated = false;
};

struct CommandOptions {
    std::wstring commandLine;      // 命令行（原样交给 cmd，不含 cmd 前缀）
    std::wstring workingDirectory; // 可空：默认 daemon 当前目录
    bool wait = false;             // true=等待退出并读取退出码；false=即发即忘（兼容旧语义）
    DWORD timeoutMs = 30000;       // wait=true 时生效；0 = 不限时（仍可被取消事件中止）
    HANDLE cancelEvent = nullptr;  // 可空：置位后立即终止进程树并返回 cancelled
    // 捕获 stdout+stderr（仅 wait=true 生效；即发即忘路径不支持，见 CommandResult.output 注释）
    bool captureOutput = false;
    // PowerShell 专用步骤（第 4 轮续，审计 1.12）：true 时把 commandLine 作为
    // -Command 脚本交给 Windows PowerShell（System32\WindowsPowerShell\v1.0\powershell.exe，
    // 不经 PATH），仍由 cmd /s /c 包裹以保证引号/管道/重定向语义统一。
    bool usePowerShell = false;
};

class CommandRunner {
public:
    /// <summary>
    /// 构造最终命令行（含 cmd 前缀）。供执行与单测共用：
    ///   <sys32>\cmd.exe /d /s /c "<command>"
    /// /d 跳过 AutoRun 注册表项（防止用户机器上的 cmd 钩子拖慢/干扰自动化）；
    /// /s /c "..." 保留原样引号语义（与「运行」对话框一致）。
    /// </summary>
    static std::wstring buildCommandLine(const std::wstring& command);

    /// <summary>
    /// PowerShell 专用命令行：<sys32>\WindowsPowerShell\v1.0\powershell.exe -NoProfile
    /// -ExecutionPolicy Bypass -NonInteractive -Command "&lt;command&gt;"。
    /// 由 cmd /s /c 包裹（与 RunCommand 共用同一执行/超时/取消/输出捕获内核）。
    /// </summary>
    static std::wstring buildPowerShellCommandLine(const std::wstring& command);

    /// <summary>System32 下 cmd.exe 的完整路径（GetSystemDirectory + "\\cmd.exe"）。</summary>
    static std::wstring systemCmdPath();

    /// <summary>Windows PowerShell 的完整路径（System32\WindowsPowerShell\v1.0\powershell.exe）。</summary>
    static std::wstring systemPowerShellPath();

    /// <summary>纯函数：等待是否已超时（elapsedMs >= timeoutMs 且 timeoutMs > 0）。</summary>
    static bool isTimeoutExpired(DWORD elapsedMs, DWORD timeoutMs);

    /// <summary>
    /// 执行命令。阻塞时间 = 等待路径的最长 timeoutMs（或取消/退出时刻），
    /// 调用方（规则动作线程）需自行保证不在 UI 线程调用。
    /// </summary>
    static CommandResult run(const CommandOptions& opts);
};

} // namespace hl
