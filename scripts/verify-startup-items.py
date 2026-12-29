# -*- coding: utf-8 -*-
"""UIA 验收：MSIX 应用自启动（StartupTask）能被「从启动项导入」扫描到。

背景：Twinkle Tray 是 Store/MSIX 打包应用，自启动走 windows.startupTask，
既不写 Run 键也不放启动文件夹，旧扫描完全看不到它。

用法：python scripts/verify-startup-items.py
隔离：artifacts/ui-autotest-startupitems + HL_IPC_PIPE，只清理本次启动的进程。
"""
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-startupitems")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.StartupItemsTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

import importlib.util
_spec = importlib.util.spec_from_file_location(
    "v", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
v = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(v)

check = v.check
pids_of = v.pids_of
daemon_pids = v.daemon_pids
uia = v.uia
dec = v.dec


def all_names():
    return [dec(line) for line in uia("allnames").splitlines() if line.strip()]


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = []
    cfg["device_meta"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    before_daemons = daemon_pids()
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    ok = True
    try:
        for _ in range(40):
            if pids_of("PlugOrbit") and (daemon_pids() - before_daemons):
                break
            time.sleep(0.5)
        time.sleep(5)
        pid = pids_of("PlugOrbit")
        if not pid:
            print("UI failed to start")
            return 2

        print("  invoke BtnNew:", uia("invoke", "BtnNew", pid))
        time.sleep(1.2)
        print("  editor_nav 1:", uia("editor_nav", 1, pid))
        time.sleep(0.6)
        print("  invoke BtnChainAdd:", uia("invoke", "BtnChainAdd", pid)); time.sleep(0.8)
        print("  menuclick BtnAppImport:", uia("menuclick", "id:BtnAppImport", pid))
        time.sleep(3.0)   # PackageManager 枚举 + 解析全部 manifest

        names = all_names()
        twinkle = [n for n in names if "Twinkle Tray" in n]
        msix_loc = [n for n in names if "MSIX 应用自启动" in n]
        exe_hit = [n for n in names if "Twinkle Tray.exe" in n]
        print("  Twinkle Tray entries:", repr(twinkle[:5]), flush=True)
        print("  MSIX location entries:", repr(msix_loc[:3]), flush=True)
        ok &= check("Twinkle Tray appears in startup import dialog", len(twinkle) > 0)
        ok &= check("MSIX StartupTask location is explained", len(msix_loc) > 0)
        ok &= check("resolved exe path points to Twinkle Tray.exe", len(exe_hit) > 0)
        ok &= check("Run keys still listed alongside MSIX",
                    any("Stream Deck" in n or "OneDrive" in n for n in names))
    finally:
        for d in (daemon_pids() - before_daemons):
            subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)
        subprocess.run(["taskkill", "/F", "/PID", str(ui.pid)], capture_output=True)
        time.sleep(0.5)
        shutil.rmtree(PROFILE, ignore_errors=True)

    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
