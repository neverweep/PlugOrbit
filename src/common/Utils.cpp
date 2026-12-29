#include "Utils.h"
#include <algorithm>
#include <cctype>
#include <cwctype>
#include <cstdio>
#include <sstream>
#include <iomanip>
#include <shlwapi.h>
#include <shlobj.h>
#include <objidl.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <fstream>
#include <unordered_map>

namespace hl {
namespace utils {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], len);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out((size_t)len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], len, nullptr, nullptr);
    return out;
}

// UTF-16（LE/BE）字节流 → UTF-8
static std::string Utf16ToUtf8(const unsigned char* data, size_t bytes, bool littleEndian) {
    // BOM 之后的字节数必须是偶数，否则末尾有半个字符，视为非法。
    size_t units = bytes / 2;
    std::wstring wide;
    wide.reserve(units);
    for (size_t i = 0; i < units; ++i) {
        unsigned char lo = data[i * 2];
        unsigned char hi = data[i * 2 + 1];
        wide.push_back(littleEndian ? (wchar_t)(lo | (hi << 8)) : (wchar_t)(hi | (lo << 8)));
    }
    // 去掉可能存在的结尾 NUL（有些编辑器会多写一个）
    while (!wide.empty() && wide.back() == L'\0') wide.pop_back();
    return WideToUtf8(wide);
}

bool ReadTextFileUtf8(const std::wstring& path, std::string& outUtf8, std::wstring& err) {
    outUtf8.clear();
    std::ifstream ifs(utils::WideToUtf8(path), std::ios::binary);
    if (!ifs.is_open()) { err = L"Cannot open file: " + path; return false; }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    std::string raw = ss.str();

    // UTF-16 BOM：FF FE = 小端，FE FF = 大端
    if (raw.size() >= 2) {
        const unsigned char b0 = static_cast<unsigned char>(raw[0]);
        const unsigned char b1 = static_cast<unsigned char>(raw[1]);
        if (b0 == 0xFF && b1 == 0xFE) {
            outUtf8 = Utf16ToUtf8(reinterpret_cast<const unsigned char*>(raw.data()) + 2,
                                  raw.size() - 2, /*littleEndian=*/true);
            return true;
        }
        if (b0 == 0xFE && b1 == 0xFF) {
            outUtf8 = Utf16ToUtf8(reinterpret_cast<const unsigned char*>(raw.data()) + 2,
                                  raw.size() - 2, /*littleEndian=*/false);
            return true;
        }
    }
    // UTF-8 BOM 交给 JSON 解析器跳过即可，这里原样返回；
    // 但为了统一语义，这里直接剥掉，调用方拿到的始终是无 BOM 的 UTF-8。
    if (raw.size() >= 3 &&
        static_cast<unsigned char>(raw[0]) == 0xEF &&
        static_cast<unsigned char>(raw[1]) == 0xBB &&
        static_cast<unsigned char>(raw[2]) == 0xBF) {
        raw.erase(0, 3);
    }
    outUtf8 = std::move(raw);
    return true;
}

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && std::iswspace(s[b])) ++b;
    while (e > b && std::iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

bool ContainsI(const std::wstring& haystack, const std::wstring& needle) {
    if (needle.empty()) return true;
    const size_t n = needle.size();
    if (n > haystack.size()) return false;
    // 第 6 轮 A：原实现是 ToLower(haystack).find(ToLower(needle))，
    // 每次调用都深拷贝并小写化两个字符串（两次堆分配）。
    // 本函数在条件求值里按「设备数/进程数 × 规则数」高频调用，是明确的热点。
    // 改为零分配的手写扫描：语义与原实现完全一致（同样用 towlower 逐字符折叠，
    // 只是边比较边折叠，不再先整体小写化）。
    const wchar_t* h = haystack.c_str();
    const wchar_t* nd = needle.c_str();
    const size_t last = haystack.size() - n;
    for (size_t i = 0; i <= last; ++i) {
        size_t j = 0;
        for (; j < n; ++j) {
            if (h[i + j] == nd[j]) continue;
            if (::towlower(h[i + j]) != ::towlower(nd[j])) break;
        }
        if (j == n) return true;
    }
    return false;
}

std::wstring GuidToStringImpl(const GUID& g, bool upper) {
    wchar_t buf[64];
    swprintf_s(buf, L"%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
        (unsigned long)g.Data1, g.Data2, g.Data3,
        g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
        g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]);
    std::wstring s(buf);
    return upper ? s : ToLower(s);
}

