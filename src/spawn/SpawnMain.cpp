// PlugOrbit.Spawn.exe — 分离启动中间进程（秒退）。
//
// 目的：切断任务管理器「进程」页的父子分组。
//   Win11 任务管理器把无窗口（或被父应用拉起的）子进程嵌套在父应用组里，
//   并把它们的内存计入组合计。daemon 直接 CreateProcess 启动的程序会
//   全部挂在 PlugOrbit 组下，内存看起来被 PlugOrbit「吃掉」。
//
// 机制：daemon → Spawn.exe（本进程，创建目标后立即退出）→ 目标程序。
//   目标进程的父进程 PID 指向一个已经不存在的 Spawn，父链断裂后
//   任务管理器把它当独立应用显示、内存单独计。
//
// 参数协议（命令行只放 ASCII Base64，规避引号往返损耗，且无需自定义环境块）：
//   argv[1] = Base64(UTF-16LE 的 4 段 NUL 分隔串)：
//     <workDir>\0<show:0|1|2>\0<exe>\0<arguments>\0
//   stdout 单行结果，daemon 通过匿名管道读取：
//     OK <pid> <creationTime_dwHigh> <creationTime_dwLow>
//     ERR <lastError>
//
// 退出码：0 = 成功创建目标；1 = 参数/创建失败（详见 stdout ERR 行）。
#include <windows.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace {

// Base64 解码到字节串（只接受合法字符集，忽略空白）。
std::vector<unsigned char> base64Decode(const std::string& in) {
    static const char kTable[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int decode[256];
    for (int i = 0; i < 256; ++i) decode[i] = -1;
    for (int i = 0; i < 64; ++i) decode[(unsigned char)kTable[i]] = i;

    std::vector<unsigned char> out;
    out.reserve(in.size() * 3 / 4);
    unsigned acc = 0;
    int bits = 0;
    for (char ch : in) {
        if (ch == '=' || ch == '\r' || ch == '\n' || ch == ' ' || ch == '\t') continue;
        const int v = decode[(unsigned char)ch];
        if (v < 0) return {};
        acc = (acc << 6) | static_cast<unsigned>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<unsigned char>((acc >> bits) & 0xFF));
        }
    }
    return out;
}

// 把 UTF-16LE 字节流拆成 NUL 分隔的宽字符串段。
std::vector<std::wstring> splitWide(const std::vector<unsigned char>& bytes) {
    std::vector<std::wstring> parts;
    if (bytes.size() % 2 != 0) return parts;
    std::wstring cur;
    for (size_t i = 0; i < bytes.size(); i += 2) {
        const wchar_t ch = static_cast<wchar_t>(bytes[i] | (bytes[i + 1] << 8));
        if (ch == L'\0') { parts.push_back(cur); cur.clear(); }
        else cur.push_back(ch);
    }
    if (!cur.empty()) parts.push_back(cur);
    return parts;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argv[1][0] == L'\0') {
        fwprintf(stdout, L"ERR 87\n");   // ERROR_INVALID_PARAMETER
        fflush(stdout);
        return 1;
    }
    // 宽字符转 ASCII（Base64 必为 ASCII，用 WideCharToMultiByte 兼容各种代码页）
    char ansi[32768]{};
    const int n = WideCharToMultiByte(CP_ACP, 0, argv[1], -1, ansi, sizeof(ansi), nullptr, nullptr);
    if (n <= 1) {
        fwprintf(stdout, L"ERR 87\n");
        fflush(stdout);
        return 1;
    }
    const auto parts = splitWide(base64Decode(std::string(ansi, n - 1)));
    if (parts.size() < 4 || parts[2].empty()) {
        fwprintf(stdout, L"ERR 87\n");
        fflush(stdout);
        return 1;
    }
    const std::wstring& workDir = parts[0];
    const int show = _wtoi(parts[1].c_str());
    const std::wstring& exe = parts[2];
    const std::wstring& args = parts[3];
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        fwprintf(stdout, L"ERR 2\n");    // ERROR_FILE_NOT_FOUND
        fflush(stdout);
        return 1;
    }

    // 命令行：目标路径始终加引号 + 参数原样附加（与 ProcessLauncher 直接启动一致）
    std::wstring cmdLine = L"\"" + exe + L"\"";
    if (!args.empty()) {
        cmdLine += L" ";
        cmdLine += args;
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    if (show == 1 || show == 2) {
        si.dwFlags |= STARTF_USESHOWWINDOW;
        si.wShowWindow = show == 2 ? SW_HIDE : SW_MINIMIZE;
    }

    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back(L'\0');
    // lpEnvironment = nullptr：自然继承 daemon 完整环境（PATH/APPDATA/TEMP/...）
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NEW_PROCESS_GROUP, nullptr,
                        workDir.empty() ? nullptr : workDir.c_str(), &si, &pi)) {
        fwprintf(stdout, L"ERR %lu\n", GetLastError());
        fflush(stdout);
        return 1;
    }

    // 输出 PID + 创建时间（归属登记用），随后立即退出，不留父链。
    FILETIME ftCreate{}, ftExit{}, ftKernel{}, ftUser{};
    if (!GetProcessTimes(pi.hProcess, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
        ftCreate = {};
    }
    fwprintf(stdout, L"OK %lu %lu %lu\n",
             pi.dwProcessId, ftCreate.dwHighDateTime, ftCreate.dwLowDateTime);
    fflush(stdout);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    // 不等待目标进程：本进程立刻退出，目标由系统独立接管。
    return 0;
}
