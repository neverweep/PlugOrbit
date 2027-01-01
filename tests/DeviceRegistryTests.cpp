// DeviceRegistry 测试：setConnected 的状态切换必须保留设备快照（名称/属性/忽略标记）。
#include "TestCommon.h"
#include "DeviceRegistry.h"

using namespace hl;

namespace {

DeviceInfo MakeVolume(const std::wstring& id) {
    DeviceInfo d;
    d.identity.id = id;
    d.identity.physicalId = L"DISK\\4";
    d.identity.instanceId = L"H:";
    d.identity.friendlyName = L"Samsung USB (H:)";
    d.identity.type = DeviceType::UsbFlashDrive;
    d.identity.description = L"Logical volume";
    d.identity.vid = 0x04E8;
    d.identity.pid = 0x1234;
    d.state = DeviceState::Connected;
    d.attributes[L"media"] = L"volume";
    d.attributes[L"drive_letter"] = L"H:";
    d.attributes[L"device_number"] = L"4";
    d.attributes[L"capacity_text"] = L"64GB";
    return d;
}

} // namespace

TTEST(deviceregistry_setconnected_preserves_metadata_on_disconnect) {
    auto& reg = DeviceRegistry::instance();
    reg.clear();
    const auto v = MakeVolume(L"VOL\\H:");
    reg.upsert(v);
    reg.setIgnored(v.identity.id, true);

    const auto updated = reg.setConnected(v.identity, false);
    EXPECT(updated.state == DeviceState::Disconnected);
    EXPECT(updated.identity.friendlyName == v.identity.friendlyName);
    EXPECT(updated.identity.vid == v.identity.vid);
    EXPECT(updated.identity.pid == v.identity.pid);
    EXPECT(updated.identity.description == v.identity.description);
    EXPECT(updated.ignored == true);
    EXPECT(updated.attributes == v.attributes);

    DeviceInfo stored;
    EXPECT(reg.get(v.identity.id, stored));
    EXPECT(stored.state == DeviceState::Disconnected);
    EXPECT(stored.attributes.at(L"media") == L"volume");
    EXPECT(stored.attributes.at(L"drive_letter") == L"H:");
    reg.clear();
    return true;
}

TTEST(deviceregistry_setconnected_preserves_metadata_on_reconnect_and_fills_gaps) {
    auto& reg = DeviceRegistry::instance();
    reg.clear();
    const auto v = MakeVolume(L"VOL\\H:");
    reg.upsert(v);
    reg.setConnected(v.identity, false);

    // 移除广播只带最小身份（无 friendlyName/attributes），不得抹掉已有快照
    DeviceIdentity minimal;
    minimal.id = v.identity.id;
    minimal.type = v.identity.type;
    const auto back = reg.setConnected(minimal, true);
    EXPECT(back.state == DeviceState::Connected);
    EXPECT(back.identity.friendlyName == v.identity.friendlyName);
    EXPECT(back.attributes == v.attributes);

    // 有字段空缺时由更完整的广播身份择优补齐，不覆盖已有值
    DeviceIdentity richer = minimal;
    richer.friendlyName = L"广播名称";
    richer.serial = L"S/N-001";
    richer.interfacePath = L"\\\\?\\usb#vid_04e8#pid_1234";
    const auto filled = reg.setConnected(richer, true);
    EXPECT(filled.identity.friendlyName == v.identity.friendlyName);
    EXPECT(filled.identity.serial == L"S/N-001");
    EXPECT(filled.identity.interfacePath == richer.interfacePath);
    EXPECT(filled.attributes == v.attributes);
    reg.clear();
    return true;
}

TTEST(deviceregistry_setconnected_notifies_only_on_state_change) {
    auto& reg = DeviceRegistry::instance();
    reg.clear();
    int notifications = 0;
    reg.setOnChanged([&notifications](const DeviceInfo&) { ++notifications; });
    const auto v = MakeVolume(L"VOL\\H:");
    reg.upsert(v);                 // 新增：1 次
    EXPECT(notifications == 1);
    reg.setConnected(v.identity, true);   // 状态不变：不通知
    EXPECT(notifications == 1);
    reg.setConnected(v.identity, false);  // 断开：+1
    EXPECT(notifications == 2);
    reg.setConnected(v.identity, false);  // 仍断开：不通知
    EXPECT(notifications == 2);
    reg.setOnChanged(nullptr);
    reg.clear();
    return true;
}
