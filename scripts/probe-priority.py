# -*- coding: utf-8 -*-
"""实机探针：规则 priority 执行次序验证（R3 第三字段）。

场景：两条规则条件相同（同一事件源进程运行中），daemon 启动初轮求值时
同时满足——evaluateFiltered 收集 toMatch 后按 priority 升序依次 applyMatched，
动作链经动作线程串行执行：
  rule_high priority=1 -> 动作链 RunCommand 写 "high" 到 order.txt
  rule_low  priority=9 -> 动作链 RunCommand 写 "low"  到 order.txt
若排序生效，order.txt 必须 first line = high、second line = low
（与配置里规则的书写顺序相反——故意把 low 写在前面，证明是 priority 而非数组顺序）。

条件载体：常驻进程 cmdtask.exe? 用唯一进程名——cmd.exe 可能已有实例。
用 python 起一个后台 ping 子进程（ping.exe 的 pattern 匹配 "ping.exe" 可行，
但机器上也可能有别的 ping）。用 os 创建临时常驻进程：
  cmd.exe /c ping -n 60 127.0.0.1 > NUL  的 cmd.exe 进程名 = cmd.exe
匹配模式用 Contains "cmd.exe" —— 可能误匹配其他 cmd。
更稳：复制一个无害系统 exe 成唯一名字（如 prio_target_<pid>.exe），起它。
用 copy 系统 ping.exe 到唯一名，然后启动该唯一名进程 -> 进程名全局唯一。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-priority")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.PrioProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")
ORDER = os.path.join(PROFILE, "order.txt")
TARGET_NAME = "prio_target_%d.exe" % os.getpid()
TARGET_PATH = os.path.join(PROFILE, TARGET_NAME)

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
    body = json.dumps({"protocol_version": 1, "message_id": "prio-%d" % int(time.time() * 1000),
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


def rule(rid, name, priority, label):
    return {
        "id": rid, "name": name, "description": "", "enabled": True,
        "priority": priority,
        "conditions": {"logic": "AND", "conditions": [{
            "source": {"type": "process",
                       "process": {"mode": "contains", "pattern": TARGET_NAME},
                       "process_event": "running"},
        }]},
        "applications": [], "services": [],
        "action_steps": [
            {"kind": "run_command", "enabled": True,
             "command_line": 'echo %s>> "%s"' % (label, ORDER)},
        ],
    }


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)

    # 唯一名字的常驻进程（复制 ping.exe 到唯一名，然后运行）
    src_ping = os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "PING.EXE")
    shutil.copyfile(src_ping, TARGET_PATH)
    target_proc = subprocess.Popen([TARGET_PATH, "-n", "120", "127.0.0.1"],
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
    print("target process:", TARGET_NAME, "pid:", target_proc.pid, flush=True)

    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [
            # 故意把低优先级规则写在数组前面：若执行顺序是数组顺序就证明排序没生效
            rule("rule_prio_low", "PRIO-低优先级", 9, "low"),
            rule("rule_prio_high", "PRIO-高优先级", 1, "high"),
        ],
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
        time.sleep(4.0)   # 等 initial 求值 + 动作链执行完成

        rules = ipc("rule.get_list").get("payload", {}).get("rules", [])
        prios = {r.get("name"): r.get("priority") for r in rules}
        print("loaded priorities:", prios)
        ok = True
        if prios.get("PRIO-高优先级") != 1 or prios.get("PRIO-低优先级") != 9:
            print("FAIL: priority values not persisted/loaded correctly")
            ok = False

        if not os.path.exists(ORDER):
            print("FAIL: order.txt not created (rules did not trigger)")
            ok = False
        else:
            lines = [s.strip() for s in open(ORDER, encoding="utf-8", errors="replace")
                     if s.strip()]
            print("order.txt lines:", lines)
            if len(lines) < 2:
                print("FAIL: fewer than 2 order lines")
                ok = False
            elif lines[0] == "high" and lines[1] == "low":
                print("OK: high-priority rule executed first (priority 1 before 9)")
            else:
                print("FAIL: execution order wrong: %s (expected high then low)" % lines)
                ok = False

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
            os.remove(TARGET_PATH)
        except OSError:
            pass


if __name__ == "__main__":
    sys.exit(main())
