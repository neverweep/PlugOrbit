#include "WindowsNotifier.h"
#include "Logger.h"
#include <windows.h>
#include <shlobj.h>
#include <ShObjIdl_core.h>
#include <propkey.h>
#include <propvarutil.h>
#include <filesystem>
#include <mutex>
#include <thread>

// C++/WinRT 投影仅 MSVC 下启用（与 BluetoothMonitor 一致，MinGW 退化为仅日志）。
#if !defined(__MINGW32__) && !defined(__MINGW64__)
#define HL_WINRT_TOAST 1
#include <winrt/base.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include <winrt/Windows.UI.Notifications.h>
#else
#define HL_WINRT_TOAST 0
#endif

namespace hl {

namespace fs = std::filesystem;

namespace {

constexpr const wchar_t* kAumid = L"PlugOrbit.DesktopApp";

std::mutex g_shortcutMu;

std::wstring exePath() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
}

std::wstring startMenuShortcutPath() {
    wchar_t buf[MAX_PATH]{};
    if (FAILED(::SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, SHGFP_TYPE_CURRENT, buf)))
        return {};
    return std::wstring(buf) + L"\\PlugOrbit.lnk";
}

// 用 IShellLink + IPropertyStore 写带 AppUserModel.ID 的开始菜单快捷方式。
// 这是非打包桌面应用启用 Windows Toast 的标准做法（AUMID 必须在 shell 中可解析）。
bool createShortcutWithAumid() {
    const std::wstring lnk = startMenuShortcutPath();
    const std::wstring exe = exePath();
    if (lnk.empty() || exe.empty()) return false;
    std::error_code ec;
    fs::create_directories(fs::path(lnk).parent_path(), ec);

    IShellLinkW* link = nullptr;
    HRESULT hr = ::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_IShellLinkW, reinterpret_cast<void**>(&link));
    if (FAILED(hr)) return false;
    struct ComGuard {
        IUnknown* p = nullptr;
        ~ComGuard() { if (p) p->Release(); }
    } guard{link};

    link->SetPath(exe.c_str());
    link->SetWorkingDirectory(fs::path(exe).parent_path().wstring().c_str());
    link->SetIconLocation(exe.c_str(), 0);
    link->SetDescription(L"PlugOrbit");

    IPropertyStore* store = nullptr;
    hr = link->QueryInterface(IID_IPropertyStore, reinterpret_cast<void**>(&store));
    if (FAILED(hr)) return false;
    ComGuard storeGuard{store};

    PROPVARIANT pv;
    ::PropVariantInit(&pv);
    hr = ::InitPropVariantFromString(kAumid, &pv);
    if (SUCCEEDED(hr)) hr = store->SetValue(PKEY_AppUserModel_ID, pv);
    if (SUCCEEDED(hr)) hr = store->Commit();
    ::PropVariantClear(&pv);
    if (FAILED(hr)) return false;

    IPersistFile* persist = nullptr;
    hr = link->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&persist));
    if (FAILED(hr)) return false;
    ComGuard persistGuard{persist};
    hr = persist->Save(lnk.c_str(), TRUE);
    return SUCCEEDED(hr);
}

std::wstring xmlEscape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 16);
    for (wchar_t c : s) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        case L'\'': out += L"&apos;"; break;
        default: out += c; break;
        }
    }
    return out;
}

#if HL_WINRT_TOAST
bool sendToastWinRt(const std::wstring& title, const std::wstring& body) {
    using namespace winrt::Windows::Data::Xml::Dom;
    using namespace winrt::Windows::UI::Notifications;
    try {
        const std::wstring xml =
            L"<toast duration=\"short\"><visual><binding template=\"ToastGeneric\">"
            L"<text>" + xmlEscape(title) + L"</text>"
            L"<text>" + xmlEscape(body) + L"</text>"
            L"</binding></visual></toast>";
        XmlDocument doc;
        doc.LoadXml(xml.c_str());
        ToastNotification toast(doc);
        const auto notifier = ToastNotificationManager::CreateToastNotifier(kAumid);
        notifier.Show(toast);
        return true;
    } catch (const winrt::hresult_error& e) {
        Logger::instance().log(1, EventType::Warning, L"", L"",
                               std::wstring(L"Windows toast failed: ") + e.message().c_str(), L"");
    } catch (...) {
        Logger::instance().log(1, EventType::Warning, L"", L"",
                               L"Windows toast failed (unknown error)", L"");
    }
    return false;
}
#endif

} // namespace

bool WindowsNotifier::ensureAumidShortcut() {
#if HL_WINRT_TOAST
    std::lock_guard<std::mutex> lk(g_shortcutMu);
    const std::wstring lnk = startMenuShortcutPath();
    if (!lnk.empty() && fs::exists(lnk)) return true;
    try {
        const bool ok = createShortcutWithAumid();
        if (!ok)
            Logger::instance().log(1, EventType::Warning, L"", L"",
                                   L"Failed to register AUMID shortcut for Windows notifications", L"");
        return ok;
    } catch (...) {
        Logger::instance().log(1, EventType::Warning, L"", L"",
                               L"Failed to register AUMID shortcut (exception)", L"");
        return false;
    }
#else
    return false;
#endif
}

void WindowsNotifier::send(const std::wstring& title, const std::wstring& body) {
#if HL_WINRT_TOAST
    // 独立 WinRT MTA 线程：不阻塞规则引擎，且避免主线程 apartment 冲突。
    std::thread([title, body] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            if (ensureAumidShortcut()) sendToastWinRt(title, body);
            winrt::uninit_apartment();
        } catch (...) {
            /* WinRT 初始化失败只影响通知，不得影响进程 */
        }
    }).detach();
#else
    (void)title;
    (void)body;
#endif
}

bool WindowsNotifier::sendTest(bool english) {
#if HL_WINRT_TOAST
    bool sent = false;
    std::thread([english, &sent] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            const bool ok = ensureAumidShortcut();
            if (ok) {
                sent = sendToastWinRt(
                    english ? L"PlugOrbit - Notification test" : L"PlugOrbit - 通知测试",
                    english ? L"Windows notifications are working."
                            : L"Windows 通知已正常工作。");
            }
            winrt::uninit_apartment();
        } catch (...) {}
    }).join();
    return sent;
#else
    (void)english;
    return false;
#endif
}

} // namespace hl
