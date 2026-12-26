#pragma once
// 进程归属管理：登记由 Launcher 成功启动的进程（规则/程序/PID/创建时间）。
// 用户手动启动的进程不予登记，断开时不会被关闭。
#include "Types.h"
#include <mutex>
#include <vector>
#include <functional>

namespace hl {

class ProcessManager {
public:
    static ProcessManager& instance();

    // 登记新启动的进程
    void registerProcess(const OwnedProcess& proc);

    // 移除登记
    void unregisterByPid(DWORD pid);

    // 查询：某程序（exe 路径规范化）当前由 Launcher 启动的所有进程
    std::vector<OwnedProcess> findByExe(const std::wstring& exePath) const;
    // 某规则启动的所有进程
    std::vector<OwnedProcess> findByRule(const std::wstring& ruleId) const;
    // 全部
    std::vector<OwnedProcess> all() const;

    // 清理已退出的登记进程（低频调用）
    void pruneDead();

    size_t count() const;

private:
    ProcessManager() = default;
    ProcessManager(const ProcessManager&) = delete;
    ProcessManager& operator=(const ProcessManager&) = delete;

    mutable std::mutex mu_;
    std::vector<OwnedProcess> owned_;
};

} // namespace hl
