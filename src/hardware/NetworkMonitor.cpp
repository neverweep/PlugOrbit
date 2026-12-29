#include "NetworkMonitor.h"
#include "DeviceRegistry.h"
#include "Logger.h"
#include "Utils.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <wlanapi.h>
#include <algorithm>

#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "wlanapi.lib")

namespace hl {
namespace {

// 适配器条目（枚举中间结果，enumerate 与轮询共用）
struct AdapterEntry {
    DeviceInfo info;
    bool wireless = false;
    bool physicallyConnected = false;
    bool operUp = false;
    std::wstring ssid;
};

// 适配器键规范化：去大括号 + 小写。IP Helper 的 AdapterName 形如
// "{44449845-...}"，WlanEnumInterfaces 给的是 GUID 结构体 —— 两种来源
// 必须映射到同一键，否则 SSID 永远匹配不上。
std::wstring NormalizeAdapterKey(const std::wstring& guid) {
    std::wstring s = guid;
    if (!s.empty() && s.front() == L'{') s = s.substr(1);
    if (!s.empty() && s.back() == L'}') s.pop_back();
    return utils::ToLower(s);
}

} // namespace (anon)

// WLAN 会话 RAII 包装：查询所有无线接口的当前连接 SSID。
// 只取 wlan_intf_opcode_current_connection —— 即「当前已连接」的网络，
// 不会把周围扫描到的 SSID 误当作连接。
struct NetworkMonitor::WlanSessionImpl {
public:
    WlanSessionImpl() {
        DWORD version = 2;
        const DWORD rc = ::WlanOpenHandle(version, nullptr, &version, &handle_);
        if (rc != ERROR_SUCCESS) {
            handle_ = nullptr;
            LogOnce(L"WlanOpenHandle failed rc=" + std::to_wstring(rc));
        }
    }
    ~WlanSessionImpl() { if (handle_) ::WlanCloseHandle(handle_, nullptr); }
    WlanSessionImpl(const WlanSessionImpl&) = delete;
    WlanSessionImpl& operator=(const WlanSessionImpl&) = delete;

    // 返回 接口GUID -> SSID（仅已关联的接口）。
    // key 是规范化形态：去大括号 + 大写（与 GetAdaptersAddresses 的 AdapterName
    // 匹配时按同一规范化函数处理，避免大括号/大小写差异导致 SSID 全部落空）。
    std::map<std::wstring, std::wstring> currentSsids() const {
        std::map<std::wstring, std::wstring> out;
        if (!handle_) return out;
        PWLAN_INTERFACE_INFO_LIST ifList = nullptr;
        const DWORD erc = ::WlanEnumInterfaces(handle_, nullptr, &ifList);
        if (erc != ERROR_SUCCESS) {
            LogOnce(L"WlanEnumInterfaces failed rc=" + std::to_wstring(erc));
            return out;
        }
        for (DWORD i = 0; i < ifList->dwNumberOfItems; ++i) {
            const GUID& guid = ifList->InterfaceInfo[i].InterfaceGuid;
            DWORD size = 0;
            WLAN_OPCODE_VALUE_TYPE opType = wlan_opcode_value_type_invalid;
            PWLAN_CONNECTION_ATTRIBUTES conn = nullptr;
            const DWORD qrc = ::WlanQueryInterface(handle_, &guid,
                                     wlan_intf_opcode_current_connection,
                                     nullptr, &size, reinterpret_cast<PVOID*>(&conn), &opType);
            if (qrc != ERROR_SUCCESS || !conn) {
                // ERROR_NOT_FOUND(1168) / WLAN_INVALID_STATE(5023) 表示无线接口
                // 当前未关联任何网络（例如只用有线网），属正常状态而非监控故障。
                // 此前每启动一次 daemon 就往日志里写一条 WARN，误导排障。
                // 5023 = WLAN_INVALID_STATE（接口未关联）
                if (qrc != ERROR_NOT_FOUND && qrc != 5023) {
                    LogOnce(L"WlanQueryInterface(current_connection) failed rc=" +
                            std::to_wstring(qrc));
                }
                continue;
            }
            // dot11Ssid.uSSIDLength == 0 表示未关联任何网络
            if (conn->wlanAssociationAttributes.dot11Ssid.uSSIDLength > 0) {
                const auto& ssid = conn->wlanAssociationAttributes.dot11Ssid;
                // SSID 是字节数组，可能含非 UTF-8 内容；按本地 ANSI 语义转宽字符
                std::string raw(reinterpret_cast<const char*>(ssid.ucSSID),
                                ssid.uSSIDLength);
                out[NormalizeAdapterKey(utils::GuidToString(guid))] = utils::Utf8ToWide(raw);
            } else {
                LogOnce(L"Current connection attributes empty (uSSIDLength=0; interface may not be associated)");
            }
            ::WlanFreeMemory(conn);
        }
        if (ifList) ::WlanFreeMemory(ifList);
        return out;
    }

private:
    // 失败日志只打一次（轮询每 3 秒一次，刷屏没意义）
    static void LogOnce(const std::wstring& msg) {
        static bool logged = false;
        if (logged) return;
        logged = true;
        HL_LOG(1, EventType::Warning, L"", L"", L"Network monitor - SSID", msg);
    }

