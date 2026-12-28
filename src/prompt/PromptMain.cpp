// PlugOrbit.Prompt —— 确认弹窗 mini exe
// ==================================================================
// 用途：daemon 在执行「标记为需用户确认」的程序启动/停止或服务动作前，
//       启动本进程弹出确认对话框征求用户同意。
//
// 设计取舍：
//   * 独立 exe 而非嵌进 daemon —— 弹窗崩溃不影响规则引擎；每次询问一个
//     进程，退出即释放；daemon 保持零 UI 线程。
//   * 自绘轻量 Win32 对话框（零框架依赖），配色与 PlugOrbit WinUI 3 的
//     深/浅色卡片一致，按钮文案与窗口语言跟随 UI 语言设置。
//   * 通信全部走命令行 + 退出码：IDYES(6)=执行，其它=跳过；
//     daemon 读进程退出码即可，无需回复文件。
//
// 命令行：PlugOrbit.Prompt.exe --title <标题> --message <正文>
// 退出码：6=IDYES（执行） 7=IDNO（跳过） 2=参数错误
#include <windows.h>
#include <shellapi.h>   // CommandLineToArgvW（WIN32_LEAN_AND_MEAN 下 windows.h 不带 shellapi）
#include <algorithm>
#include <string>

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) static_cast<int>(static_cast<short>(LOWORD(lp)))
#define GET_Y_LPARAM(lp) static_cast<int>(static_cast<short>(HIWORD(lp)))
#endif

namespace {

// ===== 命令行取参 =====
bool ReadArg(int argc, wchar_t** argv, const wchar_t* name, std::wstring& out) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (wcscmp(argv[i], name) == 0) {
            out = argv[i + 1];
            return true;
        }
    }
    return false;
}

// ===== 语言：与 UI L10n.SelectedLanguage / 托盘菜单共用的注册表键 =====
bool useChinese() {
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

// ===== 主题：读同目录 config/settings.json 的 theme（system/light/dark） =====
bool useDarkTheme() {
    wchar_t overrideTheme[32]{};
    DWORD n = GetEnvironmentVariableW(L"HL_TRAY_THEME", overrideTheme, 32);
    if (n > 0 && n < 32) {
        if (wcscmp(overrideTheme, L"dark") == 0) return true;
        if (wcscmp(overrideTheme, L"light") == 0) return false;
    }

    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) > 0) {
        std::wstring p(exePath);
        size_t pos = p.find_last_of(L"\\/");
        if (pos != std::wstring::npos) {
            p.resize(pos + 1);
            p += L"config\\settings.json";
            FILE* f = nullptr;
            if (_wfopen_s(&f, p.c_str(), L"rb") == 0 && f) {
                std::string content;
                char buf[4096];
                size_t got = 0;
                while ((got = fread(buf, 1, sizeof(buf), f)) > 0) content.append(buf, got);
                fclose(f);
                auto findTheme = [](const std::string& s, const char* val) {
                    size_t k = s.find("\"theme\"");
                    if (k == std::string::npos) return false;
                    size_t v = s.find(val, k);
                    return v != std::string::npos && v - k < 64;
                };
                if (findTheme(content, "\"dark\"")) return true;
                if (findTheme(content, "\"light\"")) return false;
            }
        }
    }
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

// ===== 配色：对齐 Colors.xaml 的语义色 =====
struct ThemeColors {
    COLORREF bg, border, text, subtleText, secondaryBg, secondaryBorder, accent, onAccent;
};

ThemeColors themeColors(bool dark) {
    // 与 WinUI 3 的 AccentFillColorDefaultBrush 对齐：
    // Explorer\Accent\AccentPalette 第 2 组 (bytes 4..6) 为深色强调色，
    // 第 4 组 (bytes 12..14) 为浅色强调色；AccentColorMenu 与之不同，勿用。
    COLORREF accent = dark ? RGB(0x4C, 0xC2, 0xFF) : RGB(0x00, 0x78, 0xD4);
    BYTE palette[32]{};
    DWORD size = sizeof(palette);
    if (RegGetValueW(HKEY_CURRENT_USER,
                     L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                     L"AccentPalette", RRF_RT_REG_BINARY, nullptr, palette, &size) == ERROR_SUCCESS &&
        size >= 16) {
        const int off = dark ? 4 : 12;
        COLORREF sys = RGB(palette[off], palette[off + 1], palette[off + 2]);
        if (GetRValue(sys) + GetGValue(sys) + GetBValue(sys) > 60) accent = sys;
    }
    if (dark) {
        return {RGB(0x2B, 0x2B, 0x2B), RGB(0x45, 0x45, 0x45), RGB(0xF3, 0xF3, 0xF3),
                RGB(0xC5, 0xC5, 0xC5), RGB(0x3F, 0x3F, 0x3F), RGB(0x54, 0x54, 0x54),
                accent, RGB(0xFF, 0xFF, 0xFF)};
    }
    return {RGB(0xF5, 0xF5, 0xF5), RGB(0xD5, 0xD5, 0xD5), RGB(0x1B, 0x1B, 0x1B),
            RGB(0x5C, 0x5C, 0x5C), RGB(0xE4, 0xE4, 0xE4), RGB(0xC5, 0xC5, 0xC5),
            accent, RGB(0xFF, 0xFF, 0xFF)};
}

