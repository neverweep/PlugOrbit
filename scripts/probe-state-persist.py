# -*- coding: utf-8 -*-
"""实机探针：StateManager 持久化（R4）端到端验证。

场景：一条 maxTriggers=2 的规则（事件源进程运行中，daemon 启动初轮即满足）。
  1) 第一任 daemon 启动 -> 初轮触发 1 次（triggerCount=1 落盘 runtime-state.json）；
  2) 正常退出第一任 daemon；改配置让规则再满足不再触发；
  3) 第二任 daemon 重启 -> 读回持久化状态，triggerCount 仍为 1（不是归零后的 0）。
断言：
  - config\runtime-state.json 存在且含 rule 条目；
  - 第二任 daemon 的 history.get 中 rule.triggered 记录 detail = "Trigger count 2"
    （若计数归零会是 "Trigger count 1"）。
隔离：artifacts/probe-state-persist + HL_CONFIG_DIR + HL_IPC_PIPE。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-state-persist")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.StateProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")
STATE_FILE = os.path.join(CONFIG_DIR, "runtime-state.json")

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
    body = json.dumps({"protocol_version": 1, "message_id": "st-%d" % int(time.time() * 1000),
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


def start_daemon(env):
    return subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)


def stop_daemon(proc):
    try:
        ipc("system.quit")
    except Exception:
        pass
    for _ in range(30):
        if proc.poll() is not None:
            return
        time.sleep(0.2)
    proc.terminate()


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE

    # 用「设备连接」条件不会自动满足；改用唯一名常驻进程做事件源（启动初轮即满足）
    target_name = "state_target_%d.exe" % os.getpid()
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
            "id": "rule_state_probe", "name": "STATE-持久化探针", "description": "",
            "enabled": True, "priority": 0,
            "conditions": {"logic": "AND", "conditions": [{
                "source": {"type": "process",
                           "process": {"mode": "contains", "pattern": target_name},
                           "process_event": "running"},
            }]},
            "applications": [], "services": [],
            "execution": {"max_triggers": 5},
            "action_steps": [{"kind": "run_command", "enabled": True, "command_line": "ver > nul"}],
        }],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    ok = True
    # ---- 第一任 daemon：启动初轮触发 1 次 ----
    d1 = start_daemon(env)
    if not wait_pipe():
        print("FAIL: pipe never available (1st)")
        return 2
    time.sleep(4.0)
    if not os.path.exists(STATE_FILE):
        print("FAIL: runtime-state.json not created")
        ok = False
    else:
        raw = json.load(open(STATE_FILE, encoding="utf-8"))
        rules_st = raw.get("rules", [])
        print("state file after 1st daemon:", json.dumps(rules_st, ensure_ascii=False))
        st = next((r for r in rules_st if r.get("id") == "rule_state_probe"), None)
        if not st:
            print("FAIL: rule entry missing in state file"); ok = False
        elif int(st.get("trigger_count", -1)) != 1:
            print("FAIL: expected trigger_count=1 after first run, got", st.get("trigger_count")); ok = False
    stop_daemon(d1)
    time.sleep(1.0)

    # ---- 第二任 daemon：重启后清空执行历史文件不影响计数；触发计数应续到 2 ----
    # 删掉历史 jsonl 让第二任的 history.get 干净
    hist_dir = os.path.join(PROFILE, "logs")
    if os.path.isdir(hist_dir):
        for fn in os.listdir(hist_dir):
            if fn.startswith("execution-history-"):
                try: os.remove(os.path.join(hist_dir, fn))
                except OSError: pass
    d2 = start_daemon(env)
    if not wait_pipe():
        print("FAIL: pipe never available (2nd)")
        return 2
    time.sleep(4.0)
    hist = ipc("history.get", {"count": 50}).get("payload", {}).get("records", [])
    triggered = [h for h in hist if h.get("event_kind") == "rule.triggered"]
    print("2nd daemon triggered records:", [h.get("detail") for h in triggered])
    if not triggered:
        print("FAIL: no rule.triggered record on 2nd run"); ok = False
    else:
        detail = str(triggered[0].get("detail", ""))
        if "Trigger count 2" in detail:
            print("OK: trigger count continued across restart (2)")
        else:
            print("FAIL: expected 'Trigger count 2' (persisted), got:", detail); ok = False

    # 状态文件应已把 trigger_count 更新到 2
    raw2 = json.load(open(STATE_FILE, encoding="utf-8"))
    st2 = next((r for r in raw2.get("rules", []) if r.get("id") == "rule_state_probe"), {})
    print("state file after 2nd daemon trigger_count:", st2.get("trigger_count"))
    if int(st2.get("trigger_count", -1)) != 2:
        print("FAIL: state file trigger_count should be 2"); ok = False

    stop_daemon(d2)
    target_proc.kill()
    try: os.remove(target_path)
    except OSError: pass
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