    HANDLE handle_ = nullptr;
};

namespace {

bool MacToString(const UCHAR* addr, ULONG len, std::wstring& out) {
    if (len == 0 || len > 8) return false;
    wchar_t buf[32]{};
    for (ULONG i = 0; i < len; ++i)
        swprintf(buf + i * 3, 4, L"%02X-", addr[i]);
    out = buf;
    if (!out.empty()) out.pop_back();   // 去掉末尾 '-'
    return true;
}

} // namespace

// 成员会话（不完整类型）的删除器：WlanSessionImpl 析构里 WlanCloseHandle。
void NetworkMonitor::WlanDeleter::operator()(WlanSessionImpl* p) const { delete p; }
NetworkMonitor::~NetworkMonitor() = default;

std::vector<DeviceInfo> NetworkMonitor::enumerate() {
    std::vector<DeviceInfo> out;

    // 1) 无线接口的当前 SSID（一次性查询，供所有无线网卡共用）
    // CPU 优化：WLAN 句柄复用成员会话（daemon 每 3 秒轮询一次，原先每轮
    // WlanOpenHandle/WlanCloseHandle 一次，且当前 SSID 只在无线路由场景下有内容）。
    if (!wlan_) wlan_.reset(new WlanSessionImpl());
    const auto ssids = wlan_->currentSsids();

    // 2) 枚举所有适配器（含已禁用/断开的：GAA_FLAG_INCLUDE_ALL_INTERFACES）
    ULONG bytes = 32 * 1024;
    std::vector<BYTE> buf(bytes);
    auto* addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    ULONG r = ::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                     nullptr, addrs, &bytes);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(bytes);
        addrs = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
        r = ::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_ALL_INTERFACES,
                                   nullptr, addrs, &bytes);
    }
    if (r != NO_ERROR) {
        HL_LOG(1, EventType::Warning, L"", L"", L"Network monitor",
               L"GetAdaptersAddresses failed: " + utils::ErrorToString(r));
        return out;
    }

    for (auto* a = addrs; a; a = a->Next) {
        // 只关心物理网卡：以太网(6) 与 802.11(71)；跳过回环/隧道/虚拟交换机
        if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211) continue;

        // 过滤 NDIS 过滤器绑定（WFP / QoS Packet Scheduler / WiFi Filter 等）：
        // 它们与真实网卡一一对应，不承载独立连接，只会污染设备列表。
        // WiFi Direct 虚拟端口（"本地连接* N"）同理跳过。
        MIB_IF_ROW2 row{};
        row.InterfaceLuid = a->Luid;
        const bool hasRow = ::GetIfEntry2(&row) == NO_ERROR;
        if (hasRow && row.InterfaceAndOperStatusFlags.FilterInterface) continue;
        const std::wstring fname = a->FriendlyName;
        if (fname.rfind(L"本地连接*", 0) == 0 || fname.rfind(L"Local Area Connection*", 0) == 0)
            continue;

        AdapterEntry e;
        e.info.identity.type = a->IfType == IF_TYPE_IEEE80211
            ? DeviceType::WirelessNetwork : DeviceType::WiredNetwork;
        e.info.identity.friendlyName = a->FriendlyName;
        e.info.identity.description = L"Network adapter";
        // AdapterName 是 ASCII GUID 字符串（如 "{4D36E972-...}"），作稳定实例 ID
        const std::wstring guidStr = utils::Utf8ToWide(a->AdapterName);
        e.info.identity.instanceId = guidStr;
        e.info.identity.id = L"NET\\" + NormalizeAdapterKey(guidStr);
        e.info.identity.physicalId = e.info.identity.id;   // 网卡本身即物理实体
        e.wireless = a->IfType == IF_TYPE_IEEE80211;

        e.info.attributes[L"adapter"] = a->FriendlyName;
        if (a->PhysicalAddressLength > 0 && a->PhysicalAddressLength <= 8) {
            std::wstring mac;
            if (MacToString(a->PhysicalAddress, a->PhysicalAddressLength, mac))
                e.info.attributes[L"mac"] = mac;
        }

        // 运行状态与物理连接状态：OperStatus 是「网络可用」，MediaConnectState 是物理链路
        if (hasRow) {
            e.physicallyConnected =
                row.MediaConnectState == MediaConnectStateConnected;
            e.operUp = row.OperStatus == IfOperStatusUp;
        }
        // 禁用的网卡 OperStatus == IfOperStatusNotPresent / Down 且 AdminStatus Down
        if (a->OperStatus == IfOperStatusNotPresent) {
            e.info.state = DeviceState::Disabled;
        } else if (e.physicallyConnected && e.operUp) {
            e.info.state = DeviceState::Connected;
        } else {
            e.info.state = DeviceState::Disconnected;
        }

        e.info.attributes[L"link"] = e.physicallyConnected ? L"connected" : L"disconnected";
        if (e.operUp && e.physicallyConnected) e.info.attributes[L"available"] = L"1";

        // 首个单播 IPv4 地址（供条件按 IP 匹配；无地址说明网络层不可用）。
        // 直接按字节格式化，不经 winsock 函数（避免 WSAStartup 依赖）。
        for (auto* ua = a->FirstUnicastAddress; ua; ua = ua->Next) {
            if (ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sa = reinterpret_cast<sockaddr_in*>(ua->Address.lpSockaddr);
            const auto& b = sa->sin_addr.S_un.S_un_b;
            wchar_t ip[32]{};
            swprintf(ip, 32, L"%u.%u.%u.%u", b.s_b1, b.s_b2, b.s_b3, b.s_b4);
            e.info.attributes[L"ip"] = ip;
            break;
        }

        // 无线网卡：附加当前 SSID（未连接则为空，绝不用附近扫描结果）。
        // 注意按规范化 GUID 键查找，不能带 "NET\\" 设备 id 前缀。
        if (e.wireless) {
            auto it = ssids.find(NormalizeAdapterKey(guidStr));
            e.ssid = it != ssids.end() ? it->second : std::wstring();
            if (!e.ssid.empty()) e.info.attributes[L"ssid"] = e.ssid;
        }

        e.info.lastSeen = utils::Now();
        out.push_back(std::move(e.info));
    }
    return out;
}

