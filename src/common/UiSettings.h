#pragma once
// 共享界面偏好读取（语言 / 主题）。
//
// 设置随 exe 放在同级 config\rules.json 的 settings 节点里（与 daemon ConfigManager
// 一致；HL_CONFIG_DIR 可覆盖配置目录）。托盘菜单、确认弹窗与 daemon 内部的确认
// 提示都从这里读取，不再读写注册表，也不再读取历史上从未写入的 config\settings.json。
// 诊断文件与运行日志统一放在 exe 同级 logs 目录。
#include <windows.h>
#include <string>
#include <cstdio>
#include "Json.h"

namespace hl {
namespace uiprefs {

inline std::wstring moduleDir() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(n > 0 ? buf : L"", n);
    const size_t slash = p.find_last_of(L"\\/");
    if (slash != std::wstring::npos) p.resize(slash);
    return p;
}

inline std::wstring configDir() {
    wchar_t buf[1024]{};
    const DWORD n = ::GetEnvironmentVariableW(L"HL_CONFIG_DIR", buf, 1024);
    if (n > 0 && n < 1024) {
        std::wstring dir(buf, n);
        while (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
        if (!dir.empty()) return dir;
    }
    return moduleDir() + L"\\config";
}

inline std::wstring logsDir() { return moduleDir() + L"\\logs"; }

// 诊断文件统一落在 exe 同级 logs 目录（不再写 %LOCALAPPDATA%\PlugOrbit）。
inline std::wstring diagPath(const wchar_t* filename) {
    const std::wstring dir = logsDir();
    ::CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\" + filename;
}

inline std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring out(static_cast<size_t>(n > 0 ? n : 0), L'\0');
    if (n > 0) ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

// 读取 rules.json 的 settings[key]；文件缺失/损坏/键缺失返回空串。
inline std::wstring readSetting(const char* key) {
    const std::wstring path = configDir() + L"\\rules.json";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) return {};
    std::string content;
    char buf[4096];
    size_t got = 0;
    while ((got = fread(buf, 1, sizeof(buf), f)) > 0) content.append(buf, got);
    fclose(f);
    if (content.empty()) return {};
    hl::json::Json root;
    std::string err;
    if (!hl::json::Json::parse(content, root, err)) return {};
    const auto& settings = root["settings"];
    if (!settings.isObject()) return {};
    const auto& v = settings[key];
    if (!v.isString()) return {};
    return utf8ToWide(v.asString());
}

// 界面语言判定：HL_TRAY_LANG 覆盖优先，其次 settings.language（auto/zh-CN/en-US），
// 否则跟随系统界面语言。
inline bool uiChinese() {
    wchar_t buf[32]{};
    const DWORD n = ::GetEnvironmentVariableW(L"HL_TRAY_LANG", buf, 32);
    std::wstring sel;
    if (n > 0 && n < 32) {
        sel = buf;
    } else {
        sel = readSetting("language");
    }
    if (sel == L"zh-CN") return true;
    if (sel == L"en-US") return false;
    return PRIMARYLANGID(::GetUserDefaultUILanguage()) == LANG_CHINESE;
}

// 界面主题：HL_TRAY_THEME 覆盖优先，其次 settings.theme；返回 light/dark/system。
inline std::wstring uiTheme() {
    wchar_t buf[32]{};
    const DWORD n = ::GetEnvironmentVariableW(L"HL_TRAY_THEME", buf, 32);
    if (n > 0 && n < 32) return buf;
    const std::wstring theme = readSetting("theme");
    return theme.empty() ? std::wstring(L"system") : theme;
}

} // namespace uiprefs
} // namespace hl
