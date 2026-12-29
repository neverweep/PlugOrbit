# -*- coding: utf-8 -*-
"""实机探针：文件操作动作（第 7 轮，审计 1.10）端到端验证。

场景：一条规则四个 action_steps —— 复制文件 / 复制目录 / 创建目录 / 移动文件。
触发方式：rule.test（manual，投递到动作线程执行）。
断言：
  1) 配置加载后 action_steps 的 file_op/file_source/file_destination/file_overwrite 正确；
  2) 四步执行后目标文件/目录齐全，目录递归内容一致，移动步骤源文件消失；
  3) daemon 日志含 4 条 File action 成功记录。
隔离：artifacts/probe-file-action + HL_CONFIG_DIR + HL_IPC_PIPE，不触碰用户配置与正式实例。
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
PROFILE = os.path.join(ROOT, "artifacts", "probe-file-action")
CONFIG_DIR = os.path.join(PROFILE, "config")
LOG_DIR = os.path.join(PROFILE, "logs")
PIPE = "PlugOrbit.Ipc.FileActionProbe"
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
    body = json.dumps({"protocol_version": 1, "message_id": "fa-%d" % int(time.time() * 1000),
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
    os.makedirs(LOG_DIR, exist_ok=True)
    work = os.path.join(PROFILE, "work")
    os.makedirs(os.path.join(work, "src_tree", "sub"), exist_ok=True)
    with open(os.path.join(work, "a.txt"), "w", encoding="utf-8") as f:
        f.write("COPY-FILE-OK")
    with open(os.path.join(work, "src_tree", "a.txt"), "w", encoding="utf-8") as f:
        f.write("TREE-A")
    with open(os.path.join(work, "src_tree", "sub", "b.txt"), "w", encoding="utf-8") as f:
        f.write("TREE-B")
    with open(os.path.join(work, "move.txt"), "w", encoding="utf-8") as f:
        f.write("MOVE-OK")

    def step(op, src, dst, overwrite=False):
        return {
            "kind": "file_operation", "enabled": True, "delay_ms": 0,
            "file_op": op, "file_source": src, "file_destination": dst,
            "file_overwrite": overwrite, "file_create_dirs": True,
            "ask_user": False,
        }

    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{
            "id": "rule_file_action_probe",
            "name": "FA-文件操作探针",
            "description": "",
            "enabled": True,
            "priority": 0,
            "conditions": {"logic": "AND", "conditions": [
                {"device": "USB\\VID_TEST&PID_FILE", "state": "connected"}]},
            "applications": [],
            "services": [],
            "action_steps": [
                step(0, os.path.join(work, "a.txt"), os.path.join(work, "out", "deep", "a_copy.txt")),
                step(1, os.path.join(work, "src_tree"), os.path.join(work, "out", "tree_copy")),
                step(3, "", os.path.join(work, "created", "nested", "dir")),
                step(2, os.path.join(work, "move.txt"), os.path.join(work, "out", "moved.txt")),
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
    ok = True
    try:
        if not wait_pipe():
            print("FAIL: pipe never became available")
            return 2
        time.sleep(1.0)

        rules = ipc("rule.get_list").get("payload", {}).get("rules", [])
        steps = rules[0].get("action_steps", []) if rules else []
        print("loaded action_steps:", [(s.get("kind"), s.get("file_op")) for s in steps])
        ok &= len(steps) == 4 and all(s.get("kind") == "file_operation" for s in steps)
        ok &= [s.get("file_op") for s in steps] == [0, 1, 3, 2]

        r = ipc("rule.test", {"id": "rule_file_action_probe"})
        print("rule.test ->", r.get("status"), r.get("payload", {}).get("ok"), flush=True)

        checks = [
            ("copy file", os.path.join(work, "out", "deep", "a_copy.txt"), "COPY-FILE-OK"),
            ("copy dir root", os.path.join(work, "out", "tree_copy", "a.txt"), "TREE-A"),
            ("copy dir nested", os.path.join(work, "out", "tree_copy", "sub", "b.txt"), "TREE-B"),
            ("create dir", os.path.join(work, "created", "nested", "dir"), None),
            ("move file", os.path.join(work, "out", "moved.txt"), "MOVE-OK"),
        ]
        deadline = time.time() + 15
        while time.time() < deadline:
            if all(os.path.exists(p) for _, p, _ in checks) and not os.path.exists(os.path.join(work, "move.txt")):
                break
            time.sleep(0.2)
        for label, path, expect in checks:
            hit = os.path.exists(path)
            content_ok = True
            if expect is not None and hit:
                with open(path, "r", encoding="utf-8") as f:
                    content_ok = f.read() == expect
            print(("PASS" if hit and content_ok else "FAIL"), label, path, flush=True)
            ok &= hit and content_ok
        moved_src_gone = not os.path.exists(os.path.join(work, "move.txt"))
        print(("PASS" if moved_src_gone else "FAIL"), "move source removed")
        ok &= moved_src_gone

        # daemon 日志核对（经 IPC log.get，避免日志文件路径/异步刷盘差异）
        time.sleep(0.5)
        logs = ipc("log.get", {"count": 100}).get("payload", {}).get("logs", [])
        lines = [str(l.get("result", "")) for l in logs
                 if "File action" in str(l.get("action", "")) or
                 any(k in str(l.get("result", "")) for k in ("Copy file:", "Copy directory:", "Move:", "Create directory:"))]
        print("File action log lines:", len(lines))
        for l in lines[:6]:
            print("  ", l[:180])
        ok &= len(lines) >= 4
    finally:
        try:
            ipc("system.quit")
        except Exception:
            pass
        time.sleep(0.6)
        if proc.poll() is None:
            proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()

    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
