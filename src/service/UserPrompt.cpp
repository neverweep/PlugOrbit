#include "UserPrompt.h"

namespace hl {

namespace {

/// <summary>取当前模块所在目录下的 Prompt.exe 绝对路径。</summary>
std::wstring promptExePath() {
    wchar_t buf[MAX_PATH]{};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring dir(buf);
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos) dir.resize(pos + 1);
    return dir + L"PlugOrbit.Prompt.exe";
}

/// <summary>命令行参数引号内的双引号替换单引号，避免解析歧义（配置文本几乎不含引号）。</summary>
std::wstring sanitize(const std::wstring& s) {
    std::wstring out = s;
    for (auto& c : out) {
        if (c == L'"') c = L'\'';
        if (c == L'\r' || c == L'\n') c = L' ';
    }
    return out;
}

/// <summary>与 UI L10n.SelectedLanguage / 托盘菜单共用的语言判定。</summary>
bool promptChinese() {
    wchar_t buf[32]{};
    DWORD n = GetEnvironmentVariableW(L"HL_TRAY_LANG", buf, 32);
    std::wstring sel;
    if (n > 0 && n < 32) {
        sel = buf;
    } else {
        wchar_t reg[32]{};
        DWORD size = sizeof(reg);
        if (RegGetValueW(HKEY_CURRENT_USER, L"SOFTWARE\\PlugOrbit\\UI", L"Language",
                         RRF_RT_REG_SZ, nullptr, reg, &size) == ERROR_SUCCESS) {
            sel = reg;
        }
    }
    if (sel == L"zh-CN") return true;
    if (sel == L"en-US") return false;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_CHINESE;
}

} // namespace

bool UserPrompt::confirmLocalized(const std::wstring& enTitle, const std::wstring& enMessage,
                                  const std::wstring& zhTitle, const std::wstring& zhMessage,
                                  DWORD timeoutMs, HANDLE cancelEvent) {
    return promptChinese() ? confirm(zhTitle, zhMessage, timeoutMs, cancelEvent)
                           : confirm(enTitle, enMessage, timeoutMs, cancelEvent);
}

bool UserPrompt::confirm(const std::wstring& title, const std::wstring& message,
                         DWORD timeoutMs, HANDLE cancelEvent) {
    const std::wstring exe = promptExePath();

    // 命令行：--title "<标题>" --message "<正文>"（正文由 sanitize 去除歧义字符）
    std::wstring cmd = L"\"" + exe + L"\" --title \"" + sanitize(title) +
                       L"\" --message \"" + sanitize(message) + L"\"";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Prompt.exe 返回 6（IDYES）= 同意；7（IDNO）/2（错误）= 拒绝
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        // exe 缺失或启动失败：安全侧返回拒绝，调用方记录日志并跳过执行
        return false;
    }

    DWORD wait = WAIT_TIMEOUT;
    if (cancelEvent) {
        HANDLE handles[2] = { pi.hProcess, cancelEvent };
        wait = WaitForMultipleObjects(2, handles, FALSE, timeoutMs);
        // 进程先退出 = 用户给出了答案（WAIT_OBJECT_0）；
        // 取消事件置位或超时 = 视为拒绝（WAIT_OBJECT_0 + 1 / WAIT_TIMEOUT）
    } else {
        wait = WaitForSingleObject(pi.hProcess, timeoutMs);
    }

    DWORD code = 0;
    if (wait != WAIT_OBJECT_0) {
        // 用户超时未响应 / daemon 正在退出：终止弹窗进程并按拒绝处理
        // （不静默执行用户未确认的动作）
        TerminateProcess(pi.hProcess, 7);
        WaitForSingleObject(pi.hProcess, 3000);
        code = 7;
    } else {
        GetExitCodeProcess(pi.hProcess, &code);
    }

    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code == IDYES;
}

} // namespace hl
