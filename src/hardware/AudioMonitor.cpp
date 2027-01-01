#include "AudioMonitor.h"
#include "DeviceRegistry.h"
#include "Logger.h"
#include "Utils.h"

#include <windows.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <propsys.h>

#include <algorithm>

namespace hl {

namespace {

// 把 PROPVARIANT 字符串（PWSTR）转为 wstring 并释放。
std::wstring takePropString(PROPVARIANT& pv) {
    std::wstring out;
    if (pv.vt == VT_LPWSTR && pv.pwszVal) {
        out = pv.pwszVal;
    }
    ::PropVariantClear(&pv);
    return out;
}

// 读取设备的友好名（PKEY_Device_FriendlyName），失败返回设备 id 的后段。
std::wstring deviceFriendlyName(IMMDevice* dev) {
    IPropertyStore* store = nullptr;
    if (FAILED(dev->OpenPropertyStore(STGM_READ, &store)) || !store) return {};
    std::wstring name;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &pv))) {
        name = takePropString(pv);
    } else {
        PropVariantClear(&pv);
    }
    store->Release();
    return name;
}

// 组装一台音频端点设备。
DeviceInfo makeEndpoint(IMMDevice* dev, EDataFlow flow) {
    DeviceInfo info;
    info.identity.type = (flow == eRender) ? DeviceType::Speaker : DeviceType::AudioInput;
    info.state = DeviceState::Connected;   // 枚举仅返回已存在的端点（ACTIVE 过滤在 enumerate）
    info.lastSeen = utils::Now();

    LPWSTR wid = nullptr;
    if (SUCCEEDED(dev->GetId(&wid)) && wid) {
        const std::wstring id = wid;
        ::CoTaskMemFree(wid);
        info.identity.id = L"AUDIO\\" + id;
        info.identity.physicalId = info.identity.id;
        info.identity.instanceId = id;
    }

    const std::wstring friendly = deviceFriendlyName(dev);
    info.identity.friendlyName = friendly.empty() ? info.identity.instanceId : friendly;
    utils::EnsureFriendlyName(info.identity);

    // 端点属性（供条件匹配）：方向、端点 id
    info.attributes[L"endpoint_id"] = info.identity.instanceId;
    info.attributes[L"direction"] = (flow == eRender) ? L"render" : L"capture";
    info.attributes[L"friendly_name"] = info.identity.friendlyName;
    return info;
}

// 枚举指定方向的所有端点（仅 ACTIVE 视为存在；NOTPRESENT/DISABLED/UNPLUGGED 不产出）。
std::vector<DeviceInfo> enumerateFlow(IMMDeviceEnumerator* enumerator, EDataFlow flow) {
    std::vector<DeviceInfo> out;
    IMMDeviceCollection* coll = nullptr;
    if (FAILED(enumerator->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &coll)) || !coll)
        return out;
    UINT count = 0;
    coll->GetCount(&count);
    for (UINT i = 0; i < count; ++i) {
        IMMDevice* dev = nullptr;
        if (FAILED(coll->Item(i, &dev)) || !dev) continue;
        out.push_back(makeEndpoint(dev, flow));
        dev->Release();
    }
    coll->Release();
    return out;
}

} // namespace

std::vector<DeviceInfo> AudioMonitor::enumerate() {
    std::vector<DeviceInfo> out;

    // COM 公寓约束：缓存的 IMMDeviceEnumerator 必须在「创建它的公寓仍存活」时使用。
    // 之前每次调用都 CoInitializeEx→CoCreateInstance→CoUninitialize 成对收尾，公寓在
    // 返回时就被销毁；若把枚举器缓存下来、下轮再调 EnumAudioEndpoints，就是在
    // 已关闭的公寓上调用 COM 对象 → 实测（MinGW 构建 daemon 启动扫描）0xc0000005。
    // 修复：本轮内完成「初始化 → 调用 → 反初始化」，不再跨调用缓存枚举器。
    // CPU 方面保留优化「仅当存在无线网卡时才打开 WLAN 句柄」的思路一致：
    // 只在确有音频枚举时初始化 COM（这一步由 Core Audio 提供，开销可接受）。
    const HRESULT initHr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool weInited = SUCCEEDED(initHr);
    IMMDeviceEnumerator* enumerator = nullptr;
    const HRESULT hr = ::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator),
                                          reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(hr) && enumerator) {
        auto render = enumerateFlow(enumerator, eRender);
        auto capture = enumerateFlow(enumerator, eCapture);
        out.insert(out.end(), render.begin(), render.end());
        out.insert(out.end(), capture.begin(), capture.end());
        enumerator->Release();
    }
    if (weInited) ::CoUninitialize();
    return out;
}

std::vector<DeviceEvent> AudioMonitor::verifyAudioStates() {
    std::vector<DeviceEvent> events;
    const auto current = enumerate();

    if (!initialized_) {
        // 首轮：只建基线（不把启动前存在的端点当「刚插入」）
        for (const auto& d : current) {
            lastState_[d.identity.id] = true;
            DeviceRegistry::instance().upsert(d);
        }
        initialized_ = true;
        return events;
    }

    // 差分：新出现（或从断开回到连接）→ 到达事件；消失 → 移除事件
    for (const auto& d : current) {
        DeviceRegistry::instance().upsert(d);
        auto it = lastState_.find(d.identity.id);
        if (it == lastState_.end() || !it->second) {
            DeviceEvent e;
            e.type = AudioArrivalEvent(d.identity.type);
            e.deviceId = d.identity.id;
            e.physicalId = d.identity.physicalId;
            e.deviceType = d.identity.type;
            e.connected = true;
            e.timestamp = utils::Now();
            events.push_back(e);
            lastState_[d.identity.id] = true;
        }
    }
    for (auto it = lastState_.begin(); it != lastState_.end();) {
        if (!it->second) {
            ++it;
            continue;
        }
        const bool present = std::any_of(current.begin(), current.end(),
            [&](const DeviceInfo& d) { return d.identity.id == it->first; });
        if (!present) {
            // 端点消失：查一次 Registry 拿类型（用于事件类型）
            DeviceInfo existing;
            const bool known = DeviceRegistry::instance().get(it->first, existing);
            const DeviceType type = known ? existing.identity.type : DeviceType::Speaker;
            DeviceEvent e;
            e.type = AudioRemovalEvent(type);
            e.deviceId = it->first;
            e.deviceType = type;
            e.connected = false;
            e.timestamp = utils::Now();
            events.push_back(e);
            // 仅在确已登记时切换状态，避免 get 失败时把空 id 写入注册表
            if (known) DeviceRegistry::instance().setConnected(existing.identity, false);
            it = lastState_.erase(it);
            continue;
        }
        ++it;
    }
    return events;
}

} // namespace hl
