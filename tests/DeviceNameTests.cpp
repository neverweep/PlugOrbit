#include "TestCommon.h"
#include "Utils.h"
#include "Types.h"

// 设备友好名纯函数测试：不依赖真实硬件，覆盖「机器码 -> 可读名称」的关键分支。
TTEST(device_friendly_name_known_vendor) {
    hl::DeviceIdentity id;
    id.type = hl::DeviceType::USB;
    id.description = L"HIDClass";
    id.vid = 0x046D;
    // 用本机不会存在的 PID：EnsureFriendlyName 会扫系统设备节点（BestNameForVidPid），
    // 0xC52B 在开发机上真实存在（返回 HID Keyboard Device），使结果依赖宿主机硬件。
    id.pid = 0xFFFE;
    id.serial = L"9AB12CD3EF";
    id.friendlyName = L"VID_046D&PID_FFFE\\9AB12CD3EF";
    hl::utils::EnsureFriendlyName(id);
    EXPECT(id.friendlyName.find(L"Logitech") != std::wstring::npos);
    // 已知厂商 + 原始描述保留设备类信息（HIDClass → 类别推断的同义词；
    // 未被系统改造 description 时落到 HID-compliant input device，两种都算对）。
    EXPECT(id.friendlyName.find(L"HIDClass") != std::wstring::npos ||
           id.friendlyName.find(L"HID-compliant input device") != std::wstring::npos);
    EXPECT(id.friendlyName.find(L"VID_046D") == std::wstring::npos);
    return true;
}

TTEST(device_friendly_name_keeps_real_name) {
    hl::DeviceIdentity id;
    id.type = hl::DeviceType::Bluetooth;
    id.friendlyName = L"我的蓝牙耳机";
    id.vid = 0x046D;
    hl::utils::EnsureFriendlyName(id);
    EXPECT(id.friendlyName == L"我的蓝牙耳机");
    return true;
}

TTEST(device_friendly_name_empty_fallback) {
    hl::DeviceIdentity id;
    id.type = hl::DeviceType::PnP;
    id.description = L"Camera";
    id.vid = 0x0000;
    hl::utils::EnsureFriendlyName(id);
    EXPECT(!id.friendlyName.empty());
    EXPECT(id.friendlyName.find(L"Camera") != std::wstring::npos);
    return true;
}

TTEST(device_raw_id_detection) {
    EXPECT(hl::utils::LooksLikeRawDeviceId(L"VID_046D&PID_C52B"));
    EXPECT(hl::utils::LooksLikeRawDeviceId(L"\\\\?\\usb#vid_046d"));
    EXPECT(hl::utils::LooksLikeRawDeviceId(L""));
    EXPECT(!hl::utils::LooksLikeRawDeviceId(L"罗技 USB 接收器"));
    return true;
}

// 系统给出的真实品牌名（来自 SetupAPI/DeviceString）必须原样保留，不被自造名覆盖。
// 注意：通用名（如 USB Composite Device）不算"真实名"，会继续解析以找出品牌型号。
TTEST(device_system_name_preserved) {
    hl::DeviceIdentity id;
    id.type = hl::DeviceType::USB;
    id.vid = 0x041E;
    id.pid = 0x329D;
    id.friendlyName = L"Creative Sound Blaster";   // 系统给出的真实品牌名
    id.instanceId = L"USB\\VID_041E&PID_329D\\MF8470";
    hl::utils::EnsureFriendlyName(id);
    EXPECT(id.friendlyName == L"Creative Sound Blaster");
    EXPECT(id.friendlyName.find(L"041E") == std::wstring::npos);
    return true;
}

// 蓝牙注册表 Name 以 REG_BINARY 存 UTF-8 字节；Utf8ToWide 必须能正确还原中文名。
TTEST(device_bluetooth_utf8_name_decode) {
    std::string bytes = "\xE6\x88\x91\xE7\x9A\x84\xE8\x93\x9D\xE7\x89\x99\xE8\x80\xB3\xE6\x9C\xBA"; // 我的蓝牙耳机
    std::wstring decoded = hl::utils::Utf8ToWide(bytes);
    EXPECT(decoded == L"我的蓝牙耳机");
    return true;
}

// 通用设备类名必须被识别出来——它们不是机器码，但没有任何品牌信息，
// 复合设备（Stream Deck / Wave:3）的真实型号就藏在这些通用名背后。
TTEST(device_generic_name_detection) {
    EXPECT(hl::utils::IsGenericDeviceName(L"USB Composite Device"));
    EXPECT(hl::utils::IsGenericDeviceName(L"USB 输入设备"));
    EXPECT(hl::utils::IsGenericDeviceName(L"符合 HID 标准的用户控制设备"));
    EXPECT(hl::utils::IsGenericDeviceName(L"USB Mass Storage Device"));
    EXPECT(!hl::utils::IsGenericDeviceName(L"Elgato Wave:3 MK.2"));
    EXPECT(!hl::utils::IsGenericDeviceName(L"小虾的 iPhone"));
    return true;
}

// 已知产品名录：Elgato Stream Deck / Wave 全系（系统只给通用名时兜底）。
TTEST(device_known_elgato_products) {
    EXPECT(hl::utils::ProductNameForVidPid(0x0FD9, 0x0084) == L"Elgato Stream Deck +");
    EXPECT(hl::utils::ProductNameForVidPid(0x0FD9, 0x0060) == L"Elgato Stream Deck");
    EXPECT(hl::utils::ProductNameForVidPid(0x0FD9, 0x00CA) == L"Elgato Wave:3 Microphone");
    EXPECT(hl::utils::ProductNameForVidPid(0x1234, 0x5678).empty());
    return true;
}

// 通用名设备必须继续解析成品牌名，不能被 EnsureFriendlyName 原样放过。
TTEST(device_generic_name_resolved_to_product) {
    hl::DeviceIdentity id;
    id.type = hl::DeviceType::USB;
    id.vid = 0x0FD9;
    id.pid = 0x0084;
    id.friendlyName = L"符合 HID 标准的用户控制设备";
    id.instanceId.clear();   // 无实例 ID，跳过系统节点查询
    hl::utils::EnsureFriendlyName(id);
    EXPECT(id.friendlyName.find(L"Elgato") != std::wstring::npos);
    EXPECT(id.friendlyName.find(L"Stream Deck") != std::wstring::npos);
    return true;
}
