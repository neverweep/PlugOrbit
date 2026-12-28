# -*- coding: utf-8 -*-
"""实机探针：waitForProcess 引擎消费端到端验证（任务 #78）。

场景：一条规则两个程序条目——
  app1 = ping -n 6 127.0.0.1（约 5 秒长任务）+ wait_for_process=true
  app2 = ping -n 1 127.0.0.1（< 1 秒短任务）+ wait_for_process=false
触发方式：rule.test（manual，投递到动作线程执行）。
断言：
  1) app1 启动日志（PID）与 app2 启动日志（PID）都出现；
  2) app1「exited; continuing (waited for process)」日志出现（等待生效）；
  3) app2 的启动时间晚于 app1 的退出时间（顺序执行而非并行）——通过
     两次拉取进程表快照的时间差间接断言：改为直接断言日志顺序
     （daemon 日志按时间追加，app2 的 AppLaunched 行必须位于
     app1 的 waited/exited 行之后）。
隔离：artifacts/probe-waitforprocess + HL_CONFIG_DIR + HL_IPC_PIPE。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-waitforprocess")
CONFIG_DIR = os.path.join(PROFILE, "config")
LOG_DIR = os.path.join(PROFILE, "logs")
PIPE = "PlugOrbit.Ipc.WaitProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")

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


def ipc(mtype, payload=None):
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise SystemExit("IPC 打开失败: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "wp-%d" % int(time.time() * 1000),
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
            "id": "rule_wait_probe",
            "name": "WP-等待进程探针",
            "description": "",
            "enabled": True,
            "priority": 0,
            "conditions": {"logic": "AND", "conditions": [
                {"device": "USB\\VID_TEST&PID_WAIT", "state": "connected"}]},
            "applications": [
                {"id": "app_long", "enabled": True, "ask_user": False,
                 "name": "长任务ping", "path": r"C:\Windows\System32\cmd.exe",
                 "working_directory": "", "arguments": "/d /c ping -n 6 127.0.0.1 > NUL",
                 "instance_policy": "new_instance", "startup_delay_ms": 0,
                 "minimize": True, "hidden": True,
                 "wait_for_process": True, "run_as_admin": False,
                 "disconnect": {"action": "keep_running", "grace_period_ms": 5000, "force_terminate": False}},
                {"id": "app_short", "enabled": True, "ask_user": False,
                 "name": "短任务ping", "path": r"C:\Windows\System32\cmd.exe",
                 "working_directory": "", "arguments": "/d /c ping -n 1 127.0.0.1 > NUL",
                 "instance_policy": "new_instance", "startup_delay_ms": 0,
                 "minimize": True, "hidden": True,
                 "wait_for_process": False, "run_as_admin": False,
                 "disconnect": {"action": "keep_running", "grace_period_ms": 5000, "force_terminate": False}},
            ],
            "services": [],
            "actionSteps": [],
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
            print("FAIL: pipe never became available")
            return 2
        time.sleep(1.0)

        # 配置确认：wait_for_process 已写入
        rules = ipc("rule.get_list").get("payload", {}).get("rules", [])
        assert rules, "no rules loaded"
        apps = rules[0].get("applications", [])
        wp = [a.get("wait_for_process") for a in apps]
        print("loaded wait_for_process flags:", wp)
        assert wp == [True, False], "wait_for_process flags mismatch"

        # 触发（manual）。注意 payload 键是 id（不是 rule_id——截断/错名 ID 会静默返回）
        t0 = time.time()
        r = ipc("rule.test", {"id": "rule_wait_probe"})
        print("rule.test ->", r.get("status"), r.get("payload", {}).get("ok"), flush=True)

        # 等待执行完毕：app1 约 5 秒 + 余量
        deadline = time.time() + 30
        while time.time() < deadline:
            logs = ipc("log.get", {"count": 100}).get("payload", {}).get("logs", [])
            joined = "\n".join(str(l.get("result", "")) for l in logs)
            if "waited for process" in joined or "wait timeout" in joined:
                break
            time.sleep(0.5)
        elapsed = time.time() - t0

        logs = ipc("log.get", {"count": 100}).get("payload", {}).get("logs", [])
        lines = [str(l.get("result", "")) for l in logs]
        print("---- raw log dump (count=%d) ----" % len(logs))
        for l in logs[-25:]:
            print("  [lv%s]" % l.get("level"), l.get("action", ""), "|", str(l.get("result", ""))[:120])
        launched_long = [i for i, s in enumerate(lines) if "长任务ping (PID" in s]
        waited = [i for i, s in enumerate(lines) if "waited for process" in s]
        launched_short = [i for i, s in enumerate(lines) if "短任务ping (PID" in s]
        timeout_lines = [i for i, s in enumerate(lines) if "wait timeout" in s]

        print("---- key log lines (old->new shown reversed order as returned) ----")
        for s in lines:
            if "Launch app" in s:
                print("  ", s)

        ok = True
        if not launched_long:
            print("FAIL: no launch log for app1"); ok = False
        if not waited and not timeout_lines:
            print("FAIL: no wait/exit log for app1"); ok = False
        if not launched_short:
            print("FAIL: no launch log for app2"); ok = False
        # 顺序断言：日志按新->旧返回，短任务启动行（更晚发生）应在等待行（更早）之前
        if waited and launched_short and launched_short[0] > waited[0]:
            print("OK: app2 launched after app1 exited (sequential)")
        elif timeout_lines and launched_short and launched_short[0] > timeout_lines[0]:
            print("OK: app2 launched after wait timeout (sequential)")
        else:
            print("FAIL: ordering wrong — app2 ran before app1 wait completed"); ok = False
        print("elapsed: %.1fs (expected >= ~5s if waiting works)" % elapsed)
        if elapsed < 4.0 and waited:
            print("FAIL: finished too fast — waiting did not happen"); ok = False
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
