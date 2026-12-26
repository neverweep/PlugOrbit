#pragma once
// 安全关闭进程：PID + 创建时间双重校验，先正常关闭，超时后按配置强制结束。
#include "Types.h"

namespace hl {

class ProcessTerminator {
public:
    // 尝试正常关闭（发送 WM_CLOSE 到主窗口）。
    static bool requestClose(DWORD pid);

    // 强制结束（仅在 PID+创建时间校验通过且配置了强制结束时调用）。
    static bool forceKill(DWORD pid, const FILETIME& creationTime);

    // 完整关闭流程：校验 -> 正常关闭 -> 等待 gracePeriodMs -> 可选强制结束。
    static bool closeOwned(const OwnedProcess& proc, int gracePeriodMs, bool forceTerminate);
};

} // namespace hl
