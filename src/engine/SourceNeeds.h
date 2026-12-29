#pragma once
// 事件源采集需求（第 6 轮 A：daemon CPU/内存优化）。
//
// 问题背景（实测，见 docs/PERF_REPORT.md）：
//   daemon 每秒轮询一次事件源上下文，早期实现无条件做三件事：
//     1) ProcessDetector::snapshot()   —— Toolhelp32 全量遍历 + 逐进程 OpenProcess
//     2) ConfigManager::snapshot()     —— 深拷贝整份配置（含全部规则与字符串）
//     3) 为每个进程/路径分配小写化字符串
//   实测本机 241 进程时，单次「进程快照 + 小写化 + SourceContext 构造」≈ 7.5 ms，
//   即每秒白烧 0.75% 单核；而绝大多数配置根本没有任何进程/窗口/服务事件源条件。
//
// 解法：把「配置实际需要采集什么」先算出来（纯函数，可单测），
// daemon 轮询时只采集被用到的部分；配置变更时重算一次需求。
#include <string>
#include <vector>

#include "../common/Types.h"

namespace hl {

/// <summary>配置对事件源采集的实际需求。</summary>
struct SourceNeeds {
    /// <summary>存在进程事件源条件 → 需要进程列表（名字）。</summary>
    bool processes = false;
    /// <summary>
    /// v1.8.2.1 CPU 优化：进程条件 pattern 可能匹配「路径」形态 → 需要逐进程
    /// OpenProcess+QueryFullProcessImageName（241 进程实测 ~7.5ms/次，每秒 0.75% 单核）。
    /// 仅当某条件 pattern 含路径分隔符（\\ 或 /）或为 Regex 模式（无法静态判定是否
    /// 会命中路径）时才需要；纯名称 pattern（如 "chatty.exe"）用 Toolhelp 自带的
    /// szExeFile 即可匹配，零额外系统调用。
    /// </summary>
    bool processNeedsPath = false;
    /// <summary>存在窗口事件源条件 → 需要前台窗口标题/类名。</summary>
    bool windows = false;
    /// <summary>存在电源事件源条件 → 需要电源状态。</summary>
    bool power = false;
    /// <summary>存在会话事件源条件 → 需要会话/锁屏状态。</summary>
    bool session = false;
    /// <summary>存在定时事件源条件 → 需要当前时间（与时间窗策略共用）。</summary>
    bool schedule = false;
    /// <summary>存在服务事件源条件 → 需要服务状态快照。</summary>
    bool services = false;
    /// <summary>被规则引用的服务名（小写、去重、保持稳定顺序）。</summary>
    std::vector<std::wstring> serviceNames;

    /// <summary>是否完全不需要任何事件源采集（此时轮询只更新时间戳）。</summary>
    bool empty() const {
        return !processes && !windows && !power && !session && !schedule && !services;
    }
};

/// <summary>
/// 从配置推导采集需求（纯函数）。
/// 只统计「启用」的规则；禁用规则的事件源条件不参与求值，无需采集。
/// </summary>
SourceNeeds ComputeSourceNeeds(const Config& cfg);

} // namespace hl