std::wstring GuidToString(const GUID& g) { return GuidToStringImpl(g, false); }
std::wstring GuidToString(const GUID& g, bool upper) { return GuidToStringImpl(g, upper); }

std::wstring ErrorToString(DWORD err) {
    LPWSTR msg = nullptr;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, err, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPWSTR)&msg, 0, nullptr);
    std::wstring out = msg ? msg : L"";
    if (msg) LocalFree(msg);
    return Trim(out);
}

std::wstring QuoteArgument(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n") == std::wstring::npos &&
        arg.find(L'"') == std::wstring::npos) {
        return arg; // 无需引号
    }
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') { ++backslashes; continue; }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
        }
        backslashes = 0;
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

std::wstring GetModuleDir() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    PathRemoveFileSpecW(path);
    return std::wstring(path);
}

std::wstring GetExePath() {
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    return std::wstring(path);
}

bool FileExists(const std::wstring& path) {
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring FileNameOf(const std::wstring& path) {
    const wchar_t* p = PathFindFileNameW(path.c_str());
    return p ? std::wstring(p) : path;
}

std::wstring MakeVidPid(uint16_t vid, uint16_t pid) {
    wchar_t buf[32];
    swprintf_s(buf, L"VID_%04X&PID_%04X", vid, pid);
    return buf;
}

bool ParseInstanceId(const std::wstring& instanceId, uint16_t& vid, uint16_t& pid, std::wstring& serial) {
    vid = pid = 0;
    serial.clear();
    std::wstring up = ToLower(instanceId);
    auto parseHex4 = [&](size_t pos) -> uint16_t {
        if (pos + 4 > up.size()) return 0;
        uint16_t v = 0;
        for (int i = 0; i < 4; ++i) {
            wchar_t c = up[pos + i];
            v <<= 4;
            if (c >= L'0' && c <= L'9') v |= (c - L'0');
            else if (c >= L'a' && c <= L'f') v |= (c - L'a' + 10);
            else return 0;
        }
        return v;
    };
    size_t v = up.find(L"vid_");
    size_t p = up.find(L"pid_");
    if (v == std::wstring::npos || p == std::wstring::npos) return false;
    vid = parseHex4(v + 4);
    pid = parseHex4(p + 4);
    // 序列号通常在 \\ 段之后
    size_t lastSlash = instanceId.find_last_of(L'\\');
    if (lastSlash != std::wstring::npos) serial = instanceId.substr(lastSlash + 1);
    return vid != 0 && pid != 0;
}

// ---------------------------------------------------------------- 设备友好名
// 常见 USB / 蓝牙芯片厂商。只覆盖高频 VID，未收录的厂商仍显示 VID/PID，
// 不会把不确定的厂商猜错。
struct VendorEntry { uint16_t vid; const wchar_t* name; };
static const VendorEntry kVendors[] = {
    { 0x046D, L"Logitech" },       { 0x045E, L"Microsoft" },       { 0x8087, L"Intel" },
    { 0x1D6B, L"Linux Foundation" }, { 0x05AC, L"Apple" },       { 0x0BDA, L"Realtek" },
    { 0x0781, L"SanDisk" },       { 0x090C, L"Silicon Motion" }, { 0x04F2, L"Chicony" },
    { 0x5986, L"SunplusIT" },  { 0x13D3, L"IMC Networks" }, { 0x0C45, L"Microdia" },
    { 0x1A86, L"WCH" },       { 0x067B, L"Prolific" },    { 0x0403, L"FTDI" },
    { 0x10C4, L"Silicon Labs" }, { 0x1A40, L"Terminus" },  { 0x05E3, L"Genesys" },
    { 0x2109, L"VIA Labs" },       { 0x04A9, L"Canon" },       { 0x04E8, L"Samsung" },
    { 0x12D1, L"Huawei" },       { 0x18D1, L"Google" },       { 0x2717, L"Xiaomi" },
    { 0x2C7C, L"Fibocom" },     { 0x0461, L"Primax" },      { 0x04D9, L"Holtek" },
    { 0x1EA7, L"2.4G Receiver" }, { 0x03F0, L"HP" },       { 0x04B3, L"IBM" },
    { 0x0A5C, L"Broadcom" },       { 0x138A, L"Fingerprint sensor" },    { 0x28DA, L"SanDisk" },
    { 0x0FD9, L"Elgato" },     { 0x1B1E, L"Chicony" },     { 0x046D, L"Logitech" },
};

std::wstring VendorNameFromVid(uint16_t vid) {
    for (const auto& v : kVendors) if (v.vid == vid) return v.name;
    return L"";
}

// ---------------------------------------------------------------- 已知产品名录
// 仅收录"系统设备树里也只给通用名"时的常见型号。VID/PID 来自厂商公开资料，
// 与 WMI / linux-usb ids 一致。系统能给出更具体名字时优先用系统名。
struct ProductEntry { uint16_t vid; uint16_t pid; const wchar_t* name; };
static const ProductEntry kProducts[] = {
    // Elgato Stream Deck 全系（VID 0x0FD9）
    { 0x0FD9, 0x0060, L"Elgato Stream Deck" },
    { 0x0FD9, 0x006D, L"Elgato Stream Deck (Rev 2)" },
    { 0x0FD9, 0x0063, L"Elgato Stream Deck Mini" },
    { 0x0FD9, 0x006C, L"Elgato Stream Deck XL" },
    { 0x0FD9, 0x008F, L"Elgato Stream Deck XL (Rev 2)" },
    { 0x0FD9, 0x0080, L"Elgato Stream Deck MK.2" },
    { 0x0FD9, 0x00A5, L"Elgato Stream Deck MK.2" },
    { 0x0FD9, 0x0090, L"Elgato Stream Deck Mini MK.2" },
    { 0x0FD9, 0x00B3, L"Elgato Stream Deck Mini (Discord)" },
    { 0x0FD9, 0x009A, L"Elgato Stream Deck Neo" },
    { 0x0FD9, 0x0086, L"Elgato Stream Deck Pedal" },
    { 0x0FD9, 0x0084, L"Elgato Stream Deck +" },
    { 0x0FD9, 0x00C6, L"Elgato Stream Deck + XL" },
    // Elgato Wave 麦克风 / 音频
    { 0x0FD9, 0x001A, L"Elgato Wave:1 Microphone" },
    { 0x0FD9, 0x001C, L"Elgato Wave:3 Microphone" },
    { 0x0FD9, 0x00CA, L"Elgato Wave:3 Microphone" },
};

std::wstring ProductNameForVidPid(uint16_t vid, uint16_t pid) {
    for (const auto& p : kProducts)
        if (p.vid == vid && p.pid == pid) return p.name;
    return L"";
}

// 通用设备类名：不是机器码，但没有品牌/型号信息。
// 命中后要继续从同 VID/PID 的其它节点或产品名录里找具体名字。
bool IsGenericDeviceName(const std::wstring& name) {
    if (name.empty()) return false;
    std::wstring lower = ToLower(name);
    // 中英文常见通用名；用 find 而非全等，兼容 "USB Composite Device" 加后缀。
    static const wchar_t* const kGeneric[] = {
        L"usb composite device", L"composite parent", L"usb input device",
        L"usb 输入设备", L"usb 复合设备", L"usb 大容量存储设备",
        L"usb mass storage device", L"符合 hid 标准的用户控制设备",
        L"hid-compliant device", L"hid 兼容设备", L"usb device",
        L"standard usb", L"generic ", L"usb root hub", L"generic usb hub",
        L"user control device", L"系统设备", L"standard system",
    };
    for (auto* g : kGeneric) if (lower.find(g) != std::wstring::npos) return true;
    return false;
}

bool LooksLikeRawDeviceId(const std::wstring& name) {
    if (name.empty()) return true;
    std::wstring lower = ToLower(name);
    if (lower.find(L"vid_") != std::wstring::npos) return true;
    if (lower.rfind(L"\\\\?\\", 0) == 0 || lower.rfind(L"usb\\", 0) == 0 ||
        lower.rfind(L"pnp\\", 0) == 0 || lower.rfind(L"hid\\", 0) == 0 ||
        lower.rfind(L"{", 0) == 0) return true;
    // 一长串无空格的十六进制/连字符，基本可以断定是 ID 而非人写的名称。
    if (name.size() > 28 && name.find(L' ') == std::wstring::npos) return true;
    return false;
}

static std::wstring categoryOf(const DeviceIdentity& id) {
    std::wstring d = ToLower(id.description);
    if (id.type == DeviceType::Display) return L"Display";
    if (id.type == DeviceType::Bluetooth) return L"Bluetooth device";
    if (d.find(L"hid") != std::wstring::npos) return L"HID-compliant input device";
    if (d.find(L"mouse") != std::wstring::npos) return L"Mouse";
    if (d.find(L"keyboard") != std::wstring::npos) return L"Keyboard";
    if (d.find(L"camera") != std::wstring::npos || d.find(L"image") != std::wstring::npos)
        return L"Camera";
    if (d.find(L"audio") != std::wstring::npos || d.find(L"media") != std::wstring::npos)
        return L"Audio device";
    if (id.type == DeviceType::USB) return L"USB device";
    if (id.type == DeviceType::PnP) return L"PnP device";
    return L"Device";
}

std::wstring ReadRegistryName(HKEY key, const wchar_t* valueName) {
    if (!key || !valueName) return L"";
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, valueName, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || size == 0)
        return L"";
    std::vector<BYTE> buf(size + sizeof(wchar_t), 0); // 尾部补 NUL，防止非终止字符串越界
    if (RegQueryValueExW(key, valueName, nullptr, &type, buf.data(), &size) != ERROR_SUCCESS)
        return L"";
    if (type == REG_SZ || type == REG_EXPAND_SZ) {
        // 宽字符串值：确保终止后直接使用。
        buf[size] = 0; buf[size + 1] = 0;
        return std::wstring(reinterpret_cast<const wchar_t*>(buf.data()));
    }
    if (type == REG_BINARY || type == REG_MULTI_SZ) {
        // 蓝牙 BTHPORT 的 Name 以 REG_BINARY 存 UTF-8/ASCII 字节。
        std::string bytes(reinterpret_cast<const char*>(buf.data()), size);
        if (!bytes.empty() && bytes.back() == '\0') bytes.pop_back();
        return Utf8ToWide(bytes);
    }
    return L"";
}

