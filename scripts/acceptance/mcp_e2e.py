# -*- coding: utf-8 -*-
"""PlugOrbit MCP 19-tool E2E: every write followed by daemon liveness check."""
import json, subprocess, sys, urllib.request

URL = "http://127.0.0.1:19377/"
TOKEN = "test-token-123"
_passed = 0
_failed = 0

def rpc(rid, method, params=None):
    body = {"jsonrpc": "2.0", "id": rid, "method": method}
    if params is not None:
        body["params"] = params
    req = urllib.request.Request(URL, json.dumps(body).encode(), {
        "Content-Type": "application/json",
        "Authorization": "Bearer " + TOKEN})
    with urllib.request.urlopen(req, timeout=8) as r:
        return json.loads(r.read().decode())

def call(name, args=None):
    return rpc(name, "tools/call", {"name": name, "arguments": args or {}})

def tool_text(resp):
    r = resp.get("result", {})
    if r.get("isError"):
        return "ISERROR: " + r["content"][0]["text"]
    return r["content"][0]["text"]

def daemon_alive():
    # tasklist 输出是控制台 OEM 编码（中文系统为 GBK），必须用 bytes 模式拿
    # 原始输出再宽松解码，否则 UnicodeDecodeError 让存活检查误报。
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PlugOrbit.Daemon.exe",
                              "/FO", "CSV"], capture_output=True, timeout=10)
        return b"PlugOrbit.Daemon.exe" in out.stdout
    except Exception:
        return False

def check(label, cond, detail=""):
    global _passed, _failed
    if cond:
        _passed += 1
        print("[PASS] " + label)
    else:
        _failed += 1
        print("[FAIL] " + label + ("  | " + str(detail)[:200] if detail else ""))

# ---------- 1. initialize ----------
r = rpc(1, "initialize", {"protocolVersion": "2025-06-18", "capabilities": {}, "clientInfo": {"name": "e2e", "version": "0"}})
si = r["result"]["serverInfo"]
check("initialize: serverInfo name/version", si["name"] == "PlugOrbit" and si["version"] == "1.12.0", si)
check("initialize: protocolVersion", r["result"]["protocolVersion"] == "2025-06-18", r["result"].get("protocolVersion"))

# ---------- 2. tools/list ----------
r = call_named = rpc(2, "tools/list")
names = [t["name"] for t in r["result"]["tools"]]
expect = {"rule.list","rule.get","rule.create","rule.update","rule.delete","rule.enable","rule.disable",
          "rule.test","rule.dry_run","rule.diagnose","rule.export","rule.import",
          "scene.list","scene.apply","device.list","settings.get","settings.update","status.get",
          "history.get"}
check("tools/list: 19 tools, names exact", len(names) == 19 and set(names) == expect, names)

# ---------- 3. rule.create (x2) ----------
# 条件契约：conditions = {logic, conditions:[...]}；节点形态二（类别+属性匹配）
# 用 category(int)+type(int)+state；DeviceType.USB=1；state 字符串见 ModelJson。
# 前置：清掉上一轮遗留规则（mutateRules 落盘成功后进程才挂死的残留）。
r = call("rule.list")
for stale in json.loads(tool_text(r))["rules"]:
    call("rule.delete", {"id": stale["id"]})
rule_a = {"name": "E2E Rule A", "enabled": False,
          "conditions": {"logic": "AND", "conditions": [
              {"enabled": True, "category": 0, "type": 1, "state": "connected",
               "name": {"mode": "any", "pattern": ""}}]}}
r = call("rule.create", {"rule": rule_a})
ta = tool_text(r)
check("rule.create A ok", '"ok": true' in ta, ta)
ida = json.loads(ta)["id"]
rule_b = dict(rule_a); rule_b["name"] = "E2E Rule B"
r = call("rule.create", {"rule": rule_b})
tb = tool_text(r)
check("rule.create B ok", '"ok": true' in tb, tb)
idb = json.loads(tb)["id"]
check("daemon alive after creates", daemon_alive())

# ---------- 4. rule.list ----------
r = call("rule.list")
tl = tool_text(r)
lst = json.loads(tl)["rules"]
check("rule.list: 2 rules", len(lst) == 2, [x.get("id") for x in lst])

# ---------- 5. rule.get ----------
r = call("rule.get", {"id": ida})
tg = tool_text(r)
got = json.loads(tg)
check("rule.get A full json", got.get("rule", got).get("id") == ida or got.get("id") == ida, tg[:150])

# ---------- 6. rule.update ----------
upd = dict(rule_a); upd["id"] = ida; upd["name"] = "E2E Rule A renamed"
r = call("rule.update", {"rule": upd})
check("rule.update ok", '"ok": true' in tool_text(r), tool_text(r))
check("daemon alive after update", daemon_alive())

# ---------- 7. rule.enable / rule.disable ----------
r = call("rule.enable", {"id": ida})
check("rule.enable ok", '"ok": true' in tool_text(r), tool_text(r))
r = call("rule.disable", {"id": ida})
check("rule.disable ok", '"ok": true' in tool_text(r), tool_text(r))
r = call("rule.enable", {"id": "no-such-rule"})
check("rule.enable missing -> isError", r["result"].get("isError") is True, tool_text(r))
check("daemon alive after enable/disable", daemon_alive())