// ===== 窗口状态 =====
struct PromptState {
    std::wstring title;
    std::wstring message;
    bool chinese = false;
    ThemeColors c{};
    int scale = 10;          // scale / 10 = DPI 缩放
    int width = 0, height = 0;
    RECT btnYes{}, btnNo{};
    bool hoverYes = false, hoverNo = false;
    int result = IDNO;
    HFONT fontTitle = nullptr, fontBody = nullptr, fontButton = nullptr;
};

PromptState* stateFrom(HWND hwnd) {
    return reinterpret_cast<PromptState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

int px(const PromptState& s, int v) { return (v * s.scale + 5) / 10; }

HFONT makeFont(const wchar_t* face, int pt, int weight, int dpi) {
    return CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

void paint(HWND hwnd, PromptState& s) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    if (!dc) return;

    const int W = s.width, H = s.height;
    const int pad = px(s, 24);
    const int radius = px(s, 8);

    // 圆角卡片背景 + 1px 描边
    HBRUSH bg = CreateSolidBrush(s.c.bg);
    HPEN border = CreatePen(PS_SOLID, 1, s.c.border);
    HBRUSH oldBg = (HBRUSH)SelectObject(dc, bg);
    HPEN oldPen = (HPEN)SelectObject(dc, border);
    RoundRect(dc, 0, 0, W, H, radius, radius);
    SelectObject(dc, oldBg);
    SelectObject(dc, oldPen);
    DeleteObject(bg);
    DeleteObject(border);

    SetBkMode(dc, TRANSPARENT);

    // 顶部：Accent 竖条 + 标题（零字体依赖，与 UI 卡片语义一致）
    const int titleY = px(s, 22);
    HBRUSH bar = CreateSolidBrush(s.c.accent);
    HBRUSH oldBar = (HBRUSH)SelectObject(dc, bar);
    Rectangle(dc, pad, titleY + px(s, 3), pad + px(s, 3), titleY + px(s, 25));
    SelectObject(dc, oldBar);
    DeleteObject(bar);
    HFONT oldFont = (HFONT)SelectObject(dc, s.fontTitle);
    SetTextColor(dc, s.c.text);
    RECT titleRect = {pad + px(s, 14), titleY, W - pad, titleY + px(s, 28)};
    DrawTextW(dc, s.title.c_str(), -1, &titleRect,
              DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);

    // 分隔线
    const int divY = titleY + px(s, 40);
    HPEN divPen = CreatePen(PS_SOLID, 1, s.c.border);
    HPEN oldDiv = (HPEN)SelectObject(dc, divPen);
    MoveToEx(dc, pad, divY, nullptr);
    LineTo(dc, W - pad, divY);
    SelectObject(dc, oldDiv);
    DeleteObject(divPen);

    // 正文（自动换行，底部止于按钮区上方）
    RECT body = {pad, divY + px(s, 18), W - pad, s.btnYes.top - px(s, 12)};
    SelectObject(dc, s.fontBody);
    SetTextColor(dc, s.c.subtleText);
    DrawTextW(dc, s.message.c_str(), -1, &body,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_NOPREFIX);

    // 底部按钮：右对齐，「是」为 Accent 主按钮，「否」为次要按钮
    auto drawButton = [&](const RECT& r, bool primary, bool hover, const wchar_t* label) {
        COLORREF fill = primary ? s.c.accent : s.c.secondaryBg;
        COLORREF line = primary ? s.c.accent : s.c.secondaryBorder;
        if (hover) {
            // 悬停轻微提亮/压暗（仅调整每通道 12）
            auto shade = [](COLORREF col, bool darkBase, bool primaryBtn) {
                int d = primaryBtn ? (darkBase ? 12 : -12) : 12;
                int R = std::clamp(GetRValue(col) + d, 0, 255);
                int G = std::clamp(GetGValue(col) + d, 0, 255);
                int B = std::clamp(GetBValue(col) + d, 0, 255);
                return RGB(R, G, B);
            };
            fill = shade(fill, s.c.bg == RGB(0x2B, 0x2B, 0x2B), primary);
        }
        HBRUSH b = CreateSolidBrush(fill);
        HPEN p = CreatePen(PS_SOLID, 1, line);
        HBRUSH ob = (HBRUSH)SelectObject(dc, b);
        HPEN op = (HPEN)SelectObject(dc, p);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, px(s, 6), px(s, 6));
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(b);
        DeleteObject(p);

        SelectObject(dc, s.fontButton);
        SetTextColor(dc, primary ? s.c.onAccent : s.c.text);
        DrawTextW(dc, label, -1, (LPRECT)&r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    };
    drawButton(s.btnYes, true, s.hoverYes, s.chinese ? L"\u662F" : L"Yes");
    drawButton(s.btnNo, false, s.hoverNo, s.chinese ? L"\u5426" : L"No");

    SelectObject(dc, oldFont);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK promptWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    PromptState* s = stateFrom(hwnd);
    switch (msg) {
    case WM_PAINT:
        if (s) paint(hwnd, *s);
        return 0;
    case WM_MOUSEMOVE: {
        if (!s) return 0;
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        bool hy = PtInRect(&s->btnYes, pt) != FALSE;
        bool hn = PtInRect(&s->btnNo, pt) != FALSE;
        if (hy != s->hoverYes || hn != s->hoverNo) {
            s->hoverYes = hy;
            s->hoverNo = hn;
            SetCursor(LoadCursorW(nullptr, (hy || hn) ? IDC_HAND : IDC_ARROW));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (!s) return 0;
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (PtInRect(&s->btnYes, pt)) { s->result = IDYES; DestroyWindow(hwnd); }
        else if (PtInRect(&s->btnNo, pt)) { s->result = IDNO; DestroyWindow(hwnd); }
        return 0;
    }
    case WM_KEYDOWN:
        if (wParam == VK_RETURN && s) { s->result = IDYES; DestroyWindow(hwnd); }
        else if (wParam == VK_ESCAPE && s) { s->result = IDNO; DestroyWindow(hwnd); }
        return 0;
    case WM_CLOSE:
        if (s) s->result = IDNO;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

} // namespace

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int) {
    // 系统增强 DPI 感知，避免高分屏下自绘窗口模糊
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;

    PromptState state;
    const bool ok = ReadArg(argc, argv, L"--title", state.title) &&
                    ReadArg(argc, argv, L"--message", state.message);
    LocalFree(argv);
    if (!ok) return 2;

    state.chinese = useChinese();
    if (state.title.empty()) state.title = state.chinese ? L"PlugOrbit \u786e\u8ba4" : L"PlugOrbit confirmation";
    state.c = themeColors(useDarkTheme());

    const wchar_t* cls = L"PlugOrbitPromptWindow";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = promptWndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(NULL_BRUSH);
    wc.lpszClassName = cls;
    if (!RegisterClassExW(&wc)) return 2;

    const UINT dpi = std::max<UINT>(96, GetDpiForSystem());
    const UINT dpiX = dpi, dpiY = dpi;
    state.scale = std::max<int>(10, static_cast<int>((dpiX * 10 + 48) / 96));

    const int W = px(state, 460);
    const int pad = px(state, 24);
    const int btnW = px(state, 84), btnH = px(state, 36), btnGap = px(state, 10);
    state.btnYes = {W - pad - btnW * 2 - btnGap, 0, W - pad - btnW, 0};
    state.btnNo  = {W - pad - btnW, 0, W - pad, 0};
    state.width = W;
    state.height = px(state, 186);

    HWND hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, cls, state.title.c_str(),
                                WS_POPUP | WS_VISIBLE, 0, 0, W, state.height,
                                nullptr, nullptr, hInst, nullptr);
    if (!hwnd) return 2;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&state);

    // 根据正文实际行数调整高度（最多 8 行，避免超长路径撑爆屏幕）
    state.fontTitle = makeFont(L"Segoe UI", 14, 600, dpiY);
    state.fontBody = makeFont(L"Segoe UI", 12, 400, dpiY);
    state.fontButton = makeFont(L"Segoe UI", 12, 600, dpiY);

    HDC dc = GetDC(hwnd);
    RECT bodyCalc{0, 0, W - pad * 2, 0};
    HFONT old = (HFONT)SelectObject(dc, state.fontBody);
    DrawTextW(dc, state.message.c_str(), -1, &bodyCalc,
              DT_LEFT | DT_TOP | DT_WORDBREAK | DT_CALCRECT | DT_NOPREFIX);
    SelectObject(dc, old);
    ReleaseDC(hwnd, dc);
    const int bodyH = static_cast<int>(std::min<LONG>(bodyCalc.bottom, px(state, 180)));
    const int btnY = px(state, 22) + px(state, 40) + px(state, 18) + bodyH + px(state, 12);
    state.height = btnY + btnH + px(state, 20);
    state.btnYes.top = state.btnNo.top = btnY;
    state.btnYes.bottom = state.btnNo.bottom = btnY + btnH;
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, W, state.height,
                 SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW);

    // 居中于当前主显示器并置前（daemon 是后台进程，需要 SYSTEMMODAL 级前台保证）
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    SetWindowPos(hwnd, HWND_TOPMOST, (sw - W) / 2, (sh - state.height) / 2, 0, 0,
                 SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    DeleteObject(state.fontTitle);
    DeleteObject(state.fontBody);
    DeleteObject(state.fontButton);
    return state.result;   // IDYES=6 / IDNO=7
}
