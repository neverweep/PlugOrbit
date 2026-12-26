// PlugOrbit 验收测试目标程序。
// 用途：作为"被硬件事件拉起的程序"，供真机验收脚本验证
// 启动 → 归属登记 → 断开关闭 的完整链路。
//
// 之所以不用 notepad 等系统程序：Windows 11 上 notepad/calc 已是打包应用，
// 启动器进程会立即退出并交给另一个进程接管，归属关系会丢失，无法稳定断言。
//
// 用法：HLTestTarget.exe [--pidfile <路径>]
//   --pidfile 指定时把自身 PID 写入该文件，便于脚本核对。
#include <windows.h>
#include <string>
#include <cstdio>

static const wchar_t kClassName[] = L"PlugOrbitTestTargetWnd";

static LRESULT CALLBACK TargetProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int) {
    // 解析 --pidfile
    std::wstring pidFile;
    {
        std::wstring cmd = lpCmdLine ? lpCmdLine : L"";
        const std::wstring key = L"--pidfile";
        size_t pos = cmd.find(key);
        if (pos != std::wstring::npos) {
            pos = cmd.find(L'=', pos);
            if (pos != std::wstring::npos) {
                size_t start = pos + 1;
                size_t end = cmd.find(L' ', start);
                pidFile = cmd.substr(start, (end == std::wstring::npos) ? std::wstring::npos : end - start);
            }
        }
    }
    if (!pidFile.empty()) {
        FILE* f = nullptr;
        _wfopen_s(&f, pidFile.c_str(), L"w");
        if (f) {
            fprintf(f, "%lu\n", static_cast<unsigned long>(GetCurrentProcessId()));
            fclose(f);
        }
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = TargetProc;
    wc.hInstance = hInst;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    if (!RegisterClassExW(&wc)) return 1;

    HWND hwnd = CreateWindowExW(0, kClassName, L"PlugOrbit Test Target",
                                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                                420, 220, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 1;
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