std::wstring NetworkMonitor::currentSsid(const std::wstring& adapterGuid) {
    if (!wlan_) wlan_.reset(new WlanSessionImpl());
    const auto ssids = wlan_->currentSsids();
    auto it = ssids.find(adapterGuid);
    return it != ssids.end() ? it->second : std::wstring();
}

std::vector<DeviceEvent> NetworkMonitor::verifyNetworkStates() {
    std::vector<DeviceEvent> events;
    const auto current = enumerate();

    for (const auto& d : current) {
        const bool connected = d.state == DeviceState::Connected;
        const std::wstring ssid = d.attributes.count(L"ssid") ? d.attributes.at(L"ssid") : L"";
        const std::wstring id = d.identity.id;

        LastState& last = lastStates_[id];

        if (!initialized_) {
            // 首轮：只建基线
            last = { connected, ssid };
            DeviceRegistry::instance().upsert(d);
            continue;
        }

        DeviceRegistry::instance().upsert(d);

        // 1) 连接状态变化 -> NetworkConnected / NetworkDisconnected
        //    状态稳定次数（settings.stateStableCount）：变化需连续 N 轮轮询一致才
        //    采信（N=1 即变即报，等价旧行为）。决策逻辑抽成纯函数 DecideStableConn
        //    以便单测；DeviceRegistry 的 upsert 始终执行——设备列表如实显示当前
        //    物理状态，稳定阈值只约束「要不要为它发规则事件」。
        const bool hasPending = pendingConn_.count(id) > 0;
        const PendingConn pc = hasPending ? pendingConn_.at(id) : PendingConn{};
        const StableConnDecision dec = DecideStableConn(
            connected, last.connected, hasPending, pc.connected, pc.hits, stableCount_);
        bool connConfirmed = false;
        if (dec.confirm) {
            connConfirmed = true;
            pendingConn_.erase(id);
        } else if (dec.newPendingValid) {
            pendingConn_[id] = { dec.newPendingConnected, dec.newPendingHits };
        } else {
            pendingConn_.erase(id);
        }

        if (connConfirmed) {
            DeviceEvent e;
            e.type = connected ? EventType::NetworkConnected : EventType::NetworkDisconnected;
            e.deviceId = id;
            e.physicalId = d.identity.physicalId;
            e.deviceType = d.identity.type;
            e.connected = connected;
            e.timestamp = utils::Now();
            events.push_back(e);
            last.connected = connected;   // 采信新状态（后续差分基线同步）
        }

        // 2) SSID 变化：候选需连续两轮一致才确认（轮询 3 秒一轮 => 至少 3 秒稳定）
        //    仅当连接状态已稳定（本轮不是确认轮也不是候选轮）时评估 SSID，
        //    避免状态确认期间顺带发射旧基线上的 SSID 噪音事件。
        const bool connSettled = !connConfirmed && !dec.newPendingValid;
        if (connSettled && d.identity.type == DeviceType::WirelessNetwork &&
            !ssid.empty() && ssid != last.ssid) {
            auto pend = pendingSsid_.find(id);
            if (pend != pendingSsid_.end() && pend->second == ssid) {
                // 连续两轮一致 -> 确认切换
                pendingSsid_.erase(pend);
                DeviceEvent e;
                e.type = EventType::SsidChanged;
                e.deviceId = id;
                e.physicalId = d.identity.physicalId;
                e.deviceType = d.identity.type;
                e.connected = connected;
                e.timestamp = utils::Now();
                events.push_back(e);
                last.ssid = ssid;
            } else if (pend == pendingSsid_.end()) {
                pendingSsid_[id] = ssid;    // 首次出现的新候选，等下一轮确认
            } else {
                pend->second = ssid;        // 候选变化，重新等待
            }
        }
        (void)ssid;
    }

    initialized_ = true;
    // 事件交给 DeviceMonitor::emit 统一记录与转发（此处不重复 emit）
    return events;
}

void NetworkMonitor::emit(const DeviceEvent& e) {
    if (callback_) callback_(e);
}

} // namespace hl
