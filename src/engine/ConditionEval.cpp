#include "ConditionEval.h"
#include "MatchPattern.h"
#include "Utils.h"
#include <algorithm>
#include <memory>
#include <unordered_map>
#include <unordered_set>

namespace hl {
namespace {

const wchar_t* kGroupPrefix = L"group:";

const wchar_t* LogicText(LogicOp op) {
    switch (op) {
    case LogicOp::And: return L"All of";
    case LogicOp::Or: return L"Any of";
    case LogicOp::Not: return L"None of";
    }
    return L"All of";
}

const wchar_t* StateText(ConditionState s) {
    switch (s) {
    case ConditionState::Connected: return L"Connected";
    case ConditionState::Disconnected: return L"Disconnected";
    case ConditionState::AllConnected: return L"All connected";
    case ConditionState::AnyConnected: return L"Any connected";
    case ConditionState::AllDisconnected: return L"All disconnected";
    case ConditionState::Disabled: return L"Disabled";
    }
    return L"Connected";
}

// 求值索引：一次性建立「设备 Id → 下标」「设备 Id → 别名」「分组名 → 成员下标」，
// 替代原先每个分组叶子/属性叶子里的线性扫描（O(设备数 × 元数据数)）。
// 结构信息在构建时固化；设备当前状态仍在访问时从 devices 实时读取，
// 与旧实现（每次调用现查 devices/metas）的语义保持一致。
struct EvalIndex {
    std::unordered_map<std::wstring, size_t> deviceIndex;               // id → devices 下标（首个匹配）
    std::unordered_map<std::wstring, std::wstring> aliasByDevice;       // id → 首个非空别名
    std::unordered_map<std::wstring, std::vector<size_t>> groupMembers; // 组名 → 成员下标（metas 顺序）
    std::unordered_map<DeviceType, std::vector<size_t>> byType;          // 二级分类 → 设备下标
    std::unordered_map<DeviceCategory, std::vector<size_t>> byCategory;  // 一级分类 → 设备下标
};

// 构建索引。devices/metas 在索引生命周期内必须保持有效（由调用方保证）。
std::shared_ptr<const EvalIndex> BuildIndex(const std::vector<DeviceInfo>& devices,
                                            const std::vector<DeviceMeta>& metas) {
    auto idx = std::make_shared<EvalIndex>();
    idx->deviceIndex.reserve(devices.size() * 2 + 1);
    for (size_t i = 0; i < devices.size(); ++i) {
        idx->deviceIndex.emplace(devices[i].identity.id, i);   // emplace 保留首个，与 find_if 一致
        idx->byType[devices[i].identity.type].push_back(i);
        idx->byCategory[CategoryOfType(devices[i].identity.type)].push_back(i);
    }
    for (const auto& m : metas) {
        if (!m.alias.empty() && idx->aliasByDevice.find(m.deviceId) == idx->aliasByDevice.end()) {
            idx->aliasByDevice.emplace(m.deviceId, m.alias);
        }
        if (!m.group.empty()) {
            auto it = idx->deviceIndex.find(m.deviceId);
            if (it != idx->deviceIndex.end()) {
                idx->groupMembers[m.group].push_back(it->second);
            }
        }
    }
    return idx;
}

// 设备显示名：别名（如有）优先，否则友好名。
std::wstring DisplayNameOf(const DeviceInfo& d, const EvalIndex& idx) {
    auto it = idx.aliasByDevice.find(d.identity.id);
    if (it != idx.aliasByDevice.end()) return it->second;
    return d.identity.friendlyName;
}

// 状态判定：设备当前状态是否满足条件的期望状态。
bool StateSatisfied(DeviceState actual, ConditionState want) {
    const bool connected = actual == DeviceState::Connected;
    switch (want) {
    case ConditionState::Connected:
    case ConditionState::AllConnected:
    case ConditionState::AnyConnected:
        return connected;
    case ConditionState::Disconnected:
    case ConditionState::AllDisconnected:
        return !connected;
    case ConditionState::Disabled:
        return actual == DeviceState::Disabled;
    }
    return false;
}

// 组内设备聚合：以 meta 中登记的 deviceId 为准，忽略未找到/已忽略的设备；
// 空组永不成立，避免 AllDisconnected 误触发。
bool GroupMatches(const std::vector<DeviceInfo>& devices, const EvalIndex& idx,
                  const std::wstring& group, ConditionState state) {
    auto it = idx.groupMembers.find(group);
    if (it == idx.groupMembers.end()) return false;

    size_t connected = 0;
    size_t total = 0;
    for (size_t di : it->second) {
        const DeviceInfo& d = devices[di];
        if (d.ignored) continue;
        ++total;
        if (d.state == DeviceState::Connected) ++connected;
    }
    if (total == 0) return false;   // 空组永不成立

    switch (state) {
    case ConditionState::Connected:
    case ConditionState::AnyConnected:
        return connected > 0;
    case ConditionState::AllConnected:
        return connected == total;
    case ConditionState::Disconnected:
        return connected < total;
    case ConditionState::AllDisconnected:
        return connected == 0;
    case ConditionState::Disabled:
        return false;   // 分组不支持禁用态聚合
    }
    return false;
}

// 单个叶子判定：target 为设备 Id 或 "group:分组名"。
bool EvalLeafTarget(const std::vector<DeviceInfo>& devices, const EvalIndex& idx,
                    const std::wstring& target, ConditionState state) {
    if (IsGroupTarget(target)) {
        return GroupMatches(devices, idx, GroupNameOf(target), state);
    }
    auto it = idx.deviceIndex.find(target);
    if (it == idx.deviceIndex.end()) return false;
    const DeviceInfo& d = devices[it->second];
    if (d.ignored) return false;
    return StateSatisfied(d.state, state);
}

// 安全解析容量属性（字节数）：非法值按 0 处理，绝不从规则求值/动作线程抛异常。
uint64_t ParseCapacityBytes(const std::wstring& text) {
    if (text.empty()) return 0;
    try {
        size_t pos = 0;
        const unsigned long long v = std::stoull(text, &pos);
        return static_cast<uint64_t>(v);
    } catch (...) {
        return 0;
    }
}

DeviceStateGetter MakeStateGetterFromIndex(const std::vector<DeviceInfo>& devices,
                                           std::shared_ptr<const EvalIndex> idx) {
    return [&devices, idx](const std::wstring& target, ConditionState state) -> bool {
        return EvalLeafTarget(devices, *idx, target, state);
    };
}

// ---------------------------------------------------------------- 属性匹配叶子（内部：复用索引）

const wchar_t* MatchModeSymbol(MatchMode m) {
    switch (m) {
    case MatchMode::Exact: return L"=";
    case MatchMode::Wildcard: return L"wildcard ";
    case MatchMode::Regex: return L"regex ";
    case MatchMode::NotContains: return L"not contains ";
    default: return L"contains ";
    }
}

const wchar_t* CountOpSymbol(CountCompare op) {
    switch (op) {
    case CountCompare::Equal: return L"=";
    case CountCompare::GreaterOrEqual: return L">=";
    case CountCompare::LessThan: return L"<";
    case CountCompare::LessOrEqual: return L"<=";
    default: return L">";
    }
}

bool CompareCount(int actual, int threshold, CountCompare op) {
    switch (op) {
    case CountCompare::Equal: return actual == threshold;
    case CountCompare::GreaterOrEqual: return actual >= threshold;
    case CountCompare::LessThan: return actual < threshold;
    case CountCompare::LessOrEqual: return actual <= threshold;
    default: return actual > threshold;
    }
}

// 设备类型专有条件求值：candidates 已经过分类/类型/名称/属性过滤（未过滤设备状态）。
// 专有条件接管「状态」语义，因此上方设备状态下拉仅作提示，不再逐台判断。
bool EvaluateSpecificLeaf(const ConditionNode& node,
                          const std::vector<const DeviceInfo*>& candidates,
                          std::wstring* desc) {
    switch (node.specific) {
    case SpecificCondition::NetworkLink: {
        // 有线网卡链路：link=connected 且设备在线 视为已连接；link=disconnected 且未连接 视为未连接。
        // 禁用的网卡（Disabled）既不算已连接也不算「未连接」，避免把禁用误当拔线。
        const bool wantConnected = node.linkConnected != 0;
        for (const auto* d : candidates) {
            if (d->identity.type != DeviceType::WiredNetwork) continue;
            auto it = d->attributes.find(L"link");
            const bool linked = it != d->attributes.end()
                ? (it->second == L"connected")
                : (d->state == DeviceState::Connected);
            const bool hit = wantConnected
                ? (d->state == DeviceState::Connected && linked)
                : (d->state == DeviceState::Disconnected && !linked);
            if (hit) {
                if (desc) *desc = std::wstring(L"Wired NIC ") + (wantConnected ? L"connected" : L"disconnected") +
                                  L": met (" + d->identity.friendlyName + L")";
                return true;
            }
        }
        if (desc) *desc = std::wstring(L"Wired NIC ") + (wantConnected ? L"connected" : L"disconnected") + L": not met";
        return false;
    }
    case SpecificCondition::WifiSsid: {
        // 无线网卡 SSID：仅使用「当前已连接」的 SSID（由 NetworkMonitor 从 WlanQueryInterface 获取），
        // 绝不把附近扫描到的网络当作连接。没有无线网卡时不成立，防止无 WiFi 机器误触发。
        std::vector<std::wstring> connectedSsids;
        size_t wirelessCount = 0;
        for (const auto* d : candidates) {
            if (d->identity.type != DeviceType::WirelessNetwork) continue;
            ++wirelessCount;
            auto it = d->attributes.find(L"ssid");
            if (d->state == DeviceState::Connected && it != d->attributes.end() && !it->second.empty())
                connectedSsids.push_back(it->second);
        }
        const bool hasPattern = !node.ssid.pattern.empty();
        const auto effectiveMode = !hasPattern && node.wifiMode == WifiSsidCondition::ConnectedTo
            ? WifiSsidCondition::AnyConnected
            : (!hasPattern && node.wifiMode == WifiSsidCondition::DisconnectedFrom
                ? WifiSsidCondition::NoneConnected : node.wifiMode);
        bool met = false;
        std::wstring modeText;
        switch (effectiveMode) {
        case WifiSsidCondition::ConnectedTo:
            modeText = std::wstring(L"Connected to SSID ") + MatchModeSymbol(node.ssid.mode) + node.ssid.pattern;
            for (const auto& s : connectedSsids)
                if (matcher::MatchText(s, node.ssid)) { met = true; break; }
            break;
        case WifiSsidCondition::DisconnectedFrom:
            modeText = std::wstring(L"Disconnected from SSID ") + MatchModeSymbol(node.ssid.mode) + node.ssid.pattern;
            met = wirelessCount > 0;
            for (const auto& s : connectedSsids)
                if (matcher::MatchText(s, node.ssid)) { met = false; break; }
            break;
        case WifiSsidCondition::AnyConnected:
            modeText = L"Connected to any SSID";
            met = !connectedSsids.empty();
            break;
        case WifiSsidCondition::NoneConnected:
            modeText = L"No SSID connected";
            met = wirelessCount > 0 && connectedSsids.empty();
            break;
        }
        if (desc) {
            *desc = L"Wi-Fi " + modeText + (met ? L": met" : L": not met");
            if (!connectedSsids.empty()) *desc += L" (current: " + connectedSsids.front() + L")";
        }
        return met;
    }
    case SpecificCondition::DeviceCount: {
        // 按物理设备去重计数（与 DeviceRegistry::connectedCount 口径一致）：
        // USB 复合设备会同时产生 UsbDevice 与 Volume/接口条目，若直接数条目数，
        // 一个 U 盘会被算成 2 台；physicalId 为空时退化为 identity.id，保证每条
        // 独立记录仍各计一次。
        std::unordered_set<std::wstring> seenPhysical;
        int connected = 0;
        for (const auto* d : candidates) {
            if (d->state != DeviceState::Connected) continue;
            const std::wstring& key = d->identity.physicalId.empty()
                ? d->identity.id : d->identity.physicalId;
            if (!seenPhysical.insert(key).second) continue;
            ++connected;
        }
        const bool met = CompareCount(connected, node.countValue, node.countOp);
        if (desc) {
            *desc = std::wstring(L"Connected count ") + std::to_wstring(connected) + L" " +
                    CountOpSymbol(node.countOp) + L" " + std::to_wstring(node.countValue) +
                    (met ? L": met" : L": not met");
        }
        return met;
    }
    default:
        return false;
    }
}

bool EvaluateAttributeLeafImpl(const ConditionNode& node,
                               const std::vector<DeviceInfo>& devices,
                               const EvalIndex& idx,
                               std::wstring* detail) {
    int hitCount = 0;
    std::wstring firstName;
    std::vector<const DeviceInfo*> candidates;

    // 按分类/类型索引缩小扫描范围：设备数较多时避免每个属性叶子线性扫全表。
    // node.category/type 均为 Unknown 时（公开 API 允许）退回全量扫描。
    static const std::vector<size_t> kEmptyIndices;
    const std::vector<size_t>* scan = nullptr;
    if (node.type != DeviceType::Unknown) {
        auto it = idx.byType.find(node.type);
        scan = it == idx.byType.end() ? &kEmptyIndices : &it->second;
    } else if (node.category != DeviceCategory::Unknown) {
        auto it = idx.byCategory.find(node.category);
        scan = it == idx.byCategory.end() ? &kEmptyIndices : &it->second;
    }

    auto visitDevice = [&](size_t di) {
        const DeviceInfo& d = devices[di];
        if (d.ignored) return;

        // 1) 分类/类型已由索引预筛，这里仅保留兜底校验
        if (node.type != DeviceType::Unknown && d.identity.type != node.type) return;
        if (node.type == DeviceType::Unknown && node.category != DeviceCategory::Unknown &&
            CategoryOfType(d.identity.type) != node.category) return;

        // 3) 名称匹配（别名优先于友好名；pattern 为空 = 不限）
        // 名称为空时不构造 displayName，避免高频求值中每台设备一次字符串分配。
        std::wstring displayName;
        if (!node.name.pattern.empty()) {
            displayName = DisplayNameOf(d, idx);
            if (!matcher::MatchText(displayName, node.name)) return;
        }

        // 4) 属性匹配（propertyKey 为空 = 不匹配属性）
        if (!node.propertyKey.empty()) {
            if (node.propertyKey == L"capacity" || node.propertyKey == L"free_capacity") {
                // 容量/剩余容量：专用比较器（支持 >=/<=/</>/= 与 GB/MB 单位）。
                // free_capacity 读取 free_bytes（StorageMonitor 在卷枚举时写入）。
                const wchar_t* attr = node.propertyKey == L"capacity" ? L"capacity_bytes"
                                                                        : L"free_bytes";
                uint64_t bytes = 0;
                auto it = d.attributes.find(attr);
                if (it != d.attributes.end()) bytes = ParseCapacityBytes(it->second);
                if (!matcher::MatchCapacity(bytes, node.property)) return;
            } else {
                std::wstring value;
                if (node.propertyKey == L"device_id") {
                    value = d.identity.instanceId.empty() ? d.identity.id
                                                          : d.identity.instanceId;
                } else {
                    auto it = d.attributes.find(node.propertyKey);
                    if (it == d.attributes.end()) return;   // 缺失属性不匹配
                    value = it->second;
                }
                if (!matcher::MatchText(value, node.property)) return;
            }
        }
        candidates.push_back(&d);

        // 5) 状态（仅无专有条件时逐台判断）
        if (node.specific == SpecificCondition::None && !StateSatisfied(d.state, node.state)) return;

        // 全部命中
        ++hitCount;
        if (firstName.empty() && detail != nullptr) firstName = DisplayNameOf(d, idx);
    };

    if (scan) {
        for (size_t di : *scan) visitDevice(di);
    } else {
        for (size_t di = 0; di < devices.size(); ++di) visitDevice(di);
    }

    // 专有条件：基于候选集合整体求值，取代 hitCount > 0
    if (node.specific != SpecificCondition::None) {
        std::wstring specificDesc;
        const bool met = EvaluateSpecificLeaf(node, candidates, &specificDesc);
        if (detail) {
            *detail = std::wstring(CategoryText(node.category != DeviceCategory::Unknown
                                                    ? node.category : CategoryOfType(node.type)));
            if (node.type != DeviceType::Unknown) *detail += std::wstring(L"/") + DeviceTypeText(node.type);
            if (!node.name.pattern.empty())
                *detail += std::wstring(L" name") + MatchModeSymbol(node.name.mode) + node.name.pattern;
            if (!node.propertyKey.empty() && !node.property.pattern.empty())
                *detail += std::wstring(L" ") + node.propertyKey +
                           MatchModeSymbol(node.property.mode) + node.property.pattern;
            *detail += L" " + specificDesc;
        }
        return met;
    }

    if (detail) {
        *detail = std::wstring(CategoryText(node.category != DeviceCategory::Unknown
                                                ? node.category : CategoryOfType(node.type)));
        if (node.type != DeviceType::Unknown) *detail += std::wstring(L"/") + DeviceTypeText(node.type);
        if (!node.name.pattern.empty())
            *detail += std::wstring(L" name") + MatchModeSymbol(node.name.mode) + node.name.pattern;
        if (!node.propertyKey.empty() && !node.property.pattern.empty())
            *detail += std::wstring(L" ") + node.propertyKey +
                       MatchModeSymbol(node.property.mode) + node.property.pattern;
        *detail += std::wstring(L" ") + StateText(node.state);
        if (hitCount > 0)
            *detail += L": met (" + std::to_wstring(hitCount) + L" device(s): " + firstName + L")";
        else
            *detail += L": not met (no matching device)";
    }
    return hitCount > 0;
}

} // namespace

bool IsGroupTarget(const std::wstring& target) {
    // "group:" 共 6 个字符；必须还有名称才算分组条件。
    return target.size() > 6 && target.compare(0, 6, kGroupPrefix) == 0;
}

std::wstring GroupNameOf(const std::wstring& target) {
    return IsGroupTarget(target) ? target.substr(6) : std::wstring();
}

bool IsAttributeLeaf(const ConditionNode& node) {
    return !node.isGroup && node.deviceId.empty() &&
           node.source.type == EventSourceType::None &&
           (node.category != DeviceCategory::Unknown || node.type != DeviceType::Unknown);
}

bool IsSourceLeaf(const ConditionNode& node) {
    return !node.isGroup && node.source.type != EventSourceType::None;
}

// ---------------------------------------------------------------- 事件源叶子（v3）

namespace {

// 进程匹配文本：兼容用户填 "chrome" / "chrome.exe" / 完整路径（大小写不敏感）。
// 进程名/路径在 SourceContext 中统一小写存储；pattern 走 matcher（默认不区分大小写）。
const wchar_t* SourceTypeText(EventSourceType t) {
    switch (t) {
    case EventSourceType::Process: return L"Process";
    case EventSourceType::Window: return L"Window";
    case EventSourceType::Schedule: return L"Schedule";
    default: return L"Source";
    }
}

} // namespace

bool EvaluateSourceLeaf(const ConditionNode& node, const SourceContext& src,
                        std::wstring* detail) {
    const auto& s = node.source;
    switch (s.type) {
    case EventSourceType::Process: {
        // 进程事件：按进程名或完整路径匹配（pattern 为空 = 任意进程）。
        // Running = 有匹配进程在跑；NotRunning = 系统里没有匹配进程。
        bool found = false;
        std::wstring hitName;
        for (const auto& p : src.Processes()) {
            const bool nameHit = s.process.pattern.empty() ||
                                 matcher::MatchText(p.name, s.process) ||
                                 matcher::MatchText(p.path, s.process);
            if (nameHit) { found = true; hitName = p.name; break; }
        }
        const bool met = s.processEvent == ProcessEventKind::Running ? found : !found;
        if (detail) {
            *detail = std::wstring(L"Process ") + MatchModeSymbol(s.process.mode) + s.process.pattern +
                      (s.processEvent == ProcessEventKind::Running ? L" running" : L" not running") +
                      (found ? L": met (" + hitName + L")" : L": not met");
        }
        return met;
    }
    case EventSourceType::Window: {
        // 窗口事件：当前前台窗口的标题 / 类名同时匹配两个模式才成立。
        // 没有前台窗口（空标题）视为不成立，避免无窗口时误触发。
        const bool hasTitle = !s.windowTitle.pattern.empty();
        const bool hasClass = !s.windowClass.pattern.empty();
        if (!hasTitle && !hasClass) {
            if (detail) *detail = L"Window (no title/class pattern): not met";
            return false;
        }
        for (const auto& w : src.Windows()) {
            if (w.title.empty() && w.className.empty()) continue;
            if (hasTitle && !matcher::MatchText(w.title, s.windowTitle)) continue;
            if (hasClass && !matcher::MatchText(w.className, s.windowClass)) continue;
            if (detail) *detail = L"Window \"" + w.title + L"\": met (foreground)";
            return true;
        }
        if (detail) *detail = L"Window \"" + s.windowTitle.pattern + L"\": not met (not foreground)";
        return false;
    }
    case EventSourceType::Schedule: {
        // 定时事件：当前本地时刻落在指定分钟（±30 秒容差视为同一分钟）且星期匹配。
        // 求值时刻取自 src.now（0 = 当前系统时间），便于单测注入固定时间。
        std::time_t now = src.now != 0 ? src.now : std::time(nullptr);
        std::tm lt{};
        localtime_s(&lt, &now);
        const int curMin = lt.tm_hour * 60 + lt.tm_min;
        const int weekday = (lt.tm_wday + 6) % 7;   // 周一=0 … 周日=6
        const bool dayHit = DayMatchesMask(s.scheduleDaysMask, weekday);
        // 分钟精度匹配：求值时刻的分钟数等于设定分钟
        const bool met = dayHit && curMin == s.scheduleMinute;
        if (detail) {
            *detail = L"Schedule " + FormatHHMM(s.scheduleMinute) + L" on " +
                      (dayHit ? L"matching day" : L"non-matching day") +
                      (met ? L": met" : L": not met");
        }
        return met;
    }
    case EventSourceType::Power: {
        // 电源事件（第 4 轮续，审计 1.7）：按当前电源快照求值。
        // 采集失败（unknown）时一律不满足（不能凭空触发）。
        if (src.power.unknown) {
            if (detail) *detail = L"Power state unavailable: not met";
            return false;
        }
        switch (s.powerCond) {
        case PowerConditionType::OnAcPower: {
            const bool met = src.power.onAcPower;
            if (detail) *detail = met ? L"On AC power: met" : L"On AC power: not met (on battery)";
            return met;
        }
        case PowerConditionType::OnBattery: {
            const bool met = !src.power.onAcPower;
            if (detail) *detail = met ? L"On battery: met" : L"On battery: not met (on AC)";
            return met;
        }
        case PowerConditionType::BatteryBelow: {
            const int pct = src.power.hasBattery ? src.power.batteryPercent : 100;
            const bool met = src.power.hasBattery && pct < s.batteryPercent;
            if (detail) {
                *detail = L"Battery below " + std::to_wstring(s.batteryPercent) + L"%: " +
                          (met ? L"met (" + std::to_wstring(pct) + L"%)"
                               : (src.power.hasBattery ? L"not met (" + std::to_wstring(pct) + L"%)"
                                                       : L"not met (no battery)"));
            }
            return met;
        }
        case PowerConditionType::Charging: {
            const bool met = src.power.charging;
            if (detail) *detail = met ? L"Charging: met" : L"Charging: not met";
            return met;
        }
        }
        return false;
    }
    case EventSourceType::Session: {
        // 会话事件（第 4 轮续，审计 1.7）：按会话快照求值（锁屏 / 解锁 / 登录 / 未登录）。
        switch (s.sessionCond) {
        case SessionConditionType::Locked: {
            const bool met = src.session.loggedOn && src.session.locked;
            if (detail) *detail = met ? L"Session locked: met" : L"Session locked: not met";
            return met;
        }
        case SessionConditionType::Unlocked: {
            const bool met = src.session.loggedOn && !src.session.locked;
            if (detail) *detail = met ? L"Session unlocked: met" : L"Session unlocked: not met";
            return met;
        }
        case SessionConditionType::LoggedOn: {
            const bool met = src.session.loggedOn;
            if (detail) *detail = met ? L"Logged on: met" : L"Logged on: not met";
            return met;
        }
        case SessionConditionType::LoggedOff: {
            const bool met = !src.session.loggedOn;
            if (detail) *detail = met ? L"Logged off: met" : L"Logged off: not met";
            return met;
        }
        }
        return false;
    }
    case EventSourceType::Service: {
        // 服务状态事件（第 5 轮续，审计 1.6）：按 daemon 采集的服务快照求值。
        // 服务名大小写不敏感（与 Windows 服务名一致）；快照里没有该服务（未采集/
        // 服务不存在）时按「未运行」处理并写 detail 说明，避免误触发 Running。
        const std::wstring want = utils::ToLower(s.serviceName);
        bool found = false;
        bool running = false;
        for (const auto& kv : src.Services().running) {
            if (kv.first == want) {
                found = true;
                running = kv.second;
                break;
            }
        }
        if (s.serviceName.empty()) {
            if (detail) *detail = L"Service name is empty: not met";
            return false;
        }
        if (!found) {
            if (detail) *detail = L"Service " + s.serviceName + L" not enumerated: not met";
            return false;
        }
        const bool wantRunning = s.serviceCond == ServiceConditionType::Running;
        const bool met = wantRunning ? running : !running;
        if (detail) {
            *detail = L"Service " + s.serviceName +
                      (wantRunning ? L" running: " : L" stopped: ") +
                      (met ? L"met" : (running ? L"not met (running)" : L"not met (stopped)"));
        }
        return met;
    }
    default:
        if (detail) *detail = L"Unknown event source: not met";
        return false;
    }
}

DeviceStateGetter MakeDeviceStateGetter(const std::vector<DeviceInfo>& devices,
                                        const std::vector<DeviceMeta>& metas) {
    auto idx = BuildIndex(devices, metas);
    return MakeStateGetterFromIndex(devices, std::move(idx));
}

// ---------------------------------------------------------------- 属性匹配叶子

bool EvaluateAttributeLeaf(const ConditionNode& node,
                           const std::vector<DeviceInfo>& devices,
                           const std::vector<DeviceMeta>& metas,
                           std::wstring* detail) {
    auto idx = BuildIndex(devices, metas);
    return EvaluateAttributeLeafImpl(node, devices, *idx, detail);
}

// ---------------------------------------------------------------- 组求值
// 两套入口：
//   1) getter 版（旧 API）：只支持设备 Id / 分组叶子（保留给既有单测与 DryRun 旧路径）；
//   2) 设备快照版（新 API）：完整支持 属性匹配叶子 + 设备 Id/分组叶子，规则引擎主用。

namespace {

ConditionEval EvaluateGroupWithContext(const ConditionGroup& group,
                                       const std::vector<DeviceInfo>& devices,
                                       const EvalIndex& idx,
                                       const DeviceStateGetter& get,
                                       const SourceContext& src) {
    ConditionEval out;
    out.isGroup = true;
    out.logic = group.logic;
    out.state = ConditionState::Connected;
    if (group.children.empty()) {
        out.detail = L"Empty condition group (never met)";
        out.met = false;
        return out;
    }

    for (const auto& node : group.children) {
        if (!node.enabled) continue;   // 条目级禁用：该条件不参与求值
        if (node.isGroup) {
            out.children.push_back(EvaluateGroupWithContext(node.group, devices, idx, get, src));
            continue;
        }
        ConditionEval leaf;
        if (IsSourceLeaf(node)) {
            // v3 事件源叶子（进程 / 窗口 / 定时）：独立于设备快照求值
            std::wstring detail;
            leaf.met = EvaluateSourceLeaf(node, src, &detail);
            leaf.target = detail;
            leaf.state = node.state;
            leaf.detail = detail;
        } else if (IsAttributeLeaf(node)) {
            // 新版属性匹配叶子：扫描设备快照
            std::wstring detail;
            leaf.met = EvaluateAttributeLeafImpl(node, devices, idx, &detail);
            leaf.target = detail;      // 试运行面板展示用
            leaf.state = node.state;
            leaf.detail = detail;
        } else {
            leaf.target = node.deviceId;
            leaf.state = node.state;
            leaf.met = get(node.deviceId, node.state);
            if (IsGroupTarget(node.deviceId)) {
                leaf.detail = L"Group \"" + GroupNameOf(node.deviceId) + L"\"" + StateText(node.state) +
                              (leaf.met ? L": met" : L": not met");
            } else {
                leaf.detail = L"Device " + node.deviceId + L" " + StateText(node.state) +
                              (leaf.met ? L": met" : L": not met");
            }
        }
        out.children.push_back(std::move(leaf));
    }

    // 全部子项被禁用时，AND 的 all_of(空) 会误判为 true，必须显式否决
    if (out.children.empty()) {
        out.met = false;
        out.detail = L"All conditions disabled (never met)";
        return out;
    }

    switch (group.logic) {
    case LogicOp::And:
        out.met = std::all_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return c.met; });
        break;
    case LogicOp::Or:
        out.met = std::any_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return c.met; });
        break;
    case LogicOp::Not:
        out.met = std::any_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return !c.met; });
        break;
    }
    out.detail = std::wstring(LogicText(group.logic)) + L" (" +
                 std::to_wstring(out.children.size()) + L" item(s))" +
                 (out.met ? L" met" : L" not met");
    return out;
}

