#include "ProcessTerminator.h"
#include "ProcessDetector.h"
#include <chrono>
#include <thread>

namespace hl {

bool ProcessTerminator::requestClose(DWORD pid) {
    struct Data { DWORD pid; HWND hwnd; } data{pid, nullptr};
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* d = reinterpret_cast<Data*>(lParam);
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid == d->pid && IsWindowVisible(hwnd)) {
            d->hwnd = hwnd;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&data);
    if (!data.hwnd) return false;
    PostMessageW(data.hwnd, WM_CLOSE, 0, 0);
    return true;
}

bool ProcessTerminator::forceKill(DWORD pid, const FILETIME& creationTime) {
    // PID 复用保护：创建时间不匹配则拒绝
    if (!ProcessDetector::isSameProcess(pid, creationTime)) return false;
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!hProc) return false;
    BOOL ok = TerminateProcess(hProc, 0);
    CloseHandle(hProc);
    return ok != FALSE;
}

bool ProcessTerminator::closeOwned(const OwnedProcess& proc, int gracePeriodMs, bool forceTerminate) {
    // 校验进程仍存在且是同一实例（PID + 创建时间）
    if (!ProcessDetector::isSameProcess(proc.pid, proc.creationTime)) return true; // 已退出视为成功

    bool sent = requestClose(proc.pid);
    if (!sent) {
        // 无窗口（可能是后台程序），若允许强制结束则直接结束
        if (forceTerminate) return forceKill(proc.pid, proc.creationTime);
        return false;
    }

    // 等待优雅退出（分段等待，避免高精度轮询；间隔 200ms 属于低频）
    auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(gracePeriodMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (!ProcessDetector::isSameProcess(proc.pid, proc.creationTime)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    if (forceTerminate) {
        bool ok = forceKill(proc.pid, proc.creationTime);
        return ok;
    }
    return !ProcessDetector::isSameProcess(proc.pid, proc.creationTime);
}

} // namespace hl
