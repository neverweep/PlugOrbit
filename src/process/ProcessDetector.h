#pragma once
// 进程检测：Toolhelp32 快照，按 PID/路径/创建时间查找进程。
#include "Types.h"
#include <vector>
#include <optional>
#include <string>
#include <unordered_map>

namespace hl {

struct ProcessSnapshot {
    DWORD pid = 0;
    DWORD parentPid = 0;
    FILETIME creationTime{};
    std::wstring executablePath;
    std::wstring processName;
};

// 一次性进程索引：从单份系统快照建立「小写可执行路径 → 进程列表」字典，
// 供批量按路径查询（程序列表、规则试运行等）复用，
// 避免对 N 个路径做 N 次全量 Toolhelp32 快照 + N 次全量小写化。
// 快照时刻固定：索引建立后不再刷新，需要更新时重新 build()。
class ProcessIndex {
public:
    // 建立索引（一次全量快照）。
    static ProcessIndex build();

    // 按完整路径查找（大小写不敏感）；顺序与快照中进程出现顺序一致。
    std::vector<ProcessSnapshot> findByPath(const std::wstring& exePath) const;

    // 是否存在该路径的进程（等价于 !findByPath(...).empty()，不拷贝结果）。
    bool isRunning(const std::wstring& exePath) const;

    // 首个匹配的进程 PID；未找到返回 0。
    DWORD firstPid(const std::wstring& exePath) const;

private:
    std::unordered_map<std::wstring, std::vector<ProcessSnapshot>> byPath_;
};

class ProcessDetector {
public:
    // 全量快照（低频，仅在必要时调用）
    static std::vector<ProcessSnapshot> snapshot();

    // 轻量快照（第 6 轮 A：daemon CPU 优化）：只走 Toolhelp32 遍历，
    // 逐进程 OpenProcess + QueryFullProcessImageNameW 取可执行路径是
    // 全量快照里最贵的一步（实测约占 40%），而事件源进程条件绝大多数
    // 只按进程名匹配，根本不需要路径。
    //   withPaths=false → executablePath 留空，creationTime 不取；
    //   withPaths=true  → 仍取路径（条件里出现路径形态的 pattern 时需要）。
    static std::vector<ProcessSnapshot> snapshotLight(bool withPaths);

    // 按完整路径查找（大小写不敏感，兼顾同名不同路径）
    static std::vector<ProcessSnapshot> findByPath(const std::wstring& exePath);

    // 按进程名查找
    static std::vector<ProcessSnapshot> findByName(const std::wstring& name);

    // 按 PID 查找
    static bool findByPid(DWORD pid, ProcessSnapshot& out);

    // PID + 创建时间双重校验（防止 PID 复用）
    static bool isSameProcess(DWORD pid, const FILETIME& creationTime);

    // 可执行文件是否正在运行
    static bool isRunning(const std::wstring& exePath, ProcessSnapshot* found = nullptr);
};

} // namespace hl
