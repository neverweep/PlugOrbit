#include "TrayIcon.h"
#include <shellapi.h>
#include <shlwapi.h>
#include "../common/Types.h"
#include "../config/ConfigManager.h"
#include "../engine/StateManager.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <deque>
#include <set>
#include <vector>
#include <string>

#pragma comment(lib, "shlwapi.lib")

namespace hl {

// 菜单命令 ID（与 DaemonMain.cpp 的 WM_COMMAND 处理共用）
enum {
    IDM_SHOW = 1,
    IDM_PAUSE,
    IDM_DEVICE_STATUS,
    IDM_EXIT
};

static HICON makeTrayIcon(COLORREF color) {
    // 兜底：找不到 PlugOrbit.ico 时仍生成一个简单 16x16 圆点，避免托盘无图标
    HDC hdc = GetDC(nullptr);
    HDC memDC = CreateCompatibleDC(hdc);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 16;
    bi.bmiHeader.biHeight = 16;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (hbm && bits) {
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                DWORD* px = (DWORD*)bits + (15 - y) * 16 + x;
                bool circle = (x - 8) * (x - 8) + (y - 8) * (y - 8) <= 42;
                *px = circle ? (0xFF000000 | ((color & 0xFF) << 16) | (color & 0xFF00) | ((color >> 16) & 0xFF))
                             : 0x00000000;
            }
        }
    } else {
        // 极端情况下连 DIB 都建不出来：直接返回空句柄，由上层决定是否跳过托盘。
        if (hbm) DeleteObject(hbm);
        DeleteDC(memDC);
        ReleaseDC(nullptr, hdc);
        return nullptr;
    }
    HGDIOBJ oldBm = SelectObject(memDC, hbm);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hbm;
    ii.hbmMask = hbm;
    HICON hIcon = CreateIconIndirect(&ii);
    // 删除位图前先恢复原对象，否则位图仍被选入 DC，DeleteObject 会失败造成句柄泄漏。
    SelectObject(memDC, oldBm);
    DeleteObject(hbm);
    DeleteDC(memDC);
    ReleaseDC(nullptr, hdc);
    return hIcon;
}

// ---------------------------------------------------------------- 主图标加载与灰度化
//
// 托盘不再画纯色圆点，而是使用程序主图标 PlugOrbit.ico：
//   Normal   -> 原色主图标（监控中）
//   Paused   -> 同一图标的灰度版（暂停）
//   Error    -> 原色主图标（保留 Error 状态时不额外造红点，避免与品牌图标割裂）
// .ico 与 daemon 可执行文件同目录，用 LoadImageW(LR_LOADFROMFILE) 按系统小图标尺寸
// 加载（DPI 感知：SM_CXSMICON 会随缩放变化，图标内嵌 16-256 多帧自动选最合适帧）。
// 灰度版从原图 HICON 的 32bpp ARGB 位图逐像素计算亮度，保留 alpha，再 CreateIconIndirect。