// 规则引擎热路径：与 EvaluateGroupWithContext 语义完全一致，但不构建 ConditionEval
// 结果树与描述字符串（仅试运行面板需要 detail），并支持逻辑短路，避免每次设备事件
// 为每个叶子分配多个 std::wstring。
bool EvaluateGroupFast(const ConditionGroup& group,
                       const std::vector<DeviceInfo>& devices,
                       const EvalIndex& idx,
                       const DeviceStateGetter& get,
                       const SourceContext& src) {
    auto evalOne = [&](const ConditionNode& n) -> bool {
        if (n.isGroup) return EvaluateGroupFast(n.group, devices, idx, get, src);
        // 事件源叶子必须先于属性/设备分派：其 deviceId 为空，若落到设备 getter 恒为不成立
        if (IsSourceLeaf(n)) return EvaluateSourceLeaf(n, src, nullptr);
        if (IsAttributeLeaf(n)) return EvaluateAttributeLeafImpl(n, devices, idx, nullptr);
        return get(n.deviceId, n.state);
    };
    bool hasEnabled = false;
    switch (group.logic) {
    case LogicOp::And:
        for (const auto& n : group.children) {
            if (!n.enabled) continue;
            hasEnabled = true;
            if (!evalOne(n)) return false;
        }
        return hasEnabled;
    case LogicOp::Or:
    case LogicOp::Not:
        for (const auto& n : group.children) {
            if (!n.enabled) continue;
            hasEnabled = true;
            const bool met = evalOne(n);
            // Not = "None of"：任一子项为假即成立，与详细路径的 any_of(!c.met) 一致
            if (group.logic == LogicOp::Or ? met : !met) return true;
        }
        return false;
    }
    return false;
}

} // namespace

ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const DeviceStateGetter& get) {
    // 旧签名：无设备上下文，属性叶子一律判不成立（调用方应迁移到设备快照版）
    ConditionEval out;
    out.isGroup = true;
    out.logic = group.logic;
    out.state = ConditionState::Connected;
    if (group.children.empty()) {
        out.detail = L"Empty condition group (never met)";
        out.met = false;
        return out;
    }

    for (const auto& node : group.children) {
        if (!node.enabled) continue;   // 条目级禁用：该条件不参与求值
        if (node.isGroup) {
            out.children.push_back(EvaluateConditionGroupDetailed(node.group, get));
            continue;
        }
        ConditionEval leaf;
        leaf.target = node.deviceId;
        leaf.state = node.state;
        leaf.met = get(node.deviceId, node.state);
        if (IsGroupTarget(node.deviceId)) {
            leaf.detail = L"Group \"" + GroupNameOf(node.deviceId) + L"\"" + StateText(node.state) +
                          (leaf.met ? L": met" : L": not met");
        } else {
            leaf.detail = L"Device " + node.deviceId + L" " + StateText(node.state) +
                          (leaf.met ? L": met" : L": not met");
        }
        out.children.push_back(std::move(leaf));
    }

    // 全部子项被禁用时，AND 的 all_of(空) 会误判为 true，必须显式否决
    if (out.children.empty()) {
        out.met = false;
        out.detail = L"All conditions disabled (never met)";
        return out;
    }

    switch (group.logic) {
    case LogicOp::And:
        out.met = std::all_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return c.met; });
        break;
    case LogicOp::Or:
        out.met = std::any_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return c.met; });
        break;
    case LogicOp::Not:
        out.met = std::any_of(out.children.begin(), out.children.end(),
                              [](const ConditionEval& c) { return !c.met; });
        break;
    }
    out.detail = std::wstring(LogicText(group.logic)) + L" (" +
                 std::to_wstring(out.children.size()) + L" item(s))" +
                 (out.met ? L" met" : L" not met");
    return out;
}

ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const std::vector<DeviceInfo>& devices,
                                             const std::vector<DeviceMeta>& metas) {
    // 无事件源上下文的旧 3 参数入口：事件源叶子按「未满足」处理
    return EvaluateConditionGroupDetailed(group, devices, metas, SourceContext{});
}

