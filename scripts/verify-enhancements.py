# -*- coding: utf-8 -*-
"""四项增强的运行时验收：IPC 协议 + 诊断/预览 + UIA 控件。

前提：以隔离档案启动新 daemon 与 UI（HL_CONFIG_DIR / HL_IPC_PIPE），
本脚本通过 HL_IPC_PIPE 直连命名管道，不触碰用户真机配置。

覆盖：
  A. settings.get 字段级查询与 settings.update 增量覆盖（含 log_max_file_size_kb）
  B. device.get_list 的 state/ignored/category/group/keyword 筛选与计数
  C. config.validate 与 config.preview 只读差异、确认后 config.import
  D. rule.diagnose 逐条件求值 + 运行状态 + 一句话诊断 + 最近日志，rule.dry_run 兼容
  E. UIA：设置页单文件上限输入框、规则页诊断按钮与弹窗、导入预览按钮

用法：python scripts/verify-enhancements.py
"""
import ctypes
import importlib.util
import json
import os
import struct
import subprocess
import sys
import time
from ctypes import wintypes

_SCRIPTS = os.path.dirname(os.path.abspath(__file__))


def _load_module(name, filename):
    spec = importlib.util.spec_from_file_location(name, os.path.join(_SCRIPTS, filename))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


# 复用已有 UIA 动作框架（文件名含连字符，不能直接 import）
_ui = _load_module("hl_uia_framework", "verify-startup-policy-ui.py")
uia, dec, check, pids_of = _ui.uia, _ui.dec, _ui.check, _ui.pids_of

PIPE = os.environ.get("HL_IPC_PIPE", "PlugOrbit.Ipc")
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-enhancements")
CONFIG_DIR = os.path.join(PROFILE, "config")

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                            wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
k32.CreateFileW.restype = wintypes.HANDLE
_seq = 0


def read_exact(h, n):
    out = b""
    while len(out) < n:
        buf = ctypes.create_string_buffer(n - len(out))
        got = wintypes.DWORD(0)
        if not k32.ReadFile(h, buf, n - len(out), ctypes.byref(got), None) or got.value == 0:
            raise RuntimeError("IPC 读取中断")
        out += buf.raw[:got.value]
    return out


def ipc(mtype, payload=None):
    global _seq
    _seq += 1
    msg_id = "enh-%d-%d" % (os.getpid(), _seq)
    h = k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == -1:
        raise SystemExit("IPC 打开失败: " + PIPE)
    try:
        body = json.dumps({"protocol_version": 1, "message_id": msg_id,
                           "type": mtype, "payload": payload or {}},
                          ensure_ascii=False).encode("utf-8")
        frame = len(body).to_bytes(4, "little") + body
        written = wintypes.DWORD(0)
        k32.WriteFile(h, ctypes.c_char_p(frame), len(frame), ctypes.byref(written), None)
        # 跳过推送帧，只认同 message_id 的响应
        for _ in range(64):
            n = struct.unpack("<I", read_exact(h, 4))[0]
            resp = json.loads(read_exact(h, n).decode("utf-8"))
            if resp.get("message_id") == msg_id:
                return resp
        raise RuntimeError("IPC 未收到匹配响应")
    finally:
        k32.CloseHandle(h)


VALUE_SCRIPT = r"""
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children,
  (New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
if ($null -eq $win) { Write-Output 'NOWINDOW'; exit 0 }
$e = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants,
  (New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $env:HL_UIA_ARG)))
if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
try { Write-Output $e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value }
catch { Write-Output 'NOVALUE' }
"""


def value_of(ctrl, pid=None):
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(pid or pids_of("PlugOrbit") or 0)
    env["HL_UIA_ARG"] = ctrl
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", VALUE_SCRIPT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=env)
    return (r.stdout or "").strip()


ASSERTIONS = 0


def expect(label, cond, detail=""):
    global ASSERTIONS
    ASSERTIONS += 1
    return check(label, cond, detail)


