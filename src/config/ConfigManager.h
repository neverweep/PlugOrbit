#pragma once
// 配置管理：JSON 持久化、原子写入、自动备份、版本校验、导入导出。
#include "Types.h"
#include <mutex>
#include <string>
#include <functional>

namespace hl {

class ConfigManager {
public:
    static ConfigManager& instance();

    // 加载配置。失败时保留默认配置并返回 false，err 描述原因。
    bool load(std::wstring& err);
    // 原子写入当前配置（写临时文件 -> 替换），并保留一份 .bak 备份。
    bool save(std::wstring& err) const;
    // 从指定文件导入（先校验，验证通过才替换当前配置）。
    bool importFrom(const std::wstring& path, std::wstring& err);
    // 只读预览指定配置文件与当前配置的差异（不修改内存、不写盘）。
    // 可导入时返回 true 并填充 out；文件非法时返回 false 并填充 err。
    static bool previewFile(const std::wstring& path, ConfigPreview& out, std::wstring& err);
    // 只读校验配置文件（path 为空时校验当前配置文件），输出错误与迁移警告。
    static bool validateFile(const std::wstring& path, ConfigValidation& out, std::wstring& err);
    // 导出当前配置到指定文件。
    bool exportTo(const std::wstring& path, std::wstring& err) const;
    // 恢复默认配置（不立即写盘）。
    void resetToDefault();

    // 线程安全地替换 settings 并落盘；成功后触发变更通知。
    // 供交互式设置页使用，避免 UI 线程直接改写 config().settings 造成数据竞争。
    bool applySettings(const Settings& settings, std::wstring& err);

    // 线程安全地修改规则列表并落盘。fn 返回 false 表示业务校验失败
    // （err 由 fn 填充），不写盘不通知。供 daemon IPC 数据面（会话线程）
    // 安全地增删改规则。
    bool mutateRules(const std::function<bool(std::vector<RuleConfig>&)>& fn, std::wstring& err);

    // 线程安全地修改设备别名/分组列表并落盘（设备元数据是配置的一部分）。
    bool mutateDeviceMetas(const std::function<bool(std::vector<DeviceMeta>&)>& fn, std::wstring& err);

    // 线程安全地修改场景列表（v3 新增：互斥启用一组规则）并落盘。
    bool mutateScenes(const std::function<bool(std::vector<SceneConfig>&)>& fn, std::wstring& err);

    // 注意：无锁直读只适用于启动初始化（单线程）阶段。
    // 运行期跨线程读取必须用 snapshot()（加锁拷贝），否则与 mutateRules/
    // mutateDeviceMetas/applySettings 的写入并发会产生数据竞争（读到的
    // std::vector/std::wstring 可能正处于 realloc 中途）。
    Config& config() { return config_; }
    const Config& config() const { return config_; }

    /// <summary>线程安全快照：加锁返回当前配置的一份拷贝。</summary>
    Config snapshot() const {
        std::lock_guard<std::mutex> lk(mu_);
        return config_;
    }

    std::wstring configPath() const;
    // 配置目录：默认位于程序目录下的 config\ 子目录；
    // 设置环境变量 HL_CONFIG_DIR 可指向其他目录（真机验收脚本使用隔离配置档案）。
    static std::wstring configDir();

    // 配置变更通知
    void setOnChanged(std::function<void(const Config&)> cb) { onChanged_ = cb; }
    void notifyChanged();

    // 序列化/反序列化（供测试与导入校验使用）
    static bool serialize(const Config& cfg, std::string& outJson);
    static bool deserialize(const std::string& json, Config& out, std::wstring& err);

    // 配置版本迁移：把低版本配置升级到当前版本（正则合法性校验等）。
    // load/import/preview 共用；返回修正条数，公开给单测直接验证迁移行为。
    static int ApplyMigrations(Config& cfg);

private:
    ConfigManager() = default;
    ConfigManager(const ConfigManager&) = delete;
    ConfigManager& operator=(const ConfigManager&) = delete;

    Config config_;
    mutable std::mutex mu_;
    std::function<void(const Config&)> onChanged_;
};

} // namespace hl