namespace {

// 找到 daemon 同目录下的 PlugOrbit.ico；不存在返回空串
std::wstring findAppIconPath() {
    wchar_t exe[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring dir(exe, n);
    const size_t slash = dir.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return {};
    dir.resize(slash + 1);
    const std::wstring path = dir + L"PlugOrbit.ico";
    return PathFileExistsW(path.c_str()) ? path : std::wstring();
}

// 读 HICON 的 32bpp 颜色位图为灰度拷贝（保留 alpha），生成新的 HICON。
// 失败返回 nullptr（调用方回退到原色图标）。
HICON makeGrayscaleIcon(HICON source) {
    if (!source) return nullptr;
    ICONINFO ii{};
    if (!GetIconInfo(source, &ii)) return nullptr;

    // GetIconInfo 会给 hbmColor / hbmMask 各返回一份需要 DeleteObject 的拷贝，
    // 任何失败路径都必须释放，否则每次创建托盘都泄漏 GDI 句柄。
    HICON result = nullptr;
    HDC screen = GetDC(nullptr);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = 1;
    bmi.bmiHeader.biHeight = 1;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    HBITMAP colorCopy = nullptr;
    do {
        if (!ii.hbmColor) break;

        BITMAP bm{};
        if (!GetObjectW(ii.hbmColor, sizeof(bm), &bm)) break;
        const int w = bm.bmWidth;
        const int h = std::abs(bm.bmHeight);
        if (w <= 0 || h <= 0 || w > 1024 || h > 1024) break;

        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;   // 负高度 = 自上而下，逐行取像素
        HDC memDC = CreateCompatibleDC(screen);
        if (!memDC) break;

        std::vector<DWORD> pixels(static_cast<size_t>(w) * h);
        if (GetDIBits(memDC, ii.hbmColor, 0, static_cast<UINT>(h),
                      pixels.data(), &bmi, DIB_RGB_COLORS) == 0) {
            DeleteDC(memDC);
            break;
        }

        // 灰度：按 ITU-R BT.601 亮度加权，保留原 alpha；完全透明像素保持透明。
        for (DWORD& px : pixels) {
            const BYTE a = static_cast<BYTE>((px >> 24) & 0xFF);
            if (a == 0) continue;
            const BYTE r = static_cast<BYTE>((px >> 16) & 0xFF);
            const BYTE g = static_cast<BYTE>((px >> 8) & 0xFF);
            const BYTE b = static_cast<BYTE>(px & 0xFF);
            const BYTE y = static_cast<BYTE>((r * 77 + g * 150 + b * 29) >> 8);
            px = (static_cast<DWORD>(a) << 24) | (static_cast<DWORD>(y) << 16)
               | (static_cast<DWORD>(y) << 8) | y;
        }

        colorCopy = CreateDIBSection(memDC, &bmi, DIB_RGB_COLORS, nullptr, nullptr, 0);
        if (!colorCopy) {
            DeleteDC(memDC);
            break;
        }
        if (SetDIBits(memDC, colorCopy, 0, static_cast<UINT>(h),
                      pixels.data(), &bmi, DIB_RGB_COLORS) == 0) {
            DeleteObject(colorCopy);
            colorCopy = nullptr;
            DeleteDC(memDC);
            break;
        }
        DeleteDC(memDC);

        ICONINFO grayInfo{};
        grayInfo.fIcon = TRUE;
        grayInfo.xHotspot = ii.xHotspot;
        grayInfo.yHotspot = ii.yHotspot;
        grayInfo.hbmMask = ii.hbmMask;
        grayInfo.hbmColor = colorCopy;
        result = CreateIconIndirect(&grayInfo);
    } while (false);

    if (colorCopy) DeleteObject(colorCopy);
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    ReleaseDC(nullptr, screen);
    return result;
}

} // namespace

// 用主图标初始化三个状态图标；失败回退纯色圆点。
static void createAppIcons(HICON& normal, HICON& paused, HICON& error) {
    const std::wstring path = findAppIconPath();
    if (!path.empty()) {
        const int cx = GetSystemMetrics(SM_CXSMICON);
        const int cy = GetSystemMetrics(SM_CYSMICON);
        const int sz = (cx > 0 && cy > 0) ? (cx > cy ? cx : cy) : 16;
        HICON base = static_cast<HICON>(LoadImageW(nullptr, path.c_str(), IMAGE_ICON,
                                                   sz, sz, LR_LOADFROMFILE));
        if (base) {
            normal = base;
            paused = makeGrayscaleIcon(base);
            if (!paused) paused = static_cast<HICON>(CopyIcon(base));   // 灰度失败：暂停回退原色（独立句柄，析构各自释放）
            error = nullptr;   // Error 沿用原色主图标（setState 中 hIconError_ 为空即落到 normal）
            return;
        }
    }
    normal = makeTrayIcon(RGB(0x25, 0x63, 0xEB));
    paused = makeTrayIcon(RGB(0x9A, 0x9A, 0x9A));
    error = makeTrayIcon(RGB(0xDC, 0x35, 0x2E));
}

bool TrayIcon::create(HWND hwnd, HINSTANCE hInst, UINT callbackMsg) {
    (void)hInst;
    if (created_) return true;
    hwnd_ = hwnd;
    callbackMsg_ = callbackMsg ? callbackMsg : WM_TRAY;

    createAppIcons(hIconNormal_, hIconPaused_, hIconError_);
    if (!hIconNormal_) return false;   // 连图标都生不出来：不添加托盘（后续点击也无从触发）

    NOTIFYICONDATAW nid{};
    nid.cbSize = NOTIFYICONDATA_V2_SIZE;
    nid.hWnd = hwnd_;
    nid.uID = kIconId;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = callbackMsg_;
    nid.hIcon = hIconNormal_;
    wcscpy_s(nid.szTip, L"PlugOrbit");
    // 绝不能设置 uVersion=NOTIFYICON_VERSION_4 / NIM_SETVERSION：
    // v4 语义下回调的 wParam 是鼠标坐标、图标 ID 挪到 lParam 的 HIWORD，
    // 而 handleMessage 是按 v0 语义（wParam==uID、lParam==事件）解析的。
    // 一旦切到 v4，wParam != uID 会让所有托盘点击被静默丢弃（主窗口打不开）。
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        // 托盘注册失败（极罕见）：释放已创建的图标句柄，避免下次 create 泄漏。
        if (hIconNormal_) { DestroyIcon(hIconNormal_); hIconNormal_ = nullptr; }
        if (hIconPaused_) { DestroyIcon(hIconPaused_); hIconPaused_ = nullptr; }
        if (hIconError_) { DestroyIcon(hIconError_); hIconError_ = nullptr; }
        currentIcon_ = nullptr;
        return false;
    }
    created_ = true;
    currentIcon_ = hIconNormal_;
    return true;
}