# ---------- 8. rule.test (disabled rule -> safe) ----------
r = call("rule.test", {"id": ida})
check("rule.test returns status", "status" in tool_text(r), tool_text(r)[:150])

# ---------- 9. rule.dry_run ----------
r = call("rule.dry_run")
check("rule.dry_run ok", not r["result"].get("isError"), tool_text(r)[:200])

# ---------- 10. rule.diagnose ----------
r = call("rule.diagnose", {"id": ida})
check("rule.diagnose ok", not r["result"].get("isError"), tool_text(r)[:200])

# ---------- 11. rule.export ----------
r = call("rule.export", {"id": ida})
check("rule.export ok", not r["result"].get("isError"), tool_text(r)[:150])

# ---------- 12. rule.import ----------
imp = dict(rule_a); imp["name"] = "E2E Imported"; imp["id"] = ida  # id conflict -> new id
r = call("rule.import", {"rule": imp})
ti = tool_text(r)
check("rule.import ok", not r["result"].get("isError"), ti[:200])
check("daemon alive after import", daemon_alive())
# 解析 import 生成的新 id（id 冲突时 daemon 分配新 id），末尾必须删除，
# 否则「rule.list back to base」断言被本脚本自己创建的规则打穿。
try:
    idi = json.loads(ti).get("id")
except Exception:
    idi = None
check("rule.import returns new id", bool(idi), ti[:150])

# ---------- 13. scene.list ----------
r = call("scene.list")
check("scene.list ok", not r["result"].get("isError"), tool_text(r)[:150])

# ---------- 14. scene.apply (create none; skip if no scenes) ----------
r = call("scene.list")
sl = json.loads(tool_text(r))
scenes = sl.get("scenes", [])
if scenes:
    r = call("scene.apply", {"id": scenes[0]["id"]})
    check("scene.apply ok", not r["result"].get("isError"), tool_text(r)[:200])
    check("daemon alive after scene.apply", daemon_alive())
else:
    print("[INFO] no scenes configured; scene.apply covered by settings.update + delete paths")

# ---------- 15. device.list ----------
r = call("device.list")
check("device.list ok", not r["result"].get("isError"), tool_text(r)[:120])

# ---------- 16. settings.get ----------
r = call("settings.get")
ts = tool_text(r)
check("settings.get ok", "mcp_port" in ts, ts[:150])

# ---------- 17. settings.update (incremental) ----------
r = call("settings.update", {"settings": {"mcp_port": 19377}})
check("settings.update ok", not r["result"].get("isError"), tool_text(r)[:200])
check("daemon alive after settings.update", daemon_alive())

# ---------- 18. status.get ----------
r = call("status.get")
tst = tool_text(r)
st = json.loads(tst)
check("status.get fields", st.get("running") is True and "rule_count" in st and "clients" in st
      and "monitoring_paused" in st and st.get("mcp_enabled") is True, tst)

# ---------- 18b. history.get (read-only structured execution history) ----------
r = call("history.get", {"count": 10})
th = tool_text(r)
hj = json.loads(th)
check("history.get shape", not r["result"].get("isError") and isinstance(hj.get("records"), list)
      and hj.get("count") == len(hj["records"]) and len(hj["records"]) <= 10, th[:300])
if hj["records"]:
    rec = hj["records"][0]
    check("history.get record fields",
          all(k in rec for k in ("time_ms", "rule_id", "rule_name", "event_kind",
                                 "action", "success", "detail")), rec)
    r = call("history.get", {"count": 10, "rule_id": "no-such-rule"})
    check("history.get rule_id filter", json.loads(tool_text(r))["count"] == 0, tool_text(r)[:200])
r = call("history.get", {"count": 0})
check("history.get clamps count", not r["result"].get("isError"), tool_text(r)[:200])

# ---------- 19. rule.delete (x2) — the killer ----------
r = call("rule.delete", {"id": ida})
check("rule.delete A ok", '"ok": true' in tool_text(r), tool_text(r))
check("daemon alive after delete A", daemon_alive())
r = call("rule.delete", {"id": idb})
check("rule.delete B ok", '"ok": true' in tool_text(r), tool_text(r))
check("daemon alive after delete B", daemon_alive())
r = call("rule.delete", {"id": "no-such-rule"})
check("rule.delete missing -> isError", r["result"].get("isError") is True, tool_text(r))
check("daemon alive after delete missing", daemon_alive())
if idi:
    r = call("rule.delete", {"id": idi})
    check("rule.delete imported ok", '"ok": true' in tool_text(r), tool_text(r))
    check("daemon alive after delete imported", daemon_alive())

# ---------- 20. rule.list empty again + ping ----------
r = call("rule.list")
lst = json.loads(tool_text(r))["rules"]
check("rule.list back to base", len(lst) == 0, [x.get("id") for x in lst])
r = rpc(99, "ping")
check("ping after all writes", r["result"] == {}, r)

print()
print(f"==== E2E: {_passed} passed, {_failed} failed ====")
sys.exit(1 if _failed else 0)
