#pragma once
// Windows 系统服务控制：列举 + 启动/停止。
// 权限模型：查询不需要管理员；启停大多数服务需要 Administrators。
// 策略：先无提权直连 SCM（部分用户级服务允许），ACCESS_DENIED 时把
// 所有需要提权的动作合并成一次 UAC 授权（cmd 串联 sc.exe），避免一条规则
// 触发多个服务动作时反复弹授权框。
#include <string>
#include <vector>
#include <utility>
#include "../common/Types.h"

namespace hl {

struct WinServiceInfo {
    std::wstring name;          // 服务键名（SCM 唯一标识）
    std::wstring displayName;   // 显示名
    int state = 0;              // 1 stopped / 2 start_pending / 3 stop_pending / 4 running /
                                // 5 continue_pending / 6 pause_pending / 7 paused
    int startType = 0;          // 2 自动 / 3 手动 / 4 已禁用
};

struct ServiceControlOutcome {
    bool success = false;
    bool usedElevation = false;   // 是否经 UAC 提权完成
    std::wstring detail;          // 人可读结果（中文）
};

class ServiceManager {
public:
    /// <summary>列举 Win32 服务（不含驱动）。查询无需管理员权限。</summary>
    static std::vector<WinServiceInfo> ListServices();

    /// <summary>单个服务控制（start/stop）。权限不足时单次 UAC 兜底。</summary>
    static ServiceControlOutcome Control(const std::wstring& name, bool start);

    /// <summary>
    /// 批量控制：先逐个无提权尝试，把被拒绝的合并为一次 UAC 提权执行。
    /// 返回与 actions 一一对应的结果数组。
    /// </summary>
    static std::vector<ServiceControlOutcome> ControlBatch(
        const std::vector<std::pair<std::wstring, bool>>& actions);

    /// <summary>服务当前状态（无法查询返回 -1）。</summary>
    static int QueryState(const std::wstring& name);
};

} // namespace hl
