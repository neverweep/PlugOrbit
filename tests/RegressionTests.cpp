// 回归测试：覆盖优化/修复过程中发现的关键缺陷
#include "TestCommon.h"
#include "Debouncer.h"
#include "RuleEngine.h"
#include "RuleStateMachine.h"
#include "PnpMonitor.h"
#include <chrono>
#include <thread>
#include <atomic>

using namespace hl;

void registerRegressionTests();

// ---------------------------------------------------------------- 防抖调度器

TTEST(reg_debouncer_fires_task) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    d.schedule(20, [&] { ++count; });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    bool ok = (count.load() == 1);
    d.stop();
    return ok;
}

TTEST(reg_debouncer_cancel_prevents_execution) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    auto token = d.schedule(60, [&] { ++count; });
    d.cancel(token);
    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    bool ok = (count.load() == 0);
    d.stop();
    return ok;
}

// 关键回归：退出时存在未到期任务，stop() 必须及时返回（原实现 100% CPU 空转 + join 卡死）。
TTEST(reg_debouncer_stop_with_pending_tasks) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    for (int i = 0; i < 8; ++i)
        d.schedule(5000 + i * 100, [&] { ++count; }); // 远未来任务

    auto t0 = std::chrono::steady_clock::now();
    d.stop();                                          // 必须立即返回
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    return elapsed < 1000 && count.load() == 0;
}

TTEST(reg_debouncer_negative_delay_clamped) {
    Debouncer& d = Debouncer::instance();
    d.start();
    std::atomic<int> count{0};
    d.schedule(-100, [&] { ++count; });
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    bool ok = (count.load() == 1);
    d.stop();
    return ok;
}

// ---------------------------------------------------------------- 状态机

TTEST(reg_sm_no_stale_token_execution) {
    // 延迟 token 被清空后，过期 token 不得触发执行
    RuleStateMachine sm(L"test");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    sm.setDelayToken(42);
    sm.setDelayToken(0); // 条件失效：清空 token
    EXPECT(!sm.beginExecute(42));
    return true;
}

TTEST(reg_sm_no_repeated_execution) {
    // 已进入 Delaying 后不得再次 tryBeginExecution
    RuleStateMachine sm(L"test");
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    EXPECT(!sm.tryBeginExecution());
    return true;
}

// ---------------------------------------------------------------- 执行策略

TTEST(reg_trigger_delay_ignores_disabled_app) {
    // 禁用的程序条目不会启动，其 startupDelayMs 不得拖慢整条规则的触发延迟。
    RuleConfig r;
    r.execution.triggerDelayMs = 100;
    ApplicationConfig active;
    active.enabled = true;
    active.startupDelayMs = 300;
    ApplicationConfig inactive;
    inactive.enabled = false;
    inactive.startupDelayMs = 5000;
    r.startChain.items.clear(); r.addApplication(active); r.addApplication(inactive);
    EXPECT(ComputeTriggerDelayMs(r) == 300);

    inactive.enabled = true;
    r.startChain.items[1].app = inactive;
    EXPECT(ComputeTriggerDelayMs(r) == 5000);

    r.execution.triggerDelayMs = 9000;
    EXPECT(ComputeTriggerDelayMs(r) == 9000);
    return true;
}

// ---------------------------------------------------------------- 投屏设备过滤

TTEST(reg_cast_device_filter_recognizes_network_discovery_ids) {
    // DLNA/UPnP/WSD/Miracast 网络发现软件设备必须被识别为可过滤对象
    // （实测今天网卡抖动时它们成批刷 DEV-IN/DEV-OUT 事件）。
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"SWD\\DAFUPnPProvider\\5&123&0&DLNA媒体中心"));
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"SWD\\DAFWSDProvider\\..."));
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"SWD\\MSMIR\\5&abc&0&tv"));
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"SWD\\MIRADIS\\7&def&0"));
    // 大小写不敏感：真实上报路径大小写不保证
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"swd\\dafupnpprovider\\..."));
    EXPECT(hl::IsNetworkDiscoveryDeviceId(L"SWD\\msmir\\..."));
    return true;
}

TTEST(reg_cast_device_filter_does_not_touch_real_devices) {
    // 正常实体设备与本机软件设备不得误伤：
    // USB 存储的接口路径、显示器的 instance、本机音频端点（SWD\MMDEVAPI）、
    // 蓝牙 LE 设备节点都必须放行，否则设备列表会缺正常硬件。
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"\\\\?\\USB#VID_AAAA&PID_BBBB#...#{...}"));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"USB\\VID_1111&PID_2222&MI_00\\7&1AAA2B3C&0&0000"));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"DISPLAY\\AAA0001\\5&0abc1234&0&UID1000"));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"SWD\\MMDEVAPI\\{0.0.0.00000000}.{guid}"));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"BTHLE\\DEV_000000000001\\9&CC33D44&0"));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"PCI\\VEN_1234&DEV_5678\\..."));
    // 空串与纯前缀不算命中
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L""));
    EXPECT(!hl::IsNetworkDiscoveryDeviceId(L"SWD\\PRINTENUM\\..."));
    return true;
}

void registerRegressionTests() {}

// ---------------------------------------------------------------- rearm（v6）

// 状态机 beginRearm：仅 Active 可受控回退到 Waiting，之后可再次进入执行流程。
TTEST(reg_sm_begin_rearm_from_active_only) {
    RuleStateMachine sm(L"test");
    // 未执行时不是 Active：beginRearm 必须拒绝
    EXPECT(!sm.beginRearm());
    // 走完整流程到 Active
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    sm.setDelayToken(1);
    EXPECT(sm.beginExecute(1));
    EXPECT(!sm.beginRearm());          // Executing 态也不允许
    sm.markActive();
    EXPECT(sm.status() == RuleStatus::Active);
    // Active -> Waiting 的受控回退
    EXPECT(sm.beginRearm());
    EXPECT(sm.status() == RuleStatus::Waiting);
    // 回退后可重新走完整流程（rearm 周期触发的前提）
    EXPECT(sm.tryBeginExecution());
    EXPECT(sm.beginDelay());
    sm.setDelayToken(1);
    EXPECT(sm.beginExecute(1));
    sm.markActive();
    EXPECT(sm.status() == RuleStatus::Active);
    // 再次 rearm 依然可用（周期可持续）
    EXPECT(sm.beginRearm());
    EXPECT(sm.status() == RuleStatus::Waiting);
    return true;
}