ConditionEval EvaluateConditionGroupDetailed(const ConditionGroup& group,
                                             const std::vector<DeviceInfo>& devices,
                                             const std::vector<DeviceMeta>& metas,
                                             const SourceContext& src) {
    auto idx = BuildIndex(devices, metas);
    auto get = MakeStateGetterFromIndex(devices, idx);
    return EvaluateGroupWithContext(group, devices, *idx, get, src);
}

static bool HasEnabledCondition(const ConditionGroup& g) {
    for (const auto& n : g.children) {
        if (!n.enabled) continue;
        if (!n.isGroup || HasEnabledCondition(n.group)) return true;
    }
    return false;
}

bool EvaluateRuleConditions(const RuleConfig& rule,
                            const std::vector<DeviceInfo>& devices,
                            const std::vector<DeviceMeta>& metas,
                            const SourceContext& src) {
    // 同一份设备快照同时服务 Include 与 Exclude 两组：索引只建一次。
    auto idx = BuildIndex(devices, metas);
    auto get = MakeStateGetterFromIndex(devices, idx);
    // Include：满足才成立
    if (!EvaluateGroupFast(rule.conditions, devices, *idx, get, src)) return false;
    // Exclude：默认 OR 组，任意命中即否决；无启用项 = 无排除
    if (!HasEnabledCondition(rule.exclusions)) return true;
    return !EvaluateGroupFast(rule.exclusions, devices, *idx, get, src);
}

} // namespace hl
