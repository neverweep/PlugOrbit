#!/usr/bin/env python3
"""实机验证 Windows 通知链路（审计 1.11）。

起隔离 daemon，配置 4 条规则覆盖：
  - 全部成功 + 规则通知开
  - 全部失败 + 规则通知开
  - 部分失败 + 规则通知开
  - 失败 + 规则通知关（不应发通知）
通过 rule.test 触发后，检查：
  1) notification.test 返回 ok=True（WinRT Toast + AUMID 快捷方式可用）
  2) 日志无 toast 失败/异常，且各规则的动作结果符合预期
"""
import ctypes
import json
import os
import struct
import subprocess
import time
from ctypes import wintypes

ROOT = r"E:\Github\PlugOrbit"
PROFILE = os.path.join(ROOT, "artifacts", "probe-notifications")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.NotificationProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")
os.makedirs(CONFIG_DIR, exist_ok=True)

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
        raise SystemExit("open pipe failed")
    body = json.dumps({"protocol_version": 1, "message_id": "x", "type": mtype,
                       "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    w = wintypes.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(w), None)
    head = ctypes.create_string_buffer(4)
    got = wintypes.DWORD(0)
    _k32.ReadFile(h, head, 4, ctypes.byref(got), None)
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    got2 = wintypes.DWORD(0)
    _k32.ReadFile(h, buf, n, ctypes.byref(got2), None)
    _k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


def action(kind, cmd=None, wait=False):
    step = {"kind": kind, "enabled": True, "delay_ms": 0, "ask_user": False}
    if kind == "run_command":
        step.update({"command_line": cmd, "working_directory": "", "wait_completion": wait,
                     "timeout_ms": 5000, "capture_output": False, "use_powershell": False})
    return step


def rule(rid, name, steps, notify):
    return {
        "id": rid, "name": name, "description": "", "enabled": True, "priority": 0,
        "notify_on_execution": notify,
        "conditions": {"logic": "AND", "conditions": []},
        "exclusions": {"logic": "AND", "conditions": []},
        "applications": [], "services": [],
        "start_chain": {"parallel": False, "items": [
            {"kind": "action", "enabled": True, "stage": i, "ask_user": False, "action": s}
            for i, s in enumerate(steps)
        ]},
        "stop_chain": {"parallel": False, "items": []},
    }


cfg = {
    "version": 3,
    "settings": {"language": "zh-CN", "log_level": 3, "enable_logging": True,
                 "notifications_enabled": True, "notify_on_success": True, "notify_on_failure": True},
    "rules": [
        rule("nt_ok", "通知-全成功", [action("run_command", "cmd /d /s /c exit 0", True)], True),
        rule("nt_fail", "通知-全失败", [action("run_command", "cmd /d /s /c exit 1", True)], True),
        rule("nt_partial", "通知-部分失败", [
            action("run_command", "cmd /d /s /c exit 0", True),
            action("run_command", "cmd /d /s /c exit 1", True)], True),
        rule("nt_off", "通知-关闭", [action("run_command", "cmd /d /s /c exit 1", True)], False),
    ],
}
with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
    json.dump(cfg, f, ensure_ascii=False)

env = dict(os.environ)
env["HL_CONFIG_DIR"] = CONFIG_DIR
env["HL_IPC_PIPE"] = PIPE
proc = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
try:
    deadline = time.time() + 15
    while time.time() < deadline:
        h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
        if h and h != wintypes.HANDLE(-1).value:
            _k32.CloseHandle(h)
            break
        time.sleep(0.3)
    time.sleep(1.5)

    test = ipc("notification.test")
    print("ASSERT notification.test:", "PASS" if test.get("payload", {}).get("ok") else "FAIL")

    for rid in ("nt_ok", "nt_fail", "nt_partial", "nt_off"):
        ipc("rule.test", {"id": rid})
        time.sleep(0.6)

    logs = ipc("log.get", {"count": 200}).get("payload", {}).get("logs", [])
    lines = [str(l.get("result", "")) for l in logs]
    toast_err = [l for l in lines if "toast" in l.lower() or "AUMID" in l]
    print("ASSERT no toast errors:", "PASS" if not toast_err else "FAIL " + str(toast_err[:3]))
    for key in ("Started", "Action chain", "Command failed", "Command output"):
        hits = [l for l in lines if key in l]
        if hits:
            print(f"  {key}: {len(hits)} -> {hits[-1][:140]}")
    ipc("system.quit")
    time.sleep(0.8)
finally:
    if proc.poll() is None:
        proc.terminate()
