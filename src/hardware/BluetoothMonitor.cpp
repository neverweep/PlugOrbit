#include "BluetoothMonitor.h"
#include "Utils.h"
#include "DeviceRegistry.h"
#include "Logger.h"
#include <bthdef.h>
#include <bluetoothapis.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <future>
#include <thread>

// C++/WinRT 投影（cppwinrt.exe 生成）面向 MSVC 的 ABI/编译器行为；MinGW/Clang 构建下
// 运行期会崩溃（实测 daemon 启动即 0xc0000005，winrt 大栈帧激活路径）。
// MinGW 构建退化为只用经典蓝牙 API（BluetoothGetDeviceInfo），MSVC 正式构建保留 WinRT 权威探测。
#if !defined(__MINGW32__) && !defined(__MINGW64__)
#define HL_BLUETOOTH_WINRT 1
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Devices.Bluetooth.h>
#else
#define HL_BLUETOOTH_WINRT 0
#endif

// 蓝牙设备接口 GUID: {2BD67D8B-8BEB-48D5-87E0-6CDA3428040A} (Bluetooth LE)
// 经典设备通过 DEV_BROADCAST_DEVICEINTERFACE 的 BLUETOOTH 类处理。
static const GUID BT_DEVICE_INTERFACE_GUID =
    {0x2BD67D8B, 0x8BEB, 0x48D5, {0x87, 0xE0, 0x6C, 0xDA, 0x34, 0x28, 0x40, 0x0A}};

// WinRT 权威连接状态探测：Windows 设置界面的蓝牙「已连接」显示的就是这份数据。
// 为什么需要它（两个旧信号都已被真机证伪）：
//  1. BluetoothGetDeviceInfo 对 LE-only 配对返回 E_INVALIDARG，查不了；
//  2. BTHLE devnode 的「存在性」在断开后仍然为真（Windows 保留节点），不能用。
// BR/EDR 与 LE 两条探测都做——真机实测 LE 设备（蓝牙鼠标）的状态只在
// BluetoothLEDevice 上体现，BluetoothDevice 对其返回 null。
// 在独立 MTA 线程执行（消息循环线程可能是 STA，阻塞 .get() 有死锁风险），
// 2 秒超时，超时按未连接处理。
//
// CPU/内存优化（v1.8.2.1）：探测线程改为常驻单例 + 任务队列。
// 原实现每次探测都新建线程 + init_apartment/uninit_apartment 成对执行
// （蓝牙设备每 15 秒一轮，每设备一次），WinRT 初始化是重操作且线程
// 创建本身有内核开销；常驻线程把初始化摊销为一次，空闲时阻塞等待不占 CPU。
#if HL_BLUETOOTH_WINRT
#include <condition_variable>
#include <deque>
#include <memory>

namespace {

struct WinrtProbeQueue {
    // 常驻 MTA 线程：init_apartment 只做一次
    WinrtProbeQueue() {
        std::thread([this] { run(); }).detach();
    }

    // 同步探测：提交任务并等待结果（2 秒超时，超时按未连接处理）。
    // 返回值语义与旧实现一致：true=已连接。
    bool probe(uint64_t addr) {
        // promise 必须堆上托管（shared_ptr）而非栈对象：
        // 调用方 2 秒超时返回后栈帧即销毁，若把栈上 promise 的指针入队，
        // 探测线程完成后的 set_value 会写已释放的栈内存（use-after-free，
        // 实测表现为 daemon 随机 0xc0000005 崩溃、与界面操作无关）。
        auto prom = std::make_shared<std::promise<bool>>();
        auto fut = prom->get_future();
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (!running_) return false;   // 线程已退出（析构后误用防御）
            pending_.push_back({addr, std::move(prom)});
        }
        cv_.notify_one();
        // 等待结果；探测线程挂死时按未连接放行（与旧超时语义一致）
        if (fut.wait_for(std::chrono::seconds(2)) != std::future_status::ready)
            return false;
        return fut.get();
    }

private:
    struct Task {
        uint64_t addr;
        // shared_ptr 托管 promise 生命周期：调用方超时提前返回后，
        // 探测线程 set_value 时对象仍然有效（堆上，无人持有即释放）
        std::shared_ptr<std::promise<bool>> prom;
    };

