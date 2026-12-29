#pragma once
// 文件操作动作：动作链 FileOperation 的执行内核（第 7 轮，审计 1.10）。
//
// 合规边界（与路线图 P3 一致）：
//   * 只做复制文件、复制目录、移动/重命名文件、创建目录；
//   * 不做任何删除类操作（不删源、不删目标、不清理目录）；
//   * 默认不覆盖已存在的目标文件（overwrite=false），避免静默毁损用户数据；
//   * 拒绝盘根、通配符、空路径以及「目标位于源目录内部」的递归复制。
//
// 纯函数 ValidatePath / IsPathWithin / NormalizePath 供单元测试；
// 文件系统写入只在 Execute 中发生，支持 cancel 回调中断长复制。
#include <functional>
#include <string>
#include <windows.h>

namespace hl {

enum class FileActionKind : int {
    CopyFile = 0,
    CopyDirectory = 1,
    MoveFile = 2,
    CreateDirectory = 3,
};

struct FileActionRequest {
    FileActionKind kind = FileActionKind::CopyFile;
    std::wstring source;        // 源文件或源目录（支持 %USERPROFILE% 等环境变量）
    std::wstring destination;   // 目标文件或目标目录（CopyDirectory 时为目录）
    bool overwrite = false;     // 是否允许覆盖已存在的目标文件
    bool createDirs = true;     // 是否自动创建目标父目录
};

struct FileActionResult {
    bool ok = false;
    int filesProcessed = 0;     // 复制/移动的文件数；CreateDirectory 为 1
    DWORD osError = 0;
    std::wstring error;         // 失败原因（写入日志与 StateManager）
    std::wstring detail;        // 成功摘要（写入日志与 StateManager）
};

class FileAction {
public:
    /// <summary>纯函数：展开环境变量并规范化为绝对路径；失败返回 false。</summary>
    static bool NormalizePath(const std::wstring& raw, std::wstring& out);

    /// <summary>纯函数：校验路径不含通配符/非法字符，且不是盘根。</summary>
    static bool ValidatePath(const std::wstring& raw, std::wstring& error);

    /// <summary>纯函数：判断 child 是否位于 parent 目录之内（含相等）。</summary>
    static bool IsPathWithin(const std::wstring& parent, const std::wstring& child);

    /// <summary>执行文件操作。cancel 返回 true 时中止并返回失败。</summary>
    static FileActionResult Execute(const FileActionRequest& req,
                                    const std::function<bool()>& cancel = nullptr);
};

} // namespace hl
