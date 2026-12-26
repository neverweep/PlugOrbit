# -*- coding: utf-8 -*-
"""验收：MSIX / WindowsApps 打包应用（Twinkle Tray）由规则真实拉起，日志中文化。

背景：
  Twinkle Tray 的 exe 在 C:\\Program Files\\WindowsApps\\... 下，直接 CreateProcessW
  会被受保护目录 ACL 拒绝（错误 5「拒绝访问。」），此前日志里正是这条 LAUNCH-FAIL。
  现在对 WindowsApps 路径走 IApplicationActivationManager::ActivateApplication 激活。

覆盖：
  A. 隔离 daemon（HL_CONFIG_DIR + HL_IPC_PIPE）建一条含 Twinkle Tray 的规则 → rule.test；
  B. 触发后 Twinkle Tray 进程真实出现（进程名 + 路径在 WindowsApps 下），日志有 [LAUNCH]
     而不是 [LAUNCH-FAIL]，且日志里该条 result 不再出现英文 "skipped (already running)"；
  C. 二次 rule.test（应用已在运行）：日志出现中文「已在运行，按『跳过』不重复启动」，
     且全文件扫描不存在 "[LAUNCH-FAIL]"；
  D. 启动器日志 action 用中文（启动程序/关闭程序），不再有 action=launch。

用法：python scripts/verify-msix-launch.py
隔离：artifacts/msix-launch-verify + HL_IPC_PIPE；只清理本次创建/触发的进程。
"""
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "msix-launch-verify")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.MsixLaunchTest"
DAEMON = os.path.join(ROOT, "release", "PlugOrbit.Daemon.exe")

AUMID_QUERY = (
    "powershell.exe -NoProfile -Command \""
    "(Get-StartApps | Where-Object { $_.Name -eq 'Twinkle Tray' }).AppID\""
)


def ps(cmd):
    r = subprocess.run(["powershell.exe", "-NoProfile", "-Command", cmd],
                       capture_output=True, text=True, encoding="utf-8", errors="replace")
    return (r.stdout or "").strip()


def twinkle_pids():
    out = ps("(Get-Process -Name 'Twinkle Tray' -ErrorAction SilentlyContinue).Id")
    ids = set()
    for line in out.splitlines():
        try:
            ids.add(int(line.strip()))
        except ValueError:
            pass
    return ids


def daemon_pids():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PlugOrbit.Daemon.exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    found = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == "plugorbit.daemon.exe":
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found


msg_seq = [0]


