#include "SourceNeeds.h"

#include <algorithm>

#include "../common/Utils.h"

namespace hl {

namespace {

// 遍历一棵条件组，收集事件源需求。
void CollectFromGroup(const ConditionGroup& g, SourceNeeds& out,
                      std::vector<std::wstring>* serviceNames) {
    for (const auto& n : g.children) {
        if (!n.enabled) continue;   // 禁用条目不参与求值
        if (n.isGroup) {
            CollectFromGroup(n.group, out, serviceNames);
            continue;
        }
        if (n.source.type == EventSourceType::None) continue;
        switch (n.source.type) {
        case EventSourceType::Process:
            out.processes = true;
            // v1.8.2.1：仅路径形态 pattern / Regex 需要逐进程取路径（见 SourceNeeds.h 注释）。
            // 空 pattern 匹配任意进程（只看名称即可），同样不需要路径。
            if (!n.source.process.pattern.empty()) {
                if (n.source.process.mode == MatchMode::Regex ||
                    n.source.process.pattern.find(L'\\') != std::wstring::npos ||
                    n.source.process.pattern.find(L'/') != std::wstring::npos) {
                    out.processNeedsPath = true;
                }
            }
            break;
        case EventSourceType::Window:
            out.windows = true;
            break;
        case EventSourceType::Schedule:
            out.schedule = true;
            break;
        case EventSourceType::Power:
            out.power = true;
            break;
        case EventSourceType::Session:
            out.session = true;
            break;
        case EventSourceType::Service:
            out.services = true;
            if (!n.source.serviceName.empty() && serviceNames) {
                serviceNames->push_back(n.source.serviceName);
            }
            break;
        default:
            break;
        }
    }
}

} // namespace

SourceNeeds ComputeSourceNeeds(const Config& cfg) {
    SourceNeeds needs;
    std::vector<std::wstring> rawServiceNames;
    for (const auto& r : cfg.rules) {
        if (!r.enabled) continue;   // 禁用规则不参与求值
        CollectFromGroup(r.conditions, needs, &rawServiceNames);
        CollectFromGroup(r.exclusions, needs, &rawServiceNames);
    }
    // 服务名去重（大小写不敏感，与求值口径一致：服务名统一小写比较）
    if (!rawServiceNames.empty()) {
        needs.serviceNames.reserve(rawServiceNames.size());
        for (const auto& raw : rawServiceNames) {
            std::wstring lower = utils::ToLower(raw);
            if (std::find(needs.serviceNames.begin(), needs.serviceNames.end(), lower) ==
                needs.serviceNames.end()) {
                needs.serviceNames.push_back(std::move(lower));
            }
        }
    }
    return needs;
}

} // namespace hl
