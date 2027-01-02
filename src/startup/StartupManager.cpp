#include "StartupManager.h"
#include "Utils.h"
#include "ConfigManager.h"
#include "Logger.h"
#include <shlobj.h>
#include <algorithm>
#include <cstring>
#include <taskschd.h>
#include <comdef.h>

namespace hl {

const wchar_t* StartupManager::kSelfRunValue = L"PlugOrbit";

// 改名前的旧 Run 值名（命令行指向旧 exe HardwareLauncher.exe）。
// 仅用于一次性迁移：旧值存在且新值不存在时，按当前 exe 路径写新值并删旧值，
// 保证改名后开机自启不失效；新旧并存时旧值视为垃圾直接删除。
static constexpr wchar_t kLegacySelfRunValue[] = L"HardwareLauncher";

StartupManager& StartupManager::instance() {
    static StartupManager inst;
    return inst;
}

static std::wstring selfRunPath() {
    return L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
}

// 开机自启只拉起 daemon：无窗口、自带托盘图标，无需任何附加参数。
// 旧版本写的是 PlugOrbit.exe --minimized（隐藏 UI 主进程做看门狗），
// 下面 migrateLegacyAutostart() 会在 daemon 启动时一次性迁移为 daemon 路径。
static constexpr wchar_t kSelfAutostartArgs[] = L"";

void StartupManager::migrateLegacyAutostart() {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, selfRunPath().c_str(), 0,
                      KEY_QUERY_VALUE | KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return;
    wchar_t buf[2048]{};
    DWORD len = sizeof(buf);
    bool hasOld = RegQueryValueExW(hKey, kLegacySelfRunValue, nullptr, nullptr,
                                   (LPBYTE)buf, &len) == ERROR_SUCCESS;
    wchar_t nb[8]{};
    DWORD nlen = sizeof(nb);
    bool hasNew = RegQueryValueExW(hKey, kSelfRunValue, nullptr, nullptr,
                                   (LPBYTE)nb, &nlen) == ERROR_SUCCESS;
    if (hasOld) {
        if (!hasNew) {
            // 旧值指向的 exe 已不存在（改名），新值按当前 exe 路径重写
            std::wstring cmd = utils::QuoteArgument(utils::GetExePath()) + kSelfAutostartArgs;
            RegSetValueExW(hKey, kSelfRunValue, 0, REG_SZ,
                           (const BYTE*)cmd.c_str(),
                           (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
        }
        RegDeleteValueW(hKey, kLegacySelfRunValue);
    }
    // 自愈 / 一次性迁移（不动 UI 侧的写值主权，仅处理本安装的值）：
    //   1) 旧版 Run\PlugOrbit = "PlugOrbit.exe" --minimized → 改写为同目录 daemon；
    //   2) 指向的 exe 已不存在（应用被移动/改名）→ 按当前 daemon 路径重写；
    //   3) 指向 daemon 但残留旧参数 → 规范化为纯 daemon 路径。
    // 保护：若 Run\PlugOrbit 指向「另一个仍存在的 exe」（例如用户正式安装版），
    // 便携/测试实例绝不能改写它，否则测试后正式安装的开机自启会消失。
    len = sizeof(buf);
    if (RegQueryValueExW(hKey, kSelfRunValue, nullptr, nullptr, (LPBYTE)buf, &len) == ERROR_SUCCESS) {
        std::wstring cmd = buf;
        // 提取带引号的主路径
        std::wstring path;
        {
            size_t b = cmd.find(L'"');
            if (b != std::wstring::npos) {
                size_t e = cmd.find(L'"', b + 1);
                if (e != std::wstring::npos) path = cmd.substr(b + 1, e - b - 1);
            }
            if (path.empty()) {
                size_t sp = cmd.find(L' ');
                path = sp == std::wstring::npos ? cmd : cmd.substr(0, sp);
            }
        }
        const std::wstring selfPath = utils::GetExePath();
        const std::wstring legacyUiPath = utils::GetModuleDir() + L"\\PlugOrbit.exe";
        const std::wstring lowerPath = utils::ToLower(path);
        const bool pointsOurs = lowerPath == utils::ToLower(selfPath) ||
                                lowerPath == utils::ToLower(legacyUiPath);
        if (!path.empty() && utils::FileExists(path) && !pointsOurs) {
            RegCloseKey(hKey);
            return;   // 归属于另一个安装，不碰
        }
        const std::wstring want = utils::QuoteArgument(selfPath) + kSelfAutostartArgs;
        if (utils::ToLower(cmd) != utils::ToLower(want)) {
            RegSetValueExW(hKey, kSelfRunValue, 0, REG_SZ,
                           (const BYTE*)want.c_str(),
                           (DWORD)((want.size() + 1) * sizeof(wchar_t)));
        }
    }
    RegCloseKey(hKey);
}

bool StartupManager::isSelfAutostartEnabled() const {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, selfRunPath().c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS)
        return false;
    wchar_t buf[2048]{};
    DWORD len = sizeof(buf);
    LONG r = RegQueryValueExW(hKey, kSelfRunValue, nullptr, nullptr, (LPBYTE)buf, &len);
    RegCloseKey(hKey);
    if (r != ERROR_SUCCESS) return false;
    // Run\PlugOrbit 统一指向同目录 daemon；UI 侧调用本接口时也必须认得 daemon 名
    const std::wstring lowerCmd = utils::ToLower(std::wstring(buf));
    return lowerCmd.find(utils::ToLower(utils::FileNameOf(utils::GetExePath()))) != std::wstring::npos ||
           lowerCmd.find(L"plugorbit.daemon.exe") != std::wstring::npos;
}

bool StartupManager::setSelfAutostart(bool enable, std::wstring& err) {
    HKEY hKey = nullptr;
    LONG r = RegOpenKeyExW(HKEY_CURRENT_USER, selfRunPath().c_str(), 0, KEY_SET_VALUE, &hKey);
    if (r != ERROR_SUCCESS) {
        err = utils::ErrorToString(r);
        return false;
    }
    if (enable) {
        std::wstring exe = utils::GetExePath();
        // 只自启 daemon（自带托盘图标，无窗口），不常驻 UI 主进程
        std::wstring cmd = utils::QuoteArgument(exe) + kSelfAutostartArgs;
        r = RegSetValueExW(hKey, kSelfRunValue, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                           (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        r = RegDeleteValueW(hKey, kSelfRunValue);
        if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
    }
    RegCloseKey(hKey);
    if (r != ERROR_SUCCESS) { err = utils::ErrorToString(r); return false; }
    // 不能直接改 config().settings (无锁、非 const 引用)：走加锁快照 + applySettings，
    // 既避免与其它线程并发写 config_，也保证开关状态落盘（否则重启后又对不上）。
    auto& cm = ConfigManager::instance();
    Settings s = cm.snapshot().settings;
    s.startWithWindows = enable;
    std::wstring saveErr;
    if (!cm.applySettings(s, saveErr)) { err = saveErr; return false; }
    return true;
}

// Windows 任务管理器「启动」页使用的标准禁用标记：
// HKCU/HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\StartupApproved\Run / StartupFolder
// 12 字节二进制值，首字节 0x02=启用、0x03=禁用，后 8 字节 FILETIME。
// 禁用启动项时只写标记，不重命名 Run 值或 .lnk 文件，保持原样。
static constexpr wchar_t kApprovedRunPath[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
static constexpr wchar_t kApprovedFolderPath[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
static constexpr wchar_t kDisabledPrefix[] = L"DISABLED_";

static HKEY approvalRoot(bool hklm) {
    return hklm ? HKEY_LOCAL_MACHINE : HKEY_CURRENT_USER;
}

static bool approvalDisabled(HKEY hKey, const std::wstring& valueName) {
    BYTE buf[64]{};
    DWORD len = sizeof(buf), type = 0;
    if (RegQueryValueExW(hKey, valueName.c_str(), nullptr, &type, buf, &len) != ERROR_SUCCESS)
        return false;
    return type == REG_BINARY && len > 0 && (buf[0] & 0x01) != 0;
}

static bool writeApproval(bool folder, bool hklm, const std::wstring& valueName,
                          bool enable, std::wstring& err) {
    HKEY hKey = nullptr;
    LONG r = RegCreateKeyExW(approvalRoot(hklm), folder ? kApprovedFolderPath : kApprovedRunPath,
                             0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (r != ERROR_SUCCESS) { err = utils::ErrorToString(r); return false; }
    BYTE data[12]{};
    data[0] = enable ? 0x02 : 0x03;
    if (!enable) {
        FILETIME ft{};
        GetSystemTimeAsFileTime(&ft);
        std::memcpy(data + 4, &ft, 8);
    }
    r = RegSetValueExW(hKey, valueName.c_str(), 0, REG_BINARY, data, sizeof(data));
    RegCloseKey(hKey);
    if (r != ERROR_SUCCESS) { err = utils::ErrorToString(r); return false; }
    return true;
}

static void normalizeLegacyName(bool folder, bool hklm, const std::wstring& dir,
                                const std::wstring& name, std::wstring& err) {
    const std::wstring legacy = kDisabledPrefix + name;
    if (!folder) {
        HKEY hKey = nullptr;
        if (RegOpenKeyExW(approvalRoot(hklm), dir.c_str(), 0,
                          KEY_SET_VALUE | KEY_QUERY_VALUE, &hKey) != ERROR_SUCCESS) return;
        BYTE buf[2048]{};
        DWORD len = sizeof(buf), type = REG_SZ;
        if (RegQueryValueExW(hKey, legacy.c_str(), nullptr, &type, buf, &len) == ERROR_SUCCESS) {
            if (RegQueryValueExW(hKey, name.c_str(), nullptr, nullptr, nullptr, nullptr) == ERROR_FILE_NOT_FOUND)
                RegSetValueExW(hKey, name.c_str(), 0, type, buf, len);
            RegDeleteValueW(hKey, legacy.c_str());
        }
        RegCloseKey(hKey);
    } else {
        const std::wstring src = dir + L"\\" + legacy + L".lnk";
        const std::wstring dst = dir + L"\\" + name + L".lnk";
        if (utils::FileExists(src)) {
            if (!utils::FileExists(dst)) MoveFileW(src.c_str(), dst.c_str());
            else DeleteFileW(src.c_str());
        }
    }
    err.clear();
}

static void enumerateRunKey(HKEY root, const wchar_t* subKey, bool hklm,
                            std::vector<StartupItem>& out) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, subKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return;
    HKEY hApproved = nullptr;
    RegOpenKeyExW(approvalRoot(hklm), kApprovedRunPath, 0, KEY_READ, &hApproved);
    DWORD valueCount = 0;
    RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
                     &valueCount, nullptr, nullptr, nullptr, nullptr);
    std::vector<std::wstring> seen;
    for (DWORD i = 0; i < valueCount; ++i) {
        wchar_t name[512]{};
        DWORD nameLen = 512;
        if (RegEnumValueW(hKey, i, name, &nameLen, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS)
            continue;
        std::wstring valueName = name;
        bool legacyDisabled = utils::ToLower(valueName).find(kDisabledPrefix) == 0;
        std::wstring displayName = legacyDisabled ? valueName.substr(9) : valueName;
        if (std::find(seen.begin(), seen.end(), displayName) != seen.end()) continue;
        seen.push_back(displayName);
        wchar_t cmd[2048]{};
        DWORD cmdLen = sizeof(cmd);
        RegQueryValueExW(hKey, name, nullptr, nullptr, (LPBYTE)cmd, &cmdLen);
        StartupItem item;
        item.name = displayName;
        item.command = cmd;
        item.location = subKey;
        item.category = StartupCategory::RegistryRun;
        item.enabled = !legacyDisabled && !(hApproved && approvalDisabled(hApproved, valueName));
        item.isHKLM = hklm;
        out.push_back(item);
    }
    if (hApproved) RegCloseKey(hApproved);
    RegCloseKey(hKey);
}

static void enumerateStartupFolder(std::vector<StartupItem>& out) {
    wchar_t path[MAX_PATH]{};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_STARTUP, nullptr, 0, path))) return;
    HKEY hApproved = nullptr;
    RegOpenKeyExW(HKEY_CURRENT_USER, kApprovedFolderPath, 0, KEY_READ, &hApproved);
    WIN32_FIND_DATAW fd{};
    std::wstring pattern = std::wstring(path) + L"\\*";
    HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) { if (hApproved) RegCloseKey(hApproved); return; }
    std::vector<std::wstring> seen;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring fname = fd.cFileName;
        if (fname.empty() || fname[0] == L'.') continue;
        bool legacyDisabled = utils::ToLower(fname).find(kDisabledPrefix) == 0;
        std::wstring displayName = legacyDisabled ? fname.substr(9) : fname;
        std::wstring lnkName = displayName + L".lnk";
        if (std::find(seen.begin(), seen.end(), displayName) != seen.end()) continue;
        seen.push_back(displayName);
        StartupItem item;
        item.name = displayName;
        item.command = std::wstring(path) + L"\\" + fname;
        item.location = path;
        item.category = StartupCategory::StartupFolder;
        item.enabled = !legacyDisabled && !(hApproved && approvalDisabled(hApproved, lnkName));
        out.push_back(item);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    if (hApproved) RegCloseKey(hApproved);
}

// ---------------------------------------------------------------- 任务计划程序枚举（R8）
// 用 COM ITaskService（taskschd.lib，系统自带）枚举所有计划任务。
// 只读：取名称、路径、启用状态；不解析动作命令行（避免 COM 复杂类型转换，
// 且启动项 UI 只需「名称 + 位置 + 启用状态」即可展示）。失败时静默返回空——
// 权限不足（非管理员看不到部分系统任务）不阻塞其它类别枚举。
static void collectTaskFolder(ITaskFolder* folder, std::vector<StartupItem>& out, int depth) {
    if (!folder || depth > 8) return;   // 防御异常深的目录
    IRegisteredTaskCollection* tasks = nullptr;
    if (SUCCEEDED(folder->GetTasks(0, &tasks)) && tasks) {
        LONG count = 0;
        tasks->get_Count(&count);
        for (LONG i = 1; i <= count; ++i) {
            IRegisteredTask* t = nullptr;
            if (FAILED(tasks->get_Item(_variant_t(i), &t)) || !t) continue;
            BSTR name = nullptr, path = nullptr;
            TASK_STATE state = TASK_STATE_UNKNOWN;
            t->get_Name(&name);
            t->get_Path(&path);
            t->get_State(&state);
            StartupItem item;
            item.name = name ? name : L"";
            item.location = path ? path : item.name;
            item.command = item.location;
            item.category = StartupCategory::ScheduledTask;
            item.enabled = (state != TASK_STATE_DISABLED);
            if (!item.name.empty()) out.push_back(item);
            if (name) SysFreeString(name);
            if (path) SysFreeString(path);
            t->Release();
        }
        tasks->Release();
    }
    // 递归子文件夹
    ITaskFolderCollection* subFolders = nullptr;
    if (SUCCEEDED(folder->GetFolders(0, &subFolders)) && subFolders) {
        LONG fcount = 0;
        subFolders->get_Count(&fcount);
        for (LONG i = 1; i <= fcount; ++i) {
            ITaskFolder* sub = nullptr;
            if (FAILED(subFolders->get_Item(_variant_t(i), &sub)) || !sub) continue;
            collectTaskFolder(sub, out, depth + 1);
            sub->Release();
        }
        subFolders->Release();
    }
}

static void enumerateScheduledTasks(std::vector<StartupItem>& out) {
    // COM 可能已在本线程初始化（RPC_E_CHANGED_MODE）：只在自己真正初始化时成对反初始化。
    HRESULT initHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    ITaskService* svc = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_ITaskService, reinterpret_cast<void**>(&svc));
    if (SUCCEEDED(hr) && svc) {
        VARIANT empty;
        VariantInit(&empty);
        // 本地任务计划服务：服务器/用户/域/密码均空变体 = 当前机器当前用户
        hr = svc->Connect(empty, empty, empty, empty);
        if (SUCCEEDED(hr)) {
            ITaskFolder* root = nullptr;
            if (SUCCEEDED(svc->GetFolder(_bstr_t(L"\\"), &root)) && root) {
                collectTaskFolder(root, out, 0);
                root->Release();
            }
        }
        svc->Release();
    }
    if (weInited) CoUninitialize();
}

std::vector<StartupItem> StartupManager::enumerate(std::wstring& err) {
    std::vector<StartupItem> out;
    enumerateRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", false, out);
    enumerateRunKey(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", true, out);
    enumerateRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", false, out);
    enumerateStartupFolder(out);
    // R8：任务计划程序枚举（ITaskService COM，只读；权限不足时静默跳过）。
    enumerateScheduledTasks(out);
    err.clear();
    return out;
}

bool StartupManager::setEnabled(const StartupItem& item, bool enable, std::wstring& err) {
    if (item.category == StartupCategory::RegistryRun) {
        normalizeLegacyName(false, item.isHKLM, item.location, item.name, err);
        return writeApproval(false, item.isHKLM, item.name, enable, err);
    }
    if (item.category == StartupCategory::StartupFolder) {
        normalizeLegacyName(true, false, item.location, item.name, err);
        return writeApproval(true, false, item.name + L".lnk", enable, err);
    }
    err = L"This category does not support direct enable/disable";
    return false;
}

bool StartupManager::migrateToRule(const StartupItem& item, const std::wstring& ruleId, std::wstring& err) {
    if (item.enabled) {
        if (!setEnabled(item, false, err)) return false;
    }
    HL_LOG(2, EventType::Info, L"", ruleId, L"Migrate startup entry",
           item.name + L" -> " + ruleId);
    return true;
}

bool StartupManager::restore(const StartupItem& item, std::wstring& err) {
    return setEnabled(item, true, err);
}

std::wstring StartupManager::categoryName(StartupCategory c) {
    switch (c) {
    case StartupCategory::OwnAutostart: return L"Own autostart";
    case StartupCategory::RegistryRun: return L"Registry Run key";
    case StartupCategory::StartupFolder: return L"Startup folder";
    case StartupCategory::ScheduledTask: return L"Scheduled task";
    case StartupCategory::Migrated: return L"Migrated to device rules";
    }
    return L"Unknown";
}

} // namespace hl
