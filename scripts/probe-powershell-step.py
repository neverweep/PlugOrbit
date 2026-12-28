# -*- coding: utf-8 -*-
"""实机探针：PowerShell 专用步骤 + 服务状态事件源（AUDIT 1.12 / 1.6）。

场景：
  1) PowerShell 步骤：rule.test 触发一条条件为空组的规则，action_steps 含
     run_command + use_powershell=true + capture_output=true + wait_completion=true；
     断言 daemon 日志出现「Command output: PS-STEP-OK」。
  2) 退出码：第二个步骤 exit 7 → 日志「Run command: exit 7 (exit 7)」且规则结果为失败。
  3) 服务事件源：规则含 event source service(running, 服务名 w32time 之类)，
     试运行 rule.dry_run 应带出求值结果（met 或 not met），不崩溃。

隔离：artifacts/probe-ps-step + HL_CONFIG_DIR + HL_IPC_PIPE。
运行前需把 libc++.dll / libunwind.dll 放在 daemon 同目录（MinGW 构建）。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-ps-step")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.PsStepProbe"
DAEMON = os.path.join(ROOT, "build-mingw", "bin", "PlugOrbit.Daemon.exe")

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
        raise SystemExit("IPC open failed: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "ps-%d" % int(time.time() * 1000),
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


def wait_pipe(timeout_s=20):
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
        "rules": [
            {
                "id": "rule_ps_probe", "name": "PS-PROBE", "description": "",
                "enabled": True, "priority": 0,
                "conditions": {"logic": "AND", "conditions": [
                    {"device": "USB\\VID_PSPROBE&PID_01", "state": "connected"}]},
                "applications": [], "services": [],
                "action_steps": [
                    {"kind": "run_command", "enabled": True,
                     "command_line": "Write-Output 'PS-STEP-OK'",
                     "wait_completion": True, "timeout_ms": 20000,
                     "capture_output": True, "use_powershell": True},
                    {"kind": "run_command", "enabled": True,
                     "command_line": "exit 7",
                     "wait_completion": True, "timeout_ms": 20000,
                     "use_powershell": True},
                ],
            },
            {
                "id": "rule_svc_probe", "name": "SVC-PROBE", "description": "",
                "enabled": True, "priority": 0,
                "conditions": {"logic": "AND", "conditions": [
                    {"is_group": False, "enabled": True,
                     "source": {"type": "service", "service_name": "w32time",
                                "service_condition": "running"}}]},
                "applications": [], "services": [], "action_steps": [],
            },
        ],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    proc = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    print("daemon pid:", proc.pid, flush=True)
    ok = True
    try:
        if not wait_pipe():
            print("FAIL: pipe never available (daemon exited early?)")
            return 2
        time.sleep(1.5)
        ipc("rule.test", {"id": "rule_ps_probe"})
        time.sleep(5.0)

        logs = ipc("log.get", {"count": 200}).get("payload", {}).get("logs", [])
        lines = [str(l.get("result", "")) for l in logs]
        joined = "\n".join(lines)

        a1 = "PS-STEP-OK" in joined and "Command output" in joined
        print("ASSERT ps output captured      : %s" % ("PASS" if a1 else "FAIL"))
        ok &= a1
        a2 = "(exit 7)" in joined
        print("ASSERT ps exit code recorded   : %s" % ("PASS" if a2 else "FAIL"))
        ok &= a2

        # 服务事件源：试运行应返回该规则且不报错
        dr = ipc("rule.dry_run", {"id": "rule_svc_probe"})
        rules_out = dr.get("payload", {}).get("rules", [])
        svc = next((r for r in rules_out if r.get("id") == "rule_svc_probe"), None)
        a3 = svc is not None
        print("ASSERT service source dry_run  : %s" % ("PASS" if a3 else "FAIL"))
        if a3:
            print("   dry_run met =", svc.get("matched"))
            conds = svc.get("conditions", {}).get("children", [])
            for c in conds[:2]:
                print("   cond detail:", str(c.get("detail", ""))[:120])
        ok &= a3

        if not ok:
            print("---- logs sample ----")
            for l in lines[-20:]:
                print("  ", l[:160])
        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ipc("system.quit")
        except Exception:
            pass
        time.sleep(1.5)
        if proc.poll() is None:
            proc.terminate()


if __name__ == "__main__":
    sys.exit(main())