    void run() {
        bool apartmentReady = false;
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            apartmentReady = true;
        } catch (...) { /* WinRT 不可用时退化为「未连接」，绝不终止进程 */ }
        for (;;) {
            Task t;
            {
                std::unique_lock<std::mutex> lk(mu_);
                cv_.wait(lk, [this] { return !pending_.empty() || !running_; });
                if (!running_ && pending_.empty()) break;
                t = pending_.front();
                pending_.pop_front();
            }
            bool connected = false;
            if (apartmentReady) {
                try {
                    using namespace winrt::Windows::Devices::Bluetooth;
                    auto dev = BluetoothDevice::FromBluetoothAddressAsync(t.addr).get();
                    bool classic = dev != nullptr && dev.ConnectionStatus() ==
                                       BluetoothConnectionStatus::Connected;
                    auto le = BluetoothLEDevice::FromBluetoothAddressAsync(t.addr).get();
                    bool leOk = le != nullptr && le.ConnectionStatus() ==
                                    BluetoothConnectionStatus::Connected;
                    connected = classic || leOk;
                } catch (...) { connected = false; }
            }
            t.prom->set_value(connected);
        }
        if (apartmentReady) winrt::uninit_apartment();
    }

    std::mutex mu_;
    std::condition_variable cv_;
    std::deque<Task> pending_;
    bool running_ = true;
};

// 单例队列：首次使用时创建常驻线程，进程退出随进程销毁（daemon 常驻无析构时机）
WinrtProbeQueue& probeQueue() {
    static WinrtProbeQueue q;
    return q;
}

} // namespace

static bool winrtDeviceConnected(uint64_t addr) {
    return probeQueue().probe(addr);
}
#else
static bool winrtDeviceConnected(uint64_t) { return false; }
#endif

namespace hl {

namespace {
// BTHPORT\Parameters\Devices 是「配对记录缓存表」：在 Windows 设置里删除设备后，
// Enum 下的设备节点会被同步删除，但这张缓存表经常残留（实测本机 B.O.W /
// REDMI Turbo 4 均为残留）。Windows 自身判断「已配对」看的是 Enum 设备节点：
//   LE 配对  → Enum\BTHLE\DEV_<MAC>
//   经典配对 → Enum\BTHENUM\DEV_<MAC>（子键可能带后缀，按前缀匹配）
// 据此过滤缓存残留，否则设备列表会出现已删除的幽灵设备。
bool regKeyExists(const std::wstring& subkey) {
    HKEY h = nullptr;
    LSTATUS st = RegOpenKeyExW(HKEY_LOCAL_MACHINE, subkey.c_str(), 0, KEY_READ, &h);
    if (st == ERROR_SUCCESS) {
        RegCloseKey(h);
        return true;
    }
    return false;
}

bool hasLiveDevnode(const std::wstring& mac) {
    const std::wstring kEnumRoot = L"SYSTEM\\CurrentControlSet\\Enum\\";
    if (regKeyExists(kEnumRoot + L"BTHLE\\DEV_" + mac)) return true;
    HKEY hBthEnum = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, (kEnumRoot + L"BTHENUM").c_str(),
                      0, KEY_READ, &hBthEnum) != ERROR_SUCCESS) {
        return false;
    }
    bool found = false;
    DWORD subCount = 0;
    RegQueryInfoKeyW(hBthEnum, nullptr, nullptr, nullptr, &subCount, nullptr,
                     nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    const std::wstring prefix = utils::ToLower(L"DEV_" + mac);
    wchar_t subName[256];
    for (DWORD i = 0; i < subCount && !found; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(hBthEnum, i, subName, &len, nullptr, nullptr, nullptr,
                          nullptr) != ERROR_SUCCESS) {
            continue;
        }
        std::wstring lower = utils::ToLower(subName);
        if (lower.compare(0, prefix.size(), prefix) == 0) found = true;
    }
    RegCloseKey(hBthEnum);
    return found;
}
} // namespace

HDEVNOTIFY BluetoothMonitor::registerNotification(HWND hwnd) {
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size = sizeof(filter);
    filter.dbcc_devicetype = DBT_DEVTYP_DEVICEINTERFACE;
    filter.dbcc_classguid = BT_DEVICE_INTERFACE_GUID;
    return RegisterDeviceNotificationW(hwnd, &filter, DEVICE_NOTIFY_WINDOW_HANDLE);
}

void BluetoothMonitor::unregisterNotification(HDEVNOTIFY h) {
    if (h) UnregisterDeviceNotification(h);
}

