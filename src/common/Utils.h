#pragma once
// 通用工具函数
#include "Types.h"
#include <string>
#include <vector>

namespace hl {
namespace utils {

// UTF-8 <-> UTF-16 转换
std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);

// 读取文本文件并规范化编码，返回 UTF-8 内容。
//
// 用户手工编辑的配置文件（记事本 / VS Code / PowerShell）可能带 BOM，
// 甚至被存成 UTF-16（记事本「Unicode」保存方式）。UTF-16 文件若按 UTF-8 解析，
// 每个字符都会变成乱码字节，JSON 解析必然失败 —— 配置文件解析失败会导致
// 全部规则与设置被重置，因此这里统一把各种编码规整成无 BOM 的 UTF-8。
//
// 读取失败时返回 false，err 描述原因。
bool ReadTextFileUtf8(const std::wstring& path, std::string& outUtf8, std::wstring& err);

// 字符串处理
std::wstring ToLower(std::wstring s);
std::wstring Trim(const std::wstring& s);
bool ContainsI(const std::wstring& haystack, const std::wstring& needle);

// GUID <-> 字符串
std::wstring GuidToString(const GUID& g);
std::wstring GuidToString(const GUID& g, bool upper);

// 格式化系统错误码
std::wstring ErrorToString(DWORD err);

// 命令行：安全地转义单个参数（供 CreateProcessW 使用）
std::wstring QuoteArgument(const std::wstring& arg);

// 进程/文件路径
std::wstring GetModuleDir();
std::wstring GetExePath();
bool FileExists(const std::wstring& path);
std::wstring FileNameOf(const std::wstring& path);

// 从 VID/PID 生成匹配串，例如 "VID_1B1E&PID_0010"
std::wstring MakeVidPid(uint16_t vid, uint16_t pid);

// 从设备实例 ID 中提取 VID/PID/序列号（不区分大小写）
bool ParseInstanceId(const std::wstring& instanceId, uint16_t& vid, uint16_t& pid, std::wstring& serial);

// 设备友好名：把 VID_xxxx&PID_xxxx / 实例 ID 这类机器码转成可读名称。
// 只在名称缺失、明显是原始 ID、或只是通用设备类名时改写，真实设备名保持不变。
void EnsureFriendlyName(DeviceIdentity& identity);
bool LooksLikeRawDeviceId(const std::wstring& name);
// 通用设备类名（如 "USB Composite Device" / "符合 HID 标准的用户控制设备"）：
// 这类名称不是机器码，但没有任何品牌/型号信息，需要进一步解析。
bool IsGenericDeviceName(const std::wstring& name);
std::wstring VendorNameFromVid(uint16_t vid);
// 按 VID/PID 从系统设备树里找最具体的名字（品牌 + 型号）。
// 复合设备/子接口常把真名放在兄弟节点上，这个函数扫描全表按 VID/PID 取最佳名。
std::wstring BestNameForVidPid(uint16_t vid, uint16_t pid);
// 内置已知产品名（VID/PID → 产品名），系统也只给通用名时兜底。
std::wstring ProductNameForVidPid(uint16_t vid, uint16_t pid);

// 从设备实例 ID 直接读取系统显示名（FriendlyName → DeviceDesc），
// 与设备管理器/任务管理器显示一致。取不到返回空串。
std::wstring SystemDeviceName(const std::wstring& instanceId);

// 读取注册表名称值并正确解码为宽字符串。
// 蓝牙 BTHPORT 下的 Name 常以 REG_BINARY 存 UTF-8/ASCII 字节，
// 直接当 wchar_t* 读会产生乱码；此函数按值类型分别处理。
std::wstring ReadRegistryName(HKEY key, const wchar_t* valueName);

// 将 Windows 启动项命令解析为 EXE 路径与参数（展开环境变量、处理引号）。
// 纯字符串处理，不检查文件是否存在。
bool ParseStartupCommand(const std::wstring& command, std::wstring& exePath, std::wstring& arguments);

// 解析 .lnk 快捷方式，返回目标路径与参数（需要 COM）。
bool ResolveShortcut(const std::wstring& lnkPath, std::wstring& targetPath, std::wstring& arguments);

// 时间格式化
std::wstring FormatTime(const TimePoint& tp, bool withDate = true);

// 当前本地时间
TimePoint Now();

} // namespace utils
} // namespace hl