// 按 VID/PID 扫描系统全部已枚举设备节点，挑一个最具体的显示名。
// 复合设备（Stream Deck / Wave:3）的接口节点只有 "USB Composite Device" 这类通用名，
// 但同一 VID/PID 的兄弟节点（音频/HID/WinUSB）带着真实产品名。
std::wstring BestNameForVidPid(uint16_t vid, uint16_t pid) {
    if (!vid || !pid) return L"";
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr,
                                        DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return L"";

    // 打分：含厂商/产品关键信息的名字优先；通用名与机器码排除。
    auto score = [&](const std::wstring& name) -> int {
        if (name.empty() || LooksLikeRawDeviceId(name) || IsGenericDeviceName(name)) return 0;
        std::wstring lower = ToLower(name);
        int s = 1;
        if (lower.find(L"elgato") != std::wstring::npos) s += 100;   // 明确品牌
        if (lower.find(L"stream deck") != std::wstring::npos) s += 80;
        if (lower.find(L"wave") != std::wstring::npos) s += 60;
        if (lower.find(L"vendor") != std::wstring::npos ||
            lower.find(L"dfu") != std::wstring::npos) s -= 20;       // 工程/引导接口
        // 适中长度的名字更像型号名，过长多为带 GUID 的路径描述
        if (name.size() <= 64) s += 10;
        return s;
    };

    std::wstring best;
    int bestScore = 0;
    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof(dev);
    wchar_t instBuf[MAX_DEVICE_ID_LEN]{};
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &dev); ++i) {
        if (!SetupDiGetDeviceInstanceIdW(set, &dev, instBuf, MAX_DEVICE_ID_LEN, nullptr)) continue;
        uint16_t v = 0, p = 0;
        std::wstring serial;
        if (!ParseInstanceId(instBuf, v, p, serial) || v != vid || p != pid) continue;

        wchar_t candidate[1024]{};
        std::wstring name;
        if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_FRIENDLYNAME, nullptr,
                (PBYTE)candidate, sizeof(candidate), nullptr))
            name = candidate;
        else if (SetupDiGetDeviceRegistryPropertyW(set, &dev, SPDRP_DEVICEDESC, nullptr,
                (PBYTE)candidate, sizeof(candidate), nullptr))
            name = candidate;
        if (name.empty()) continue;
        int sc = score(name);
        if (sc > bestScore) { bestScore = sc; best = name; }
    }
    SetupDiDestroyDeviceInfoList(set);
    return best;
}

