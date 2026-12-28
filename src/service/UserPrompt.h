#pragma once
// 执行前用户确认（daemon 侧）
// ==================================================================
// 规则引擎在执行标记为「向用户询问」的动作前，启动 PlugOrbit.Prompt.exe
// 弹出确认对话框并等待结果。独立进程方案：弹窗崩溃不影响引擎，daemon
// 保持无 UI 线程；结果经进程退出码回传（IDYES=6 视为同意）。
#include <windows.h>
#include <string>

namespace hl {

class UserPrompt {
public:
    /// <summary>
    /// 弹出确认框询问用户。返回 true = 用户同意执行。
    /// 超时、Prompt.exe 缺失或失败一律返回 false（安全侧：不执行）。
    /// </summary>
    /// <param name="title">对话框标题</param>
    /// <param name="message">询问正文（两行：动作说明 + 对象）</param>
    /// <param name="timeoutMs">等待用户响应的超时；超时视为拒绝</param>
    /// <param name="cancelEvent">可选：手动重置事件句柄，置位时立即终止弹窗并返回 false
    /// （daemon 退出时用于中止仍在等待的确认，不必等满超时）</param>
    static bool confirm(const std::wstring& title, const std::wstring& message,
                        DWORD timeoutMs = 60000, HANDLE cancelEvent = nullptr);

    /// <summary>按 UI 语言设置选择中/英文案后弹出确认框（与托盘菜单同一注册表键）。</summary>
    static bool confirmLocalized(const std::wstring& enTitle, const std::wstring& enMessage,
                                 const std::wstring& zhTitle, const std::wstring& zhMessage,
                                 DWORD timeoutMs = 60000, HANDLE cancelEvent = nullptr);
};

} // namespace hl
