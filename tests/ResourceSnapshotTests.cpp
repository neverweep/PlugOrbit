// ResourceSnapshot（R5 第一步：最小资源快照 / 所有权模型）单测。
#include "TestCommon.h"
#include "ResourceSnapshot.h"

using namespace hl;

TTEST(snapshot_record_before_and_restore) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"audio.default.render", L"rule_a", L"OLD_DEV");
    s.recordApplied(L"audio.default.render", L"rule_a", L"NEW_DEV");
    EXPECT(s.ownedBy(L"audio.default.render", L"rule_a"));
    EXPECT(!s.ownedBy(L"audio.default.render", L"rule_b"));
    EXPECT(s.ownerOf(L"audio.default.render") == L"rule_a");
    // 当前仍是我们设的值 -> 恢复到原值
    EXPECT(s.restoreValue(L"audio.default.render", L"rule_a", L"NEW_DEV") == L"OLD_DEV");
    // 恢复后所有权释放（同一快照只恢复一次）
    EXPECT(!s.ownedBy(L"audio.default.render", L"rule_a"));
    EXPECT(s.restoreValue(L"audio.default.render", L"rule_a", L"NEW_DEV").empty());
    return true;
}

TTEST(snapshot_user_manual_change_not_overwritten) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"audio.volume.render:ep1", L"rule_a", L"30");
    s.recordApplied(L"audio.volume.render:ep1", L"rule_a", L"80");
    // 用户手动改成 50（!= applied 80）-> 不恢复，放弃所有权
    EXPECT(s.restoreValue(L"audio.volume.render:ep1", L"rule_a", L"50").empty());
    EXPECT(!s.ownedBy(L"audio.volume.render:ep1", L"rule_a"));
    return true;
}

TTEST(snapshot_owner_takeover) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"audio.default.render", L"rule_a", L"DEV0");
    s.recordApplied(L"audio.default.render", L"rule_a", L"DEV1");
    // rule_b 接管同一资源：记录它的 before（当前 DEV1）
    s.recordBefore(L"audio.default.render", L"rule_b", L"DEV1");
    s.recordApplied(L"audio.default.render", L"rule_b", L"DEV2");
    EXPECT(s.ownerOf(L"audio.default.render") == L"rule_b");
    EXPECT(!s.ownedBy(L"audio.default.render", L"rule_a"));
    // rule_a 的恢复请求被拒绝（不是拥有者）
    EXPECT(s.restoreValue(L"audio.default.render", L"rule_a", L"DEV2").empty());
    // rule_b 可恢复到自己接管前的 DEV1
    EXPECT(s.restoreValue(L"audio.default.render", L"rule_b", L"DEV2") == L"DEV1");
    return true;
}

TTEST(snapshot_same_rule_keeps_first_before) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"audio.default.render", L"rule_a", L"ORIG");
    s.recordApplied(L"audio.default.render", L"rule_a", L"V1");
    // 同一规则再次执行：before 不能被覆盖为 V1（首次进入前的原值才是恢复目标）
    s.recordBefore(L"audio.default.render", L"rule_a", L"V1");
    s.recordApplied(L"audio.default.render", L"rule_a", L"V2");
    EXPECT(s.restoreValue(L"audio.default.render", L"rule_a", L"V2") == L"ORIG");
    return true;
}

TTEST(snapshot_release_for_rule) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"r1", L"rule_a", L"A");
    s.recordApplied(L"r1", L"rule_a", L"A2");
    s.recordBefore(L"r2", L"rule_a", L"B");
    s.recordApplied(L"r2", L"rule_a", L"B2");
    s.recordBefore(L"r3", L"rule_b", L"C");
    s.recordApplied(L"r3", L"rule_b", L"C2");
    s.releaseAllForRule(L"rule_a");
    EXPECT(s.snapshotCount() == 1);
    EXPECT(s.ownerOf(L"r3") == L"rule_b");
    // release 单个资源
    s.release(L"r3", L"rule_b");
    EXPECT(s.snapshotCount() == 0);
    return true;
}

TTEST(snapshot_restore_without_ownership_is_empty) {
    ResourceSnapshot& s = ResourceSnapshot::instance();
    s.clear();
    s.recordBefore(L"k", L"rule_a", L"OLD");
    // 非拥有者请求恢复 -> 空
    EXPECT(s.restoreValue(L"k", L"rule_other", L"X").empty());
    // 未记录的 key -> 空
    EXPECT(s.restoreValue(L"nonexistent", L"rule_a", L"X").empty());
    return true;
}

void registerResourceSnapshotTests() {}