bool BluetoothMonitor::processBroadcast(DWORD eventType, DEV_BROADCAST_HDR* hdr, DeviceEvent& out) {
    if (!hdr || hdr->dbch_devicetype != DBT_DEVTYP_DEVICEINTERFACE) return false;
    // 蓝牙连接/断开通知的 classguid 可能为蓝牙设备类或其子类，
    // 这里对路径中包含 bt/bth/ble 关键字或匹配 GUID 的接口处理。
    auto* iface = reinterpret_cast<DEV_BROADCAST_DEVICEINTERFACE_W*>(hdr);
    std::wstring path = iface->dbcc_name;
    std::wstring lower = utils::ToLower(path);
    bool isBt = (iface->dbcc_classguid == BT_DEVICE_INTERFACE_GUID) ||
                lower.find(L"bth") != std::wstring::npos ||
                lower.find(L"bluetooth") != std::wstring::npos ||
                lower.find(L"ble\\") != std::wstring::npos;
    if (!isBt || path.empty()) return false;

    bool arrival = (eventType == DBT_DEVICEARRIVAL);
    bool remove = (eventType == DBT_DEVICEREMOVECOMPLETE);
    if (!arrival && !remove) return false;

    DeviceInfo info = describe(path, arrival);
    if (info.identity.id.empty()) return false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        lastState_[info.identity.id] = arrival;
    }
    DeviceRegistry::instance().setConnected(info.identity, arrival);

    out.type = arrival ? EventType::BluetoothConnected : EventType::BluetoothDisconnected;
    out.deviceId = info.identity.id;
    out.physicalId = info.identity.physicalId;
    out.deviceType = DeviceType::Bluetooth;
    out.connected = arrival;
    out.timestamp = utils::Now();
    return true;
}

DeviceInfo BluetoothMonitor::describe(const std::wstring& interfacePath, bool connected) {
    DeviceInfo info;
    info.identity.type = DeviceType::Bluetooth;
    info.identity.interfacePath = interfacePath;
    info.identity.instanceId = interfacePath;
    // 规范 ID 必须与 enumeratePaired/verifyConnectionStates 一致（BT\<MAC>）：
    // 否则广播路径写入 lastState_/DeviceRegistry 的键是 BT\<接口路径>，
    // 周期校验路径用 BT\<MAC>，两边互不相认 —— 设备列表出现重复条目，
    // 且广播事件后的下一次校验会误报一次同方向的连接/断开事件（重复触发规则）。
    info.identity.id = L"BT\\" + interfacePath;   // 无 MAC 时保留接口路径兜底
    info.identity.physicalId = interfacePath;
    info.state = connected ? DeviceState::Connected : DeviceState::Disconnected;
    info.lastSeen = utils::Now();

    // 从路径中提取蓝牙地址（格式通常是 ...#<MAC>#...）
    std::wstring s = interfacePath;
    std::replace(s.begin(), s.end(), L'#', L'\\');
    auto parts = utils::ToLower(s);
    (void)parts;
    // 尝试提取 12 位十六进制地址
    for (size_t i = 0; i + 12 <= s.size(); ++i) {
        bool hex = true;
        for (int k = 0; k < 12; ++k) {
            wchar_t c = s[i + k];
            if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'))) {
                hex = false; break;
            }
        }
        if (hex) {
            std::wstring addr = s.substr(i, 12);
            info.identity.serial = addr;
            info.identity.physicalId = L"BT\\" + addr;
            // 统一设备键：广播与周期校验共用 BT\<MAC>，保证 lastState_ 与
            // DeviceRegistry 中都是同一条实体，不产生重复连接/断开事件。
            info.identity.id = L"BT\\" + addr;
            break;
        }
    }

    // 通过注册表查已配对设备名称
    HKEY hKey = nullptr;
    const wchar_t* key = L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        DWORD subCount = 0;
        RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, &subCount, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
        wchar_t subName[256];
        for (DWORD i = 0; i < subCount; ++i) {
            DWORD len = 256;
            if (RegEnumKeyExW(hKey, i, subName, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) continue;
            HKEY hDev = nullptr;
            if (RegOpenKeyExW(hKey, subName, 0, KEY_READ, &hDev) == ERROR_SUCCESS) {
                // Name 值可能是 REG_BINARY 存的 UTF-8 字节，按类型正确解码。
                std::wstring name = utils::ReadRegistryName(hDev, L"Name");
                std::wstring mac = subName;
                if (!name.empty() && !info.identity.serial.empty() &&
                    utils::ToLower(mac).find(utils::ToLower(info.identity.serial)) != std::wstring::npos) {
                    info.identity.friendlyName = name;
                }
                RegCloseKey(hDev);
            }
        }
        RegCloseKey(hKey);
    }
    if (info.identity.friendlyName.empty()) {
        info.identity.friendlyName = info.identity.serial.empty()
            ? L"Bluetooth device" : L"Bluetooth device " + info.identity.serial;
    }
    return info;
}