void TrayIcon::destroy() {
    if (!created_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    if (hIconNormal_) DestroyIcon(hIconNormal_);
    if (hIconPaused_) DestroyIcon(hIconPaused_);
    if (hIconError_) DestroyIcon(hIconError_);
    hIconNormal_ = hIconPaused_ = hIconError_ = nullptr;
    created_ = false;
}

void TrayIcon::setState(IconState state) {
    if (!created_) return;
    const HICON target = state == IconState::Paused ? hIconPaused_
                       : state == IconState::Error && hIconError_ ? hIconError_
                       : hIconNormal_;
    if (!target) return;
    // 同图标重复切换（如重复点暂停）直接跳过，避免无意义的红线重绘闪烁。
    if (target == currentIcon_) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kIconId;
    nid.uFlags = NIF_ICON;
    nid.hIcon = target;
    if (Shell_NotifyIconW(NIM_MODIFY, &nid)) currentIcon_ = target;
}

// ---------------------------------------------------------------- 托盘菜单主题（owner-draw）
//
// Win32 HMENU 不感知应用主题：默认菜单永远是系统配色（浅色），与主程序的深色主题
// 完全脱节。这里把菜单项全部改为 owner-draw，并给弹出窗口设置 MIM_BACKGROUND
// 画刷，使整张菜单（含边距与分隔线区域）跟随 daemon 配置里的主题设置。

namespace {

struct MenuDrawItem {
    UINT id;            // WM_COMMAND 回传的命令 ID；分隔线为 0
    std::wstring text;  // 显示文本；分隔线为空
    bool separator;
};

// 用 deque 而非 vector：owner-draw 项把 &元素 存进 MENUITEMINFO.dwItemData，
// 必须保证追加新项时既有元素地址不变（vector 扩容会 realloc，旧指针全部悬垂，
// WM_DRAWITEM 解引用即崩溃）。deque 的 push_back 不使已有元素引用失效。
// TrackPopupMenu 是模态的：WM_MEASUREITEM / WM_DRAWITEM 在 showContextMenu()
// 的调用栈内到达，容器在整段期间有效。
std::deque<MenuDrawItem> g_menuItems;

HFONT g_menuFont = nullptr;
// 本次弹出的菜单统一使用同一份深浅色判定：背景在 showContextMenu 时设定，
// 若每项 WM_DRAWITEM 各自重读配置，中途系统主题变化会导致背景与文字颜色错配。
bool g_menuDark = false;

HFONT menuFont() {
    if (!g_menuFont) {
        g_menuFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                 DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    }
    return g_menuFont;
}

// 解析当前应有的深浅色：显式设置之外，「跟随系统」读 Windows 个性化设置
bool menuShouldUseDark() {
    // 右键菜单在 UI 线程（TrackPopupMenu 模态循环）上创建，配置可能被
    // daemon 会话线程修改 → 取加锁快照，不直接引用 config_ 内部字段。
    const auto theme = hl::ConfigManager::instance().snapshot().settings.theme;
    if (theme == L"dark") return true;
    if (theme == L"light") return false;
    DWORD light = 1, size = sizeof(light);
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    return light == 0;
}

struct MenuColors {
    COLORREF background;
    COLORREF hover;
    COLORREF text;
    COLORREF divider;
};

MenuColors menuColors(bool dark) {
    if (dark) return {RGB(0x2B, 0x2B, 0x2B), RGB(0x3F, 0x3F, 0x3F),
                      RGB(0xF3, 0xF3, 0xF3), RGB(0x45, 0x45, 0x45)};
    return {RGB(0xF5, 0xF5, 0xF5), RGB(0xE4, 0xE4, 0xE4),
            RGB(0x1B, 0x1B, 0x1B), RGB(0xD5, 0xD5, 0xD5)};
}

// 托盘菜单语言：与 UI 的 L10n.SelectedLanguage 保持同一注册表键
// HKCU\SOFTWARE\PlugOrbit\UI\Language（auto / zh-CN / en-US）。
// 每次右键实时读取，切换语言后无需重启 daemon。
bool trayMenuChinese() {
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

// 反推当前生效场景：规则启用集合与某场景 ruleIds 完全一致时即视为该场景已激活。
// 不额外持久化 active_scene_id，避免 UI 手动改规则开关后标记失真。
std::wstring activeSceneId(const hl::Config& cfg) {
    std::set<std::wstring> enabled;
    for (const auto& r : cfg.rules) if (r.enabled) enabled.insert(r.id);
    for (const auto& s : cfg.scenes) {
        std::set<std::wstring> want(s.ruleIds.begin(), s.ruleIds.end());
        if (want == enabled) return s.id;
    }
    return {};
}

void appendItem(HMENU menu, UINT id, const wchar_t* text, bool separator = false) {
    g_menuItems.push_back(MenuDrawItem{id, text ? text : L"", separator});
    // owner-draw：itemData 指向 g_menuItems 尾元素（容器在 TrackPopupMenu 期间不变）
    AppendMenuW(menu, MF_OWNERDRAW | (separator ? MF_SEPARATOR : MF_STRING),
                separator ? 0 : id,
                (LPCWSTR)&g_menuItems.back());
}

} // namespace

void TrayIcon::showContextMenu(const POINT& pt) {
    g_menuItems.clear();
    HMENU hMenu = CreatePopupMenu();

    // 弹出窗口整体底色（含边距）：跟随主题，否则四周会露出系统浅色底
    const bool dark = menuShouldUseDark();
    g_menuDark = dark;
    const MenuColors colors = menuColors(dark);
    HBRUSH backBrush = CreateSolidBrush(colors.background);
    MENUINFO mi{};
    mi.cbSize = sizeof(mi);
    mi.fMask = MIM_BACKGROUND | MIM_STYLE;
    mi.hbrBack = backBrush;
    // MNS_NOCHECK：不预留左侧「勾选列」，否则 owner-draw 文本会被系统再右移一截，
    // 与我们自己在 WM_DRAWITEM 里加的左内边距叠加，看起来整体偏右。
    mi.dwStyle = MNS_NOCHECK;
    SetMenuInfo(hMenu, &mi);

    const bool zh = trayMenuChinese();
    const bool paused = hl::StateManager::instance().monitoringPaused();
    appendItem(hMenu, IDM_SHOW, zh ? L"显示主窗口" : L"Show main window");
    appendItem(hMenu, IDM_PAUSE, zh ? (paused ? L"恢复监控" : L"暂停监控")
                                    : (paused ? L"Resume monitoring" : L"Pause monitoring"));
    appendItem(hMenu, 0, nullptr, true);
    appendItem(hMenu, IDM_DEVICE_STATUS, zh ? L"设备状态" : L"Device status");

    // 场景子菜单：有场景时出现，点击即互斥启用该场景内的规则。
    HMENU hSceneSub = nullptr;
    const auto cfg = hl::ConfigManager::instance().snapshot();
    if (!cfg.scenes.empty()) {
        appendItem(hMenu, 0, nullptr, true);
        hSceneSub = CreatePopupMenu();
        MENUINFO smi{};
        smi.cbSize = sizeof(smi);
        smi.fMask = MIM_BACKGROUND | MIM_STYLE;
        smi.hbrBack = backBrush;
        smi.dwStyle = MNS_NOCHECK;
        SetMenuInfo(hSceneSub, &smi);

        const std::wstring active = activeSceneId(cfg);
        const size_t count = std::min<size_t>(cfg.scenes.size(), kSceneMenuMax);
        for (size_t i = 0; i < count; ++i) {
            const std::wstring label = (cfg.scenes[i].id == active ? L"✓ " : L"   ")
                                     + cfg.scenes[i].name;
            appendItem(hSceneSub, kSceneMenuBase + static_cast<UINT>(i), label.c_str());
        }
        // owner-draw 父项：用 "▸" 提示有子菜单（MNS_NOCHECK 下系统不画箭头）
        const std::wstring parentText = zh ? L"切换场景 ▸" : L"Scenes ▸";
        g_menuItems.push_back(MenuDrawItem{0, parentText, false});
        AppendMenuW(hMenu, MF_OWNERDRAW | MF_POPUP, reinterpret_cast<UINT_PTR>(hSceneSub),
                    reinterpret_cast<LPCWSTR>(&g_menuItems.back()));
    }

    appendItem(hMenu, 0, nullptr, true);
    appendItem(hMenu, IDM_EXIT, zh ? L"退出" : L"Exit");

    SetForegroundWindow(hwnd_);
    TrackPopupMenu(hMenu, TPM_RIGHTALIGN | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd_, nullptr);
    // 让菜单在失焦时能正常关闭（标准托盘菜单惯例）。
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(hMenu);
    if (hSceneSub) DestroyMenu(hSceneSub);
    DeleteObject(backBrush);
    g_menuItems.clear();
}

bool TrayIcon::handleMenuDraw(UINT msg, WPARAM wParam, LPARAM lParam) {
    (void)wParam;
    if (msg == WM_MEASUREITEM && lParam &&
        ((MEASUREITEMSTRUCT*)lParam)->CtlType == ODT_MENU) {
        auto* mis = (MEASUREITEMSTRUCT*)lParam;
        auto* item = (MenuDrawItem*)mis->itemData;
        if (!item) return FALSE;
        HDC hdc = GetDC(hwnd_);
        RECT rc{0, 0, 0, 0};
        HGDIOBJ old = SelectObject(hdc, menuFont());
        if (item->separator) {
            mis->itemWidth = 0;
            mis->itemHeight = 9;   // 分隔线上下各留呼吸空间
        } else {
            DrawTextW(hdc, item->text.c_str(), -1, &rc,
                      DT_CALCRECT | DT_SINGLELINE);
            // 左侧预留图标位 + 右侧留白，接近系统菜单的排版比例
            mis->itemWidth = rc.right + 56;
            mis->itemHeight = rc.bottom + 18;
        }
        SelectObject(hdc, old);
        ReleaseDC(hwnd_, hdc);
        return TRUE;
    }
    if (msg == WM_DRAWITEM && lParam &&
        ((DRAWITEMSTRUCT*)lParam)->CtlType == ODT_MENU) {
        auto* dis = (DRAWITEMSTRUCT*)lParam;
        auto* item = (MenuDrawItem*)dis->itemData;
        if (!item) return FALSE;
        const MenuColors colors = menuColors(g_menuDark);
        const bool hovered = (dis->itemState & ODS_SELECTED) != 0;

        // 整行底色；悬停行用高亮色。分隔线画一条居中细线。
        RECT rc = dis->rcItem;
        COLORREF bg = hovered && !item->separator ? colors.hover : colors.background;
        HBRUSH brush = CreateSolidBrush(bg);
        FillRect(dis->hDC, &rc, brush);
        DeleteObject(brush);

        SetBkMode(dis->hDC, TRANSPARENT);
        HGDIOBJ old = SelectObject(dis->hDC, menuFont());
        if (item->separator) {
            int y = (rc.top + rc.bottom) / 2;
            HGDIOBJ penOld = SelectObject(dis->hDC,
                GetStockObject(DC_PEN));
            COLORREF oldPen = GetDCPenColor(dis->hDC);
            SetDCPenColor(dis->hDC, colors.divider);
            MoveToEx(dis->hDC, rc.left + 10, y, nullptr);
            LineTo(dis->hDC, rc.right - 10, y);
            SetDCPenColor(dis->hDC, oldPen);
            SelectObject(dis->hDC, penOld);
        } else {
            SetTextColor(dis->hDC, colors.text);
            RECT trc = rc;
            trc.left += 20;
            DrawTextW(dis->hDC, item->text.c_str(), -1, &trc,
                      DT_SINGLELINE | DT_VCENTER | DT_LEFT);
        }
        SelectObject(dis->hDC, old);
        return TRUE;
    }
    return FALSE;
}

bool TrayIcon::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg != callbackMsg_) return handleMenuDraw(msg, wParam, lParam);
    // 按 v0 语义校验图标 ID：wParam 必须等于 uID。
    // （v4 语义下 wParam 是坐标，此处会直接拒绝——正因如此不能启用 v4。）
    if (wParam != kIconId) return false;
    UINT ev = LOWORD(lParam);
    if (ev == WM_RBUTTONUP || ev == WM_CONTEXTMENU) {
        POINT pt{};
        GetCursorPos(&pt);
        showContextMenu(pt);
    } else if (ev == WM_LBUTTONDOWN || ev == WM_LBUTTONUP || ev == WM_LBUTTONDBLCLK) {
        // 单击 / 双击 / 仅发 DOWN 的情况都覆盖，重复显示是幂等的。
        // 实测部分系统双击时先发 LBUTTONDOWN + LBUTTONDBLCLK 而不发 LBUTTONUP，
        // 只监听 UP 会漏掉；三种事件统一处理最稳。
        if (menuHandler_) menuHandler_(IDM_SHOW);
    }
    return true;
}

} // namespace hl
