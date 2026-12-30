#pragma once
// Windows 通知发送（审计 1.11）：WinRT Toast + 非打包应用 AUMID 快捷方式注册。
//
// 设计要点：
//   - daemon 是后台进程，UI 可能未运行，所以通知由 daemon 直接发送（不依赖 WinUI 主界面）。
//   - 非打包 WinUI 3 应用要让 ToastNotificationManager 找到 AUMID，必须在
//     「开始菜单\程序」下存在带 System.AppUserModel.ID 的快捷方式；首次发通知时自动创建。
//   - 发送在独立 WinRT MTA 线程完成，绝不阻塞规则引擎动作线程；任何失败只写日志。
#include <string>

namespace hl {

class WindowsNotifier {
public:
    /// <summary>发送一条 Windows Toast 通知（best-effort，失败只记日志）。</summary>
    static void send(const std::wstring& title, const std::wstring& body);

    /// <summary>确保 AUMID 开始菜单快捷方式存在；供设置页「测试通知」与首次通知共用。</summary>
    static bool ensureAumidShortcut();

    /// <summary>发送一条测试通知（绕过总开关，供用户验证系统通知权限）。返回是否成功投递。</summary>
    static bool sendTest(bool english);

private:
    WindowsNotifier() = default;
};

} // namespace hl
