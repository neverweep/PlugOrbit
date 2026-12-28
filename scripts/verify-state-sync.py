# -*- coding: utf-8 -*-
"""隔离 daemon 验证：事件广播 + 场景引用清理（不启动 UI，不做 UI 自动化）。

覆盖：
  1. 场景保存/删除后广播 scenes.changed；
  2. 规则删除后清理各场景 rule_ids，并广播 rules.changed + scenes.changed；
  3. 规则启用/禁用广播 rules.changed；
  4. monitor.pause / monitor.resume 广播 daemon.status_changed 且 payload.monitoring_paused 正确；
  5. 规则导入/配置导入广播（可选）。
用法：python scripts/verify-state-sync.py
"""
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "state-sync-test")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.StateSyncTest"
DAEMON = os.path.join(ROOT, "release", "PlugOrbit.Daemon.exe")

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                           ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.WriteFile.restype = wintypes.BOOL
_k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                          ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.ReadFile.restype = wintypes.BOOL
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def open_pipe():
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise RuntimeError("pipe open failed")
    return h


def write_frame(h, mtype, payload=None):
    body = json.dumps({"protocol_version": 1, "message_id": "t-%d" % int(time.time() * 1e6),
                       "type": mtype, "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wintypes.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)


def read_frame(h):
    head = ctypes.create_string_buffer(4)
    got = wintypes.DWORD(0)
    if not _k32.ReadFile(h, head, 4, ctypes.byref(got), None) or got.value < 4:
        return None
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    got2 = wintypes.DWORD(0)
    if not _k32.ReadFile(h, buf, n, ctypes.byref(got2), None) or got2.value < n:
        return None
    return json.loads(buf.raw[:n].decode("utf-8"))


def request(mtype, payload=None):
    h = open_pipe()
    try:
        mid = "t-%d" % int(time.time() * 1e6)
        body = json.dumps({"protocol_version": 1, "message_id": mid,
                           "type": mtype, "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
        frame = len(body).to_bytes(4, "little") + body
        written = wintypes.DWORD(0)
        _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
        # 广播事件可能先于响应到达（handler 内广播），跳过非本次请求的帧
        for _ in range(32):
            fr = read_frame(h)
            if fr is None:
                raise RuntimeError("no response for " + mtype)
            if fr.get("message_id") == mid:
                return fr
    finally:
        _k32.CloseHandle(h)


def drain(ev_h, timeout_s=0.35):
    """从事件连接读所有在途帧（非阻塞近似：调用方先用短时等待）。"""
    # 用 PeekNamedPipe 判断是否有数据，避免阻塞
    _k32.PeekNamedPipe.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                                   ctypes.POINTER(wintypes.DWORD), ctypes.POINTER(wintypes.DWORD),
                                   ctypes.POINTER(wintypes.DWORD)]
    _k32.PeekNamedPipe.restype = wintypes.BOOL

    events = []
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        avail = wintypes.DWORD(0)
        if not _k32.PeekNamedPipe(ev_h, None, 0, None, ctypes.byref(avail), None):
            break
        if avail.value == 0:
            time.sleep(0.02)
            continue
        fr = read_frame(ev_h)
        if fr is None:
            break
        events.append(fr)
    return events


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = [
        {"id": "sync_a", "name": "Sync A", "description": "", "enabled": True, "priority": 0,
         "conditions": {"logic": "AND", "conditions": []}, "applications": [], "services": [],
         "action_steps": []},
        {"id": "sync_b", "name": "Sync B", "description": "", "enabled": False, "priority": 0,
         "conditions": {"logic": "AND", "conditions": []}, "applications": [], "services": [],
         "action_steps": []},
    ]
    cfg["device_meta"] = []
    cfg["scenes"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    daemon = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    ok = True
    try:
        ev_h = None
        for _ in range(80):
            try:
                ev_h = open_pipe()
                break
            except RuntimeError:
                time.sleep(0.25)
        if ev_h is None:
            print("FAIL daemon pipe never came up")
            return 1
        time.sleep(1.0)

        # 1. scene.save → 期望广播 scenes.changed
        r = request("scene.save", {"scene": {"name": "场景一", "rule_ids": ["sync_a", "sync_b"]}})
        scene1 = r["payload"]["scene"]
        evs = [e["type"] for e in drain(ev_h)]
        ok &= ("scenes.changed" in evs)
        print("1 scene.save broadcasts scenes.changed:", evs, "PASS" if "scenes.changed" in evs else "FAIL")

        # 2. 再建一个含两条规则的场景，然后删除规则 sync_b → 期望两场景都清理引用
        request("scene.save", {"scene": {"name": "场景二", "rule_ids": ["sync_b"]}})
        drain(ev_h, 0.25)
        r = request("rule.delete", {"id": "sync_b"})
        assert r["payload"].get("ok") is True
        evs = [e["type"] for e in drain(ev_h)]
        scenes = request("scene.get_list")["payload"]["scenes"]
        clean = all("sync_b" not in s["rule_ids"] for s in scenes) and \
            [s["rule_ids"] for s in scenes] == [["sync_a"], []]
        ok &= clean and "rules.changed" in evs and "scenes.changed" in evs
        print("2 rule.delete cleans scene refs:", [s["rule_ids"] for s in scenes],
              "events:", evs, "PASS" if (clean and "rules.changed" in evs and "scenes.changed" in evs) else "FAIL")

        # 3. 规则启用/禁用 → 期望 rules.changed
        r = request("rule.disable", {"id": "sync_a"})
        evs = [e["type"] for e in drain(ev_h)]
        ok &= ("rules.changed" in evs)
        print("3 rule.disable broadcasts rules.changed:", evs,
              "PASS" if "rules.changed" in evs else "FAIL")

        # 4. scene.delete → 期望 scenes.changed 且场景已删
        r = request("scene.delete", {"id": scene1["id"]})
        evs = [e["type"] for e in drain(ev_h)]
        scenes = request("scene.get_list")["payload"]["scenes"]
        gone = all(s["id"] != scene1["id"] for s in scenes)
        ok &= gone and "scenes.changed" in evs
        print("4 scene.delete broadcasts scenes.changed:", evs,
              "PASS" if (gone and "scenes.changed" in evs) else "FAIL")

        # 5. monitor.pause / resume → 期望 daemon.status_changed + monitoring_paused
        r = request("monitor.pause", {})
        evs = drain(ev_h)
        pause_ev = [e for e in evs if e["type"] == "daemon.status_changed"]
        p_ok = bool(pause_ev) and pause_ev[-1]["payload"].get("monitoring_paused") is True
        ok &= p_ok
        print("5a monitor.pause broadcasts daemon.status_changed(paused=True):",
              [(e["type"], e.get("payload")) for e in evs], "PASS" if p_ok else "FAIL")
        r = request("monitor.resume", {})
        evs = drain(ev_h)
        resume_ev = [e for e in evs if e["type"] == "daemon.status_changed"]
        p_ok = bool(resume_ev) and resume_ev[-1]["payload"].get("monitoring_paused") is False
        ok &= p_ok
        print("5b monitor.resume broadcasts daemon.status_changed(paused=False):",
              [(e["type"], e.get("payload")) for e in evs], "PASS" if p_ok else "FAIL")

        # 6. scene.apply 后启用状态同步（既有行为回归）
        request("scene.save", {"scene": {"name": "场景三", "rule_ids": ["sync_a"]}})
        drain(ev_h, 0.25)
        r = request("scene.apply", {"id": scene1["id"]})  # 已被删
        ok & (r["payload"].get("ok") not in (True,))
        print("6 apply deleted scene rejected:", r.get("type"), r.get("payload"))
        _k32.CloseHandle(ev_h)
    finally:
        if daemon.poll() is None:
            subprocess.run(["taskkill", "/F", "/PID", str(daemon.pid)], capture_output=True)
        time.sleep(0.4)
        shutil.rmtree(PROFILE, ignore_errors=True)

    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
