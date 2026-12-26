// PlugOrbit.Prompt —— 确认弹窗 mini exe
// ==================================================================
// 用途：daemon 在执行「标记为需用户确认」的程序启动/停止或服务动作前，
//       启动本进程弹出系统对话框征求用户同意。
//
// 设计取舍：
//   * 独立 exe 而非嵌进 daemon —— 弹窗崩溃不影响规则引擎；每次询问一个
//     进程，退出即释放；daemon 保持零 UI 线程。
//   * 用 MessageBoxW（零框架依赖），不引 TaskDialog/WinUI。
//   * 通信全部走命令行 + 退出码：IDYES(6)=执行，其它=跳过；
//     daemon 读进程退出码即可，无需回复文件。
//
// 命令行：PlugOrbit.Prompt.exe --title <标题> --message <正文>
// 退出码：6=IDYES（执行） 7=IDNO（跳过） 2=参数错误
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW（WIN32_LEAN_AND_MEAN 下 windows.h 不带 shellapi）
#include <string>

namespace {

// 命令行取参：argv 形如 ["exe", "--title", "...", "--message", "..."]
bool ReadArg(int argc, wchar_t** argv, const wchar_t* name, std::wstring& out) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], name) == 0) {
            out = argv[i + 1];
            return true;
        }
    }
    return false;
}

} // namespace

int APIENTRY wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;

    std::wstring title, message;
    const bool ok = ReadArg(argc, argv, L"--title", title) &&
                    ReadArg(argc, argv, L"--message", message);
    LocalFree(argv);
    if (!ok) return 2;

    // SYSTEMMODAL + TOPMOST：弹窗必须出现在前台（daemon 是后台进程，无窗口激活权）
    const int result = MessageBoxW(nullptr, message.c_str(), title.c_str(),
                                   MB_YESNO | MB_ICONQUESTION | MB_SYSTEMMODAL |
                                   MB_TOPMOST | MB_SETFOREGROUND);
    return result;   // IDYES=6 / IDNO=7
}