std::vector<DeviceInfo> BluetoothMonitor::enumeratePaired() {
    std::vector<DeviceInfo> out;
    HKEY hKey = nullptr;
    const wchar_t* key = L"SYSTEM\\CurrentControlSet\\Services\\BTHPORT\\Parameters\\Devices";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, key, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return out;
    DWORD subCount = 0;
    RegQueryInfoKeyW(hKey, nullptr, nullptr, nullptr, &subCount, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    wchar_t subName[256];
    for (DWORD i = 0; i < subCount; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(hKey, i, subName, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) continue;
        std::wstring mac = subName; // 形如 001A7DDA7111
        // 无存活 Enum 设备节点 = 已在系统里删除的缓存残留，跳过。
        if (!hasLiveDevnode(mac)) continue;
        HKEY hDev = nullptr;
        std::wstring name;
        if (RegOpenKeyExW(hKey, subName, 0, KEY_READ, &hDev) == ERROR_SUCCESS) {
            name = utils::ReadRegistryName(hDev, L"Name"); // 按 REG_BINARY/REG_SZ 正确解码
            RegCloseKey(hDev);
        }
        DeviceInfo info;
        info.identity.type = DeviceType::Bluetooth;
        info.identity.serial = mac;
        info.identity.physicalId = L"BT\\" + mac;
        info.identity.id = L"BT\\" + mac;
        info.identity.friendlyName = name.empty() ? (L"Bluetooth device " + mac) : name;
        info.state = DeviceState::Disconnected; // 配对不等于连接
        info.lastSeen = utils::Now();
        out.push_back(info);
    }
    RegCloseKey(hKey);
    return out;
}

std::vector<DeviceEvent> BluetoothMonitor::verifyConnectionStates() {
    // 低频校验：使用 BluetoothGetDeviceInfo 查询已配对设备的连接状态。
    // 该函数开销低，仅对已知设备调用，不做全量高频扫描。
    //
    // 首轮只建立连接状态基线（与网络首轮只建基线保持一致）：
    // 启动前就已连接的设备不当作「新连接」发事件。否则开机自启时会凭
    // 一条虚假的 BluetoothConnected 事件触发规则，而 USB/存储/网络的
    // 启动前存在设备走的是「快照 + 启动补触发」策略，行为不一致。
    std::vector<DeviceEvent> changes;
    bool firstRound = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        firstRound = !initialized_;
    }
    auto paired = enumeratePaired();
    for (auto& dev : paired) {
        BLUETOOTH_DEVICE_INFO bthInfo{};
        bthInfo.dwSize = sizeof(bthInfo);
        // 解析 MAC 字符串为 48-bit 地址。注册表键名（BTHPORT\Parameters\Devices
        // 子键）本身就是 BLUETOOTH_ADDRESS.ullLong 的十六进制表示（高位在前），
        // 直接按位解析即可；再做字节反转反而会把地址改错，API 静默返回失败。
        const std::wstring& mac = dev.identity.serial;
        if (mac.size() == 12) {
            ULONGLONG addr = 0;
            for (wchar_t c : mac) {
                addr <<= 4;
                if (c >= L'0' && c <= L'9') addr |= (c - L'0');
                else if (c >= L'a' && c <= L'f') addr |= (c - L'a' + 10);
                else if (c >= L'A' && c <= L'F') addr |= (c - L'A' + 10);
            }
            bthInfo.Address.ullLong = addr;
            DWORD err = BluetoothGetDeviceInfo(nullptr, &bthInfo);
            bool connected;
            if (err == ERROR_SUCCESS && bthInfo.fConnected != FALSE) {
                // 经典蓝牙（BR/EDR）连接：fConnected 是可靠信号
                connected = true;
            } else {
                // 经典 API 不可用（LE-only 配对返回 E_INVALIDARG）或报未连接，
                // 交给 WinRT 权威探测（与 Windows 设置界面同一数据源）。
                connected = winrtDeviceConnected(addr);
            }
            bool wasConnected = false;
            bool seenBefore = false;
            {
                std::lock_guard<std::mutex> lk(mu_);
                auto it = lastState_.find(dev.identity.id);
                if (it != lastState_.end()) {
                    wasConnected = it->second;
                    seenBefore = true;
                }
                lastState_[dev.identity.id] = connected;
            }
            // 状态同步始终执行（设备列表要显示真实连接状态），首轮只建基线不发事件。
            if (!seenBefore || connected != wasConnected) {
                DeviceRegistry::instance().setConnected(dev.identity, connected);
            }
            if (!firstRound && connected != wasConnected) {
                DeviceEvent e;
                e.type = connected ? EventType::BluetoothConnected : EventType::BluetoothDisconnected;
                e.deviceId = dev.identity.id;
                e.physicalId = dev.identity.physicalId;
                e.deviceType = DeviceType::Bluetooth;
                e.connected = connected;
                e.timestamp = utils::Now();
                changes.push_back(e);
            }
        }
    }
    {
        std::lock_guard<std::mutex> lk(mu_);
        initialized_ = true;
    }
    return changes;
}

} // namespace hl
