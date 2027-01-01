// EventDispatcher 测试：卷事件的真实状态必须按卷实体判定，而非按物理盘判定。
#include "TestCommon.h"
#include "EventDispatcher.h"
#include "Debouncer.h"
#include "DeviceRegistry.h"
#include "ConfigManager.h"
#include <windows.h>
#include <atomic>
#include <mutex>
#include <vector>

using namespace hl;

namespace {

template <typename Pred>
bool waitFor(Pred&& pred, int timeoutMs = 3000) {
    for (int waited = 0; waited < timeoutMs; waited += 25) {
        if (pred()) return true;
        ::Sleep(25);
    }
    return pred();
}

struct DeviceSetup {
    DeviceInfo disk;
    DeviceInfo volume;
};

DeviceSetup SetupDiskWithUnmountedVolume(const std::wstring& tag) {
    DeviceSetup s;
    s.disk.identity.id = L"DISK\\" + tag;
    s.disk.identity.physicalId = s.disk.identity.id;
    s.disk.identity.type = DeviceType::UsbFlashDrive;
    s.disk.identity.friendlyName = L"Test USB disk";
    s.disk.state = DeviceState::Connected;
    s.disk.attributes[L"media"] = L"physical";

    s.volume.identity.id = L"VOL\\" + tag;
    s.volume.identity.physicalId = s.disk.identity.id;
    s.volume.identity.instanceId = L"H:";
    s.volume.identity.type = DeviceType::UsbFlashDrive;   // 卷与物理盘同二级分类
    s.volume.identity.friendlyName = L"Test USB volume";
    s.volume.state = DeviceState::Disconnected;           // 卷已卸载，盘仍在线
    s.volume.attributes[L"media"] = L"volume";
    s.volume.attributes[L"drive_letter"] = L"H:";

    DeviceRegistry::instance().upsert(s.disk);
    DeviceRegistry::instance().upsert(s.volume);
    return s;
}

} // namespace

TTEST(eventdispatcher_volume_unmounted_uses_volume_state_not_physical_disk) {
    Debouncer::instance().start();
    const auto setup = SetupDiskWithUnmountedVolume(L"91");

    std::mutex mu;
    std::vector<DeviceEvent> got;
    auto& disp = EventDispatcher::instance();
    disp.setPaused(false);
    disp.setHandler([&](const DeviceEvent& e) {
        std::lock_guard<std::mutex> lk(mu);
        got.push_back(e);
    });

    DeviceEvent e;
    e.type = EventType::VolumeUnmounted;
    e.deviceId = setup.volume.identity.id;
    e.physicalId = setup.disk.identity.id;   // 关键：物理盘 Connected
    e.deviceType = setup.volume.identity.type;
    e.connected = false;
    disp.dispatch(e);

    EXPECT(waitFor([&] { std::lock_guard<std::mutex> lk(mu); return !got.empty(); }));
    {
        std::lock_guard<std::mutex> lk(mu);
        EXPECT(got.size() == 1);
        EXPECT(got[0].type == EventType::VolumeUnmounted);
        EXPECT(got[0].connected == false);
        EXPECT(got[0].deviceId == setup.volume.identity.id);
    }
    disp.setHandler(nullptr);
    DeviceRegistry::instance().clear();
    return true;
}

TTEST(eventdispatcher_volume_mounted_keeps_volume_event_shape) {
    Debouncer::instance().start();
    const auto setup = SetupDiskWithUnmountedVolume(L"92");
    // 卷上线、物理盘在线：事件形态与状态都必须保持 VolumeMounted / true
    DeviceRegistry::instance().setConnected(setup.volume.identity, true);

    std::mutex mu;
    std::vector<DeviceEvent> got;
    auto& disp = EventDispatcher::instance();
    disp.setPaused(false);
    disp.setHandler([&](const DeviceEvent& e) {
        std::lock_guard<std::mutex> lk(mu);
        got.push_back(e);
    });

    DeviceEvent e;
    e.type = EventType::VolumeMounted;
    e.deviceId = setup.volume.identity.id;
    e.physicalId = setup.disk.identity.id;
    e.deviceType = setup.volume.identity.type;
    e.connected = true;
    disp.dispatch(e);

    EXPECT(waitFor([&] { std::lock_guard<std::mutex> lk(mu); return !got.empty(); }));
    {
        std::lock_guard<std::mutex> lk(mu);
        EXPECT(got.size() == 1);
        EXPECT(got[0].type == EventType::VolumeMounted);
        EXPECT(got[0].connected == true);
    }
    disp.setHandler(nullptr);
    DeviceRegistry::instance().clear();
    Debouncer::instance().stop();
    return true;
}