std::wstring SystemDeviceName(const std::wstring& instanceId) {
    if (instanceId.empty()) return L"";
    HDEVINFO set = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (set == INVALID_HANDLE_VALUE) return L"";
    SP_DEVINFO_DATA data{};
    data.cbSize = sizeof(data);
    std::wstring result;
    // 按设备实例 ID 直接打开设备节点，绕过接口路径。
    if (SetupDiOpenDeviceInfoW(set, instanceId.c_str(), nullptr, 0, &data)) {
        wchar_t buf[1024]{};
        if (SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_FRIENDLYNAME, nullptr,
                (PBYTE)buf, sizeof(buf), nullptr)) {
            result = buf;
        } else if (SetupDiGetDeviceRegistryPropertyW(set, &data, SPDRP_DEVICEDESC, nullptr,
                (PBYTE)buf, sizeof(buf), nullptr)) {
            result = buf;
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    return result;
}

void EnsureFriendlyName(DeviceIdentity& identity) {
    // 真实名保留；机器码与"通用设备类名"都要继续解析。
    // 通用名（如 USB Composite Device / USB 输入设备）不是机器码，但毫无品牌信息，
    // 复合设备（Stream Deck / Wave:3）的真名往往在同 VID/PID 的兄弟节点上。
    if (!LooksLikeRawDeviceId(identity.friendlyName) &&
        !IsGenericDeviceName(identity.friendlyName)) return;

    // 1) 系统设备节点名（与设备管理器一致），但通用名不算有效结果。
    if (!identity.instanceId.empty()) {
        std::wstring sysName = SystemDeviceName(identity.instanceId);
        if (!sysName.empty() && !LooksLikeRawDeviceId(sysName) &&
            !IsGenericDeviceName(sysName)) {
            identity.friendlyName = sysName;
            return;
        }
    }

    // 2) 同 VID/PID 的兄弟节点里最具体的名字（复合设备真名所在）。
    std::wstring best = BestNameForVidPid(identity.vid, identity.pid);
    if (!best.empty()) {
        identity.friendlyName = best;
        return;
    }

    // 3) 内置已知产品名录（系统也只给通用名时兜底，如 Stream Deck Plus）。
    std::wstring product = ProductNameForVidPid(identity.vid, identity.pid);
    if (!product.empty()) {
        identity.friendlyName = product;
        return;
    }

    // 4) 最后落到厂商 + 类别推断。
    //    已知 VID（如 Logitech / 罗技）但产品名录里没有这个型号时，优先用
    //    「厂商 + 原始描述」而不是仅「厂商 + 类别」——原始描述（如 HIDClass）
    //    至少保留了设备类信息，类别推断反而把名字泛化成 HID-compliant input device。
    std::wstring vendor = VendorNameFromVid(identity.vid);
    std::wstring category = categoryOf(identity);
    std::wstring name;
    if (!vendor.empty() && !identity.description.empty() &&
        !LooksLikeRawDeviceId(identity.description) &&
        !IsGenericDeviceName(identity.description) &&
        identity.description != category) {
        name = vendor + L" " + identity.description;
    } else {
        name = vendor.empty() ? category : vendor + L" " + category;
    }

    // 短序列号可作为型号线索；长序列号 / 总线 ID 只放 VID/PID，避免又是一串代码。
    if (!identity.serial.empty() && identity.serial.size() <= 16 &&
        identity.serial.find(L' ') == std::wstring::npos) {
        name += L" · " + identity.serial;
    } else if (identity.vid && identity.pid) {
        name += L" (" + MakeVidPid(identity.vid, identity.pid) + L")";
    }
    identity.friendlyName = name;
}

bool ParseStartupCommand(const std::wstring& command, std::wstring& exePath, std::wstring& arguments) {
    exePath.clear();
    arguments.clear();
    std::wstring expanded;
    DWORD need = ExpandEnvironmentStringsW(command.c_str(), nullptr, 0);
    if (need > 0) {
        expanded.resize(need);
        ExpandEnvironmentStringsW(command.c_str(), &expanded[0], need);
        expanded.resize(need - 1); // 去掉结尾 NUL
    } else {
        expanded = command;
    }
    std::wstring s = Trim(expanded);
    if (s.empty()) return false;

    if (s[0] == L'"') {
        size_t end = s.find(L'"', 1);
        if (end == std::wstring::npos) {
            exePath = s.substr(1);
            return !exePath.empty();
        }
        exePath = s.substr(1, end - 1);
        arguments = Trim(s.substr(end + 1));
    } else {
        size_t pos = s.find_first_of(L" \t");
        exePath = (pos == std::wstring::npos) ? s : s.substr(0, pos);
        if (pos != std::wstring::npos) arguments = Trim(s.substr(pos));
    }
    return !exePath.empty();
}

bool ResolveShortcut(const std::wstring& lnkPath, std::wstring& targetPath, std::wstring& arguments) {
    targetPath.clear();
    arguments.clear();
    HRESULT co = CoInitialize(nullptr);
    bool didInit = SUCCEEDED(co);
    IShellLinkW* link = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                   IID_PPV_ARGS(&link)))) {
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(link->QueryInterface(IID_PPV_ARGS(&pf)))) {
            if (SUCCEEDED(pf->Load(lnkPath.c_str(), STGM_READ))) {
                wchar_t path[2048]{};
                WIN32_FIND_DATAW wfd{};
                if (SUCCEEDED(link->GetPath(path, 2048, &wfd, SLGP_RAWPATH)) && path[0])
                    targetPath = path;
                wchar_t args[2048]{};
                if (SUCCEEDED(link->GetArguments(args, 2048)) && args[0])
                    arguments = args;
            }
            pf->Release();
        }
        link->Release();
    }
    if (didInit) CoUninitialize();
    return !targetPath.empty();
}

std::wstring FormatTime(const TimePoint& tp, bool withDate) {
    auto t = Clock::to_time_t(tp);
    std::tm tm{};
    localtime_s(&tm, &t);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(tp.time_since_epoch()).count() % 1000;
    wchar_t buf[64];
    if (withDate)
        swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d:%02d.%03d",
            tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (int)ms);
    else
        swprintf_s(buf, L"%02d:%02d:%02d.%03d", tm.tm_hour, tm.tm_min, tm.tm_sec, (int)ms);
    return buf;
}

TimePoint Now() { return Clock::now(); }

} // namespace utils
} // namespace hl
