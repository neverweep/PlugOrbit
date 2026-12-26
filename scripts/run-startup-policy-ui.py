# -*- coding: utf-8 -*-
"""驱动脚本：隔离配置启动 UI（停在规则编辑器条件列表页）后执行启动策略 UIA 验收。"""
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-policy")
CONFIG_DIR = os.path.join(PROFILE, "config")
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")


def kill_pid(pid):
    if not pid:
        return
    subprocess.run(["taskkill", "/F", "/PID", str(pid)],
                   capture_output=True, text=True, errors="replace")


def prepare_profile():
    if os.path.exists(PROFILE):
        shutil.rmtree(PROFILE)
    os.makedirs(CONFIG_DIR)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    # 故意保留旧配置残键 check_devices_on_start=false：按方案 B 应被忽略，
    # daemon 启动仍扫描建基线（verify-startup-policy-ui.py D 段据此断言）。
    cfg.setdefault("settings", {})["check_devices_on_start"] = False
    cfg["rules"] = []
    cfg["device_meta"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False, indent=2)


def pids_of(name):
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + name, "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower():
            try:
                return int(parts[1])
            except ValueError:
                pass
    return None


def main():
    # 绝不按镜像名 taskkill 用户进程：只在实际没有真机进程时启动，
    # 结束后仅清理本次会话启动的 UI 与其拉起的 daemon（见 finally）。
    if pids_of("PlugOrbit.exe") or pids_of("PlugOrbit.Daemon.exe"):
        print("检测到已有 PlugOrbit 进程，为避免影响真机，本脚本拒绝启动。")
        return 2
    prepare_profile()
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_UI_PAGE"] = "RulePage"
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        # 等待 UI 与 daemon
        for _ in range(40):
            if pids_of("PlugOrbit.exe") and pids_of("PlugOrbit.Daemon.exe"):
                break
            time.sleep(0.5)
        time.sleep(6)

        # 通过 UIA 点「新建规则」进入规则编辑器
        import importlib.util
        spec = importlib.util.spec_from_file_location("v", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        print("invoke BtnNew:", mod.uia("invoke", "BtnNew"), flush=True)
        time.sleep(1.5)
        print("cond list has BtnAddLeaf:", mod.uia("has", "BtnAddLeaf"), flush=True)
        # 进入「新建条件」编辑页，验收 A 段的面板切换
        print("invoke BtnAddLeaf:", mod.uia("invoke", "BtnAddLeaf"), flush=True)
        time.sleep(0.8)

        # 执行验收脚本
        r = subprocess.run([sys.executable, os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py")])
        return r.returncode
    finally:
        kill_pid(pids_of("PlugOrbit.Daemon.exe"))
        kill_pid(ui.pid)
        time.sleep(0.8)


if __name__ == "__main__":
    sys.exit(main())
