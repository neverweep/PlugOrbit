#pragma once
// 启动项管理：
//  1) 设置 Launcher 自身开机自启动（注册表 Run）。
//  2) 枚举/管理 Windows 启动项，按类别分类（注册表 Run/RunOnce、启动文件夹、任务计划）。
//  3) 将某个 Windows 启动项"转移"给设备关联：禁用原启动项，并记录其关联的规则 ID。
#include "Types.h"
#include <vector>
#include <string>

namespace hl {

class StartupManager {
public:
    static StartupManager& instance();

    // ---- 自身自启动 ----
    bool isSelfAutostartEnabled() const;
    bool setSelfAutostart(bool enable, std::wstring& err);
    // 改名迁移：旧 Run 值（HardwareLauncher）→ 新值（PlugOrbit），daemon 启动时调用一次
    static void migrateLegacyAutostart();

    // ---- 枚举 / 分类 ----
    std::vector<StartupItem> enumerate(std::wstring& err);

    // ---- 启用 / 禁用某个启动项 ----
    // 禁用通过写 Windows 标准 StartupApproved 二进制标记实现，保持原名称不变，可逆。
    bool setEnabled(const StartupItem& item, bool enable, std::wstring& err);

    // ---- 将启动项转移给设备关联 ----
    // 禁用原 Windows 启动项，并返回更新后的 StartupItem（category=Migrated, associatedRuleId 已设置）。
    bool migrateToRule(const StartupItem& item, const std::wstring& ruleId, std::wstring& err);

    // ---- 恢复 ----
    bool restore(const StartupItem& item, std::wstring& err);

    // 类别显示名
    static std::wstring categoryName(StartupCategory c);

private:
    StartupManager() = default;
    StartupManager(const StartupManager&) = delete;
    StartupManager& operator=(const StartupManager&) = delete;

    static const wchar_t* kSelfRunValue;
};

} // namespace hl
