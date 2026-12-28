# -*- coding: utf-8 -*-
"""实机探针：RunCommand 输出捕获（capOutput，AUDIT 1.12 输出捕获）。

场景：一条规则条件为空组（不自动触发），用 rule.test 手动触发：
  action_steps = [RunCommand wait_completion=true capture_output=true
                  command_line='echo CAPTURE-PROBE-OK']
断言：daemon 日志（IPC log.get）出现「Command output: CAPTURE-PROBE-OK」。
隔离：artifacts/probe-capture + HL_CONFIG_DIR + HL_IPC_PIPE。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-capture")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.CaptureProbe"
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
    body = json.dumps({"protocol_version": 1, "message_id": "cap-%d" % int(time.time() * 1000),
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
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{
            "id": "rule_capture_probe", "name": "CAPTURE-输出捕获探针", "description": "",
            "enabled": True, "priority": 0,
            "conditions": {"logic": "AND", "conditions": [
                {"device": "USB\\VID_CAP&PID_01", "state": "connected"}]},
            "applications": [], "services": [],
            "action_steps": [
                {"kind": "run_command", "enabled": True,
                 "command_line": "echo CAPTURE-PROBE-OK",
                 "wait_completion": True, "timeout_ms": 10000,
                 "capture_output": True},
            ],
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
        time.sleep(1.5)
        ipc("rule.test", {"id": "rule_capture_probe"})
        time.sleep(3.0)

        logs = ipc("log.get", {"count": 100}).get("payload", {}).get("logs", [])
        lines = [str(l.get("result", "")) for l in logs]
        joined = "\n".join(lines)
        ok = "CAPTURE-PROBE-OK" in joined and "Command output" in joined
        print("ASSERT capture output logged : %s" % ("PASS" if ok else "FAIL"))
        if ok:
            for l in lines:
                if "Command output" in l:
                    print("   ", l[:120])
        else:
            print("---- logs sample ----")
            for l in lines[-15:]:
                print("  ", l[:120])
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


if __name__ == "__main__":
    sys.exit(main())