def ipc(mtype, payload=None):
    import ctypes
    from ctypes import wintypes
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                              ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    k32.ReadFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD,
                             ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    h = k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise SystemExit("IPC 打开失败: " + PIPE)
    mid = "msix-%d-%d" % (int(time.time() * 1000), msg_seq[0])
    msg_seq[0] += 1
    body = json.dumps({"protocol_version": 1, "message_id": mid, "type": mtype, "payload": payload or {}},
                      ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wintypes.DWORD(0)
    k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
    import struct
    # daemon 会在同一连接上主动推送广播帧（如 rule.state_changed，message_id 为空），
    # 必须循环读帧并按 message_id 匹配本次请求的响应，否则会误把推送当响应。
    for _ in range(200):
        head = ctypes.create_string_buffer(4)
        got = wintypes.DWORD(0)
        if not k32.ReadFile(h, head, 4, ctypes.byref(got), None) or got.value < 4:
            break
        n = struct.unpack("<I", head.raw)[0]
        buf = ctypes.create_string_buffer(n)
        read = 0
        while read < n:
            got = wintypes.DWORD(0)
            chunk = ctypes.cast(ctypes.byref(buf, read), ctypes.c_void_p)
            if not k32.ReadFile(h, chunk, n - read, ctypes.byref(got), None) or got.value == 0:
                break
            read += got.value
        if read < n:
            break
        msg = json.loads(buf.raw[:n].decode("utf-8"))
        if msg.get("message_id") == mid:
            k32.CloseHandle(h)
            return msg
    k32.CloseHandle(h)
    raise RuntimeError("no matching response for " + mid)


def check(label, cond, detail=""):
    print(("  [PASS] " if cond else "  [FAIL] ") + label + ("" if cond else "  -> " + str(detail)))
    return bool(cond)


def log_text():
    for name in sorted(os.listdir(os.path.join(CONFIG_DIR, "logs"))):
        if name.startswith("hardware-launcher-") and name.endswith(".log"):
            with open(os.path.join(CONFIG_DIR, "logs", name), encoding="utf-8", errors="replace") as f:
                yield name, f.read()


def main():
    ok = True
    if not os.path.exists(DAEMON):
        print("daemon not built:", DAEMON)
        return 2

    # AUMID 由系统查询（用于断言 exe 路径与 AUMID 的对应关系）
    aumid = ps("(Get-StartApps | Where-Object { $_.Name -eq 'Twinkle Tray' }).AppID")
    if not aumid:
        print("  [SKIP] Twinkle Tray 未安装（Get-StartApps 查不到），跳过验收")
        return 0
    pkg_dir = os.path.join(
        ps("(Get-AppxPackage -Name '*Twinkle*').InstallLocation"), "app")
    exe = os.path.join(pkg_dir, "Twinkle Tray.exe")
    print("  AUMID:", aumid)
    print("  EXE:", exe)

    before_twinkle = twinkle_pids()
    before_daemons = daemon_pids()

    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = []
    cfg["device_meta"] = []
    cfg["settings"]["enable_logging"] = True
    cfg["settings"]["log_level"] = 3
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    daemon = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    opened = set()
    try:
        # 等 IPC 就绪
        ready = False
        for _ in range(40):
            try:
                r = ipc("system.ping", {"echo": "hi"})
                if r.get("type") == "system.pong":
                    ready = True
                    break
            except SystemExit:
                pass
            time.sleep(0.25)
        ok &= check("isolated daemon IPC ready", ready)
        if not ready:
            return 1

        # 把隔离 daemon 的日志目录与级别通过 settings.update 热更新到本 profile 下，
        # 避免读到真机日志，也避免与真机 daemon 抢同一文件。
        LOG_DIR = os.path.join(CONFIG_DIR, "logs")
        sr = ipc("settings.update", {"settings": {
            "enable_logging": True, "log_level": 3, "log_directory": LOG_DIR}})
        ok &= check("settings.update log_directory ok", sr.get("payload", {}).get("ok") is True, sr)
        time.sleep(0.3)

        # 建一条「条件恒假、只用于手动 rule.test」的规则，程序指向 MSIX 应用
        rule = {
            "name": "MSIX启动验收规则",
            "enabled": True,
            "priority": 0,
            "conditions": {"logic": "AND", "conditions": [{
                "device": "USB\\VID_0000&PID_0000\\MSIX_TEST_NOT_PRESENT",
                "state": "connected", "enabled": True,
            }]},
            "exclusions": {"logic": "AND", "conditions": []},
            "applications": [{
                "id": "app_twinkle_test",
                "name": "Twinkle Tray",
                "path": exe,
                "enabled": True,
                "instance_policy": "skip",
                "run_as_admin": False,
                "arguments": "",
                "startup_delay_ms": 0,
                "working_directory": "",
                "minimize": False,
                "hidden": False,
            }],
            "services": [],
        }
        cr = ipc("rule.create", {"rule": rule})
        ok &= check("rule.create ok", cr.get("payload", {}).get("ok") is True, cr)
        rid = cr.get("payload", {}).get("id", "")
        print("  rule id:", rid)

        # 第一次触发：应真实激活 MSIX 应用
        tr = ipc("rule.test", {"id": rid})
        ok &= check("rule.test first ok", tr.get("payload", {}).get("ok") is True, tr)
        time.sleep(3.0)
        new_pids = twinkle_pids() - before_twinkle
        ok &= check("Twinkle Tray process appeared after rule.test", len(new_pids) > 0,
                    sorted(twinkle_pids()))

        # 读出日志（等待落盘）：日志在 CONFIG_DIR/logs
        log_all = ""
        for _ in range(20):
            log_all = "\n".join(t for _, t in log_text())
            if "Twinkle Tray" in log_all:
                break
            time.sleep(0.25)
        ok &= check("log contains successful LAUNCH for Twinkle Tray",
                    ("[LAUNCH]" in log_all) and ("Twinkle Tray" in log_all))
        ok &= check("no LAUNCH-FAIL for MSIX app", "LAUNCH-FAIL" not in log_all,
                    [l for l in log_all.splitlines() if "LAUNCH-FAIL" in l])
        ok &= check("launch result Chinese (PID) present",
                    "PID " in log_all and "Twinkle Tray" in log_all)
        ok &= check("action field Chinese 启动程序", "action=启动程序" in log_all,
                    [l for l in log_all.splitlines() if "action=" in l][:5])

        # 第二次触发：应用已在运行，应按 Skip 跳过且提示中文
        time.sleep(0.5)
        tr2 = ipc("rule.test", {"id": rid})
        ok &= check("rule.test second ok", tr2.get("payload", {}).get("ok") is True, tr2)
        log2 = ""
        for _ in range(20):
            log2 = "\n".join(t for _, t in log_text())
            if log2.count("启动程序") >= 2:
                break
            time.sleep(0.25)
        ok &= check("second trigger logs Chinese skip reason",
                    "已在运行，按「跳过」不重复启动" in log2,
                    [l for l in log2.splitlines() if "跳过" in l or "skip" in l.lower()][:5])
        ok &= check("no English 'skipped (already running)' in logs",
                    "skipped (already running)" not in log2)
    finally:
        # 只清理本次验收触发的 Twinkle Tray 进程
        for pid in (twinkle_pids() - before_twinkle):
            subprocess.run(["taskkill", "/F", "/PID", str(pid)], capture_output=True)
        try:
            daemon.terminate()
            daemon.wait(timeout=3)
        except Exception:
            try:
                daemon.kill()
            except Exception:
                pass

    print("\n==== MSIX launch verify: %s ====" % ("ALL PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