def main():
    ok = True
    print("=== A. settings.get 字段级查询与 settings.update 增量覆盖 ===", flush=True)
    full = ipc("settings.get").get("payload", {}).get("settings", {})
    ok &= expect("settings.get full has log_max_file_size_kb",
                 full.get("log_max_file_size_kb") == 1024, str(full.get("log_max_file_size_kb")))
    one = ipc("settings.get", {"field": "log_level"}).get("payload", {})
    ok &= expect("settings.get field=log_level returns only 1 key",
                 set(one.get("settings", {}).keys()) == {"log_level"} and one.get("field_count") == 1,
                 str(one.get("settings")))
    two = ipc("settings.get", {"fields": ["log_level", "log_max_file_size_kb"]}).get("payload", {})
    ok &= expect("settings.get fields=[...] returns only 2 keys",
                 set(two.get("settings", {}).keys()) == {"log_level", "log_max_file_size_kb"},
                 str(two.get("settings")))
    bad = ipc("settings.get", {"field": "no_such_setting"})
    ok &= expect("settings.get unknown field returns error",
                 "未知的设置字段" in bad.get("payload", {}).get("detail", ""),
                 bad.get("payload", {}).get("detail", ""))
    r = ipc("settings.update", {"settings": {"log_max_file_size_kb": 256}})
    ok &= expect("settings.update partial ok", r.get("payload", {}).get("ok") is True)
    after = ipc("settings.get").get("payload", {}).get("settings", {})
    ok &= expect("settings.update keeps other fields (log_level unchanged)",
                 after.get("log_level") == full.get("log_level") and
                 after.get("log_max_file_size_kb") == 256,
                 "log_level=%s size=%s" % (after.get("log_level"), after.get("log_max_file_size_kb")))

    print("=== B. device.get_list 筛选 ===", flush=True)
    all_dev = ipc("device.get_list").get("payload", {})
    devs = all_dev.get("devices", [])
    ok &= expect("device.get_list all returns devices", all_dev.get("matched_count") == len(devs),
                 "matched=%s total=%s" % (all_dev.get("matched_count"), all_dev.get("total_count")))
    conn = ipc("device.get_list", {"state": "connected"}).get("payload", {})
    ok &= expect("device.get_list state=connected filters correctly",
                 conn.get("matched_count") == sum(1 for d in devs if d["state"] == 1 and not d["ignored"]),
                 "matched=%s" % conn.get("matched_count"))
    ignored = ipc("device.get_list", {"state": "ignored"}).get("payload", {})
    ok &= expect("device.get_list state=ignored filters correctly",
                 ignored.get("matched_count") == sum(1 for d in devs if d["ignored"]),
                 "matched=%s" % ignored.get("matched_count"))
    kw = devs[0]["id"][:12] if devs else "__none__"
    kres = ipc("device.get_list", {"keyword": kw}).get("payload", {})
    ok &= expect("device.get_list keyword matches first device id",
                 kres.get("matched_count", 0) >= 1, "keyword=%s matched=%s" % (kw, kres.get("matched_count")))
    grp = ipc("device.get_list", {"group": "不存在的分组XYZ"}).get("payload", {})
    ok &= expect("device.get_list unknown group returns 0", grp.get("matched_count") == 0)
    cat = ipc("device.get_list", {"category": 9999}).get("payload", {})
    ok &= expect("device.get_list unknown category returns 0", cat.get("matched_count") == 0)

    print("=== C. config.validate / config.preview / config.import ===", flush=True)
    cv = ipc("config.validate").get("payload", {})
    ok &= expect("config.validate current config valid", cv.get("valid") is True, str(cv.get("errors")))
    bad_file = os.path.join(CONFIG_DIR, "bad.json")
    with open(bad_file, "w", encoding="utf-8") as f:
        f.write('{"version":99,"rules":"bad"}')
    cv_bad = ipc("config.validate", {"path": bad_file}).get("payload", {})
    ok &= expect("config.validate rejects invalid file",
                 cv_bad.get("valid") is False and len(cv_bad.get("errors", [])) > 0,
                 str(cv_bad.get("errors")))
    imp_file = os.path.join(CONFIG_DIR, "import-preview.json")
    with open(imp_file, "w", encoding="utf-8") as f:
        json.dump({
            "version": 2,
            "settings": {"log_max_file_size_kb": 512, "log_level": 1},
            "rules": [
                {"id": "enh_r1", "name": "预览规则一", "enabled": True,
                 "conditions": {"logic": "AND", "conditions": []}, "applications": []},
                {"id": "enh_r2", "name": "预览规则二", "enabled": True,
                 "conditions": {"logic": "AND", "conditions": []}, "applications": []},
            ],
            "device_meta": [{"device_id": "D1", "alias": "A1", "group": "G1"}],
        }, f, ensure_ascii=False)
    before_rules = ipc("rule.get_list").get("payload", {}).get("rules", [])
    pv = ipc("config.preview", {"path": imp_file}).get("payload", {})
    p = pv.get("preview", {})
    ok &= expect("config.preview ok", pv.get("ok") is True and pv.get("error") is None,
                 str(pv.get("error")))
    ok &= expect("config.preview counts match diff",
                 p.get("added_rules") == 2 and p.get("removed_rules") == len(before_rules) and
                 p.get("changed_rules") == 0 and p.get("changed_settings") >= 1,
                 "added=%s removed=%s changed=%s settings=%s" %
                 (p.get("added_rules"), p.get("removed_rules"), p.get("changed_rules"),
                  p.get("changed_settings")))
    ok &= expect("config.preview gives readable change lines",
                 any("预览规则一" in s for s in p.get("rule_changes", [])) and
                 len(p.get("setting_changes", [])) >= 1)
    ok &= expect("config.preview is read-only (rules unchanged)",
                 len(ipc("rule.get_list").get("payload", {}).get("rules", [])) == len(before_rules))
    pv_bad = ipc("config.preview", {"path": bad_file}).get("payload", {})
    ok &= expect("config.preview rejects invalid file",
                 pv_bad.get("ok") is False and bool(pv_bad.get("error")), str(pv_bad.get("error")))
    imp = ipc("config.import", {"path": imp_file})
    ok &= expect("config.import after preview ok", imp.get("payload", {}).get("ok") is True)
    rules_after = ipc("rule.get_list").get("payload", {}).get("rules", [])
    ok &= expect("config.import applied 2 rules", len(rules_after) == 2,
                 "count=%s" % len(rules_after))
    ok &= expect("config.validate after import still valid",
                 ipc("config.validate").get("payload", {}).get("valid") is True)
    ok &= expect("imported log_max_file_size_kb=512",
                 ipc("settings.get", {"field": "log_max_file_size_kb"}).get("payload", {})
                 .get("settings", {}).get("log_max_file_size_kb") == 512)

    print("=== D. rule.diagnose / rule.dry_run ===", flush=True)
    diag = ipc("rule.diagnose").get("payload", {})
    d_rules = diag.get("rules", [])
    ok &= expect("rule.diagnose returns all rules", len(d_rules) == 2 and diag.get("diagnose") is True)
    ok &= expect("rule.diagnose has condition evaluation",
                 all("conditions" in r and "exclusions" in r for r in d_rules))
    ok &= expect("rule.diagnose has runtime + diagnosis + recent_logs",
                 all("runtime" in r and "status_text" in r["runtime"] and
                     "diagnosis" in r and "recent_logs" in r for r in d_rules))
    one_diag = ipc("rule.diagnose", {"id": "enh_r1"}).get("payload", {}).get("rules", [])
    ok &= expect("rule.diagnose id filter returns 1 rule",
                 len(one_diag) == 1 and one_diag[0]["id"] == "enh_r1")
    dry = ipc("rule.dry_run").get("payload", {}).get("rules", [])
    ok &= expect("rule.dry_run backwards compatible (no runtime field)",
                 len(dry) == 2 and all("runtime" not in r for r in dry))

    print("=== E. 本轮缺陷回归：完整导出 / 启动策略往返 / 元数据 ===", flush=True)
    export_file = os.path.join(CONFIG_DIR, "export-roundtrip.json")
    ok &= expect("config.export writes full configuration",
                 ipc("config.export", {"path": export_file}).get("payload", {}).get("ok") is True)
    with open(export_file, "r", encoding="utf-8") as f:
        exported = json.load(f)
    ok &= expect("exported file contains rules + settings + device_meta",
                 len(exported.get("rules", [])) == 2 and "settings" in exported and
                 "device_meta" in exported, str(sorted(exported.keys())))
    pv_exp = ipc("config.preview", {"path": export_file}).get("payload", {}).get("preview", {})
    ok &= expect("export -> preview has zero diff (no rule loss on re-import)",
                 pv_exp.get("added_rules") == 0 and pv_exp.get("removed_rules") == 0 and
                 pv_exp.get("changed_rules") == 0 and pv_exp.get("changed_settings") == 0,
                 str(pv_exp))

    # 启动策略随规则条件保存，而不是设备全局属性：IPC 往返必须保留。
    policy_rule = {
        "id": "enh_policy", "name": "策略往返", "enabled": True,
        "conditions": {"logic": "AND", "conditions": [
            {"device": "D-TEST", "state": 1, "startup_policy": 1},
            {"device": "group:外部", "state": 1, "startup_policy": 2},
        ]},
        "applications": [{"id": "a1", "name": "x", "path": "C:\\Windows\\System32\\notepad.exe"}],
    }
    ok &= expect("rule.create with per-condition startup_policy ok",
                 ipc("rule.create", {"rule": policy_rule}).get("payload", {}).get("ok") is True)
    created = [r for r in ipc("rule.get_list").get("payload", {}).get("rules", [])
               if r.get("id") == "enh_policy"]
    ok &= expect("rule.get_list preserves startup_policy per condition",
                 len(created) == 1 and
                 [c.get("startup_policy") for c in created[0]["conditions"]["conditions"]] == [1, 2],
                 str(created[0]["conditions"]["conditions"]) if created else "missing")
    ok &= expect("meta roundtrip preserves alias + group",
                 ipc("device.set_meta", {"device_id": "D-TEST", "alias": "测试设备",
                                         "group": "外部"}).get("payload", {}).get("ok") is True and
                 any(m.get("device_id") == "D-TEST" and m.get("group") == "外部"
                     for m in ipc("device.get_meta").get("payload", {}).get("metas", [])))

    print("=== F. UIA 控件与诊断弹窗 ===", flush=True)
    # IPC 直接导入配置后，切走再切回设置页以触发 OnNavigatedTo -> LoadDraft() 同步最新设置
    print("  mainnav rules(2):", uia("mainnav", 2))
    time.sleep(1.0)
    print("  mainnav settings(5):", uia("mainnav", 5))
    time.sleep(1.2)
    ids = set(uia("ids").splitlines())
    ok &= expect("settings page has TxtLogMaxSize", "TxtLogMaxSize" in ids)
    val = value_of("TxtLogMaxSize")
    ok &= expect("TxtLogMaxSize value reflects imported 512", val == "512", val)
    resw_path = os.path.join(ROOT, "src", "ui", "Strings", "zh-CN", "Resources.resw")
    with open(resw_path, encoding="utf-8") as f:
        import_tip = f.read().split('name="Tip.Settings.Import"')[1].split("</data>")[0]
    ok &= expect("settings page import/restore buttons have preview tip",
                 "BtnImport" in ids and "BtnRestoreBackup" in ids and "预览" in import_tip)
    print("  mainnav rules(2):", uia("mainnav", 2))
    time.sleep(1.2)
    ids = set(uia("ids").splitlines())
    ok &= expect("rule page has BtnDiagnose", "BtnDiagnose" in ids)
    print("  invoke BtnDiagnose:", uia("invoke", "BtnDiagnose"))
    time.sleep(1.2)
    texts = [dec(l) for l in uia("windowtexts").splitlines() if l.strip()]
    ok &= expect("diagnose dialog shows title", any("规则诊断" in t for t in texts))
    ok &= expect("diagnose dialog shows condition evaluation",
                 any("当前条件求值" in t for t in texts))
    ok &= expect("diagnose dialog shows per-rule diagnosis",
                 any("条件不满足" in t or "条件满足" in t for t in texts))

    print("ASSERTIONS: %d" % ASSERTIONS, flush=True)
    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
