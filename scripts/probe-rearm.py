# -*- coding: utf-8 -*-
"""实机探针：条件持续满足期间周期重执行（rearmIntervalMs，审计 1.13 #79）。

场景：一条规则条件 = 唯一名常驻进程运行中（启动初轮即满足），
execution.rearm_interval_ms = 2000（每 2 秒重新执行一次）。
断言：等待 ~7 秒后，history.get 中该规则 rule.triggered 条数 >= 3
      （首次触发 + rearm 周期触发），而非只有 1 条。
隔离：artifacts/probe-rearm + HL_CONFIG_DIR + HL_IPC_PIPE。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-rearm")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.RearmProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                           ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                          ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def ipc(mtype, payload=None):
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise SystemExit("IPC 打开失败: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "rm-%d" % int(time.time() * 1000),
                       "type": mtype, "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wintypes.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
    head = ctypes.create_string_buffer(4)
    got = wintypes.DWORD(0)
    _k32.ReadFile(h, head, 4, ctypes.byref(got), None)
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    got2 = wintypes.DWORD(0)
    _k32.ReadFile(h, buf, n, ctypes.byref(got2), None)
    _k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


def wait_pipe(timeout_s=15):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
        if h and h != wintypes.HANDLE(-1).value:
            _k32.CloseHandle(h)
            return True
        time.sleep(0.3)
    return False


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)

    target_name = "rearm_target_%d.exe" % os.getpid()
    target_path = os.path.join(PROFILE, target_name)
    src_ping = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "PING.EXE")
    shutil.copyfile(src_ping, target_path)
    target_proc = subprocess.Popen([target_path, "-n", "300", "127.0.0.1"],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
    print("target:", target_name, "pid:", target_proc.pid, flush=True)

    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{
            "id": "rule_rearm_probe", "name": "REARM-周期重执行探针", "description": "",
            "enabled": True, "priority": 0,
            "conditions": {"logic": "AND", "conditions": [{
                "source": {"type": "process",
                           "process": {"mode": "contains", "pattern": target_name},
                           "process_event": "running"},
            }]},
            "applications": [], "services": [],
            "execution": {"rearm_interval_ms": 2000},
            "action_steps": [{"kind": "run_command", "enabled": True, "command_line": "ver > nul"}],
        }],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    proc = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    print("daemon pid:", proc.pid, flush=True)
    try:
        if not wait_pipe():
            print("FAIL: pipe never available")
            return 2
        time.sleep(2.0)
        # 读取配置确认 rearm_interval_ms 已加载
        rules = ipc("rule.get_list").get("payload", {}).get("rules", [])
        ex = rules[0].get("execution", {}) if rules else {}
        print("rearm_interval_ms loaded:", ex.get("rearm_interval_ms"))

        time.sleep(7.0)   # 等 ~7 秒：首次触发 + 约 3 次 rearm
        hist = ipc("history.get", {"count": 200}).get("payload", {}).get("records", [])
        trig = [h for h in hist if h.get("rule_id") == "rule_rearm_probe"
                and h.get("event_kind") == "rule.triggered"]
        details = [h.get("detail") for h in trig]
        print("rule.triggered count:", len(trig))
        print("details:", details)
        ok = len(trig) >= 3
        if ok:
            print("OK: rearm fired repeatedly while condition held (%d triggers)" % len(trig))
        else:
            print("FAIL: expected >=3 triggers within ~7s (rearm 2000ms), got", len(trig))
        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ipc("system.quit")
        except Exception:
            pass
        time.sleep(1.0)
        if proc.poll() is None:
            proc.terminate()
        target_proc.kill()
        try:
            os.remove(target_path)
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
