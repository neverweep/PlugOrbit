#pragma once
// 系统托盘：图标状态、右键菜单、消息处理。
#include <windows.h>
#include <functional>

namespace hl {

class TrayIcon {
public:
    enum class IconState { Normal, Paused, Error };

    bool create(HWND hwnd, HINSTANCE hInst, UINT callbackMsg);
    void destroy();
    void setState(IconState state);

    // 在窗口过程中处理托盘回调消息
    bool handleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    // 托盘右键菜单走 owner-draw：WM_MEASUREITEM / WM_DRAWITEM 由宿主窗口过程
    // 转发进来，按当前主题（深/浅）绘制菜单项颜色。
    bool handleMenuDraw(UINT msg, WPARAM wParam, LPARAM lParam);

    using MenuHandler = std::function<void(UINT)>;
    void setMenuHandler(MenuHandler cb) { menuHandler_ = cb; }

    static const UINT WM_TRAY = WM_USER + 100;

    // 托盘图标 ID：NIM_ADD / NIM_MODIFY / NIM_DELETE 与回调判定共用同一常量，
    // 避免各处硬编码 1 而失配（失配会让托盘点击被静默丢弃）。
    static constexpr UINT kIconId = 1;

    // 场景子菜单命令 ID 区间：ID = kSceneMenuBase + 场景索引；
    // DaemonMain 的 WM_COMMAND 按此区间解析并调用 applyScene。
    static constexpr UINT kSceneMenuBase = 100;
    static constexpr UINT kSceneMenuMax = 64;

private:
    HWND hwnd_ = nullptr;
    HICON hIconNormal_ = nullptr;
    HICON hIconPaused_ = nullptr;
    HICON hIconError_ = nullptr;
    HICON currentIcon_ = nullptr;   // 当前显示中的图标（去重，避免重复 NIM_MODIFY）
    UINT callbackMsg_ = 0;
    MenuHandler menuHandler_;
    bool created_ = false;
    DWORD lastClickLaunch_ = 0;   // 左键唤起 UI 的节流时间戳（GetTickCount，防双击四连发）

    // 弹出右键菜单（owner-draw，颜色跟随 daemon 配置里的主题）
    void showContextMenu(const POINT& pt);
};

} // namespace hl
