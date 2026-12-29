# -*- coding: utf-8 -*-
"""UIA 验收：启动项导入扫描包含任务计划程序（R8）。

路径：规则页 → 新建规则（BtnNew）→ 编辑器程序控制页（editor_nav 1）→
      点 BtnAppImport 打开启动项导入对话框 → 读对话框文本，
      断言出现「任务计划程序」来源的条目（Category=5）。

用法：python scripts/verify-startup-tasks-ui.py
隔离：artifacts/ui-autotest-startuptasks + HL_IPC_PIPE + HL_CONFIG_DIR。
"""
import importlib.util
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-startuptasks")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.StartupTasksUiTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)
_spec2 = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec2)
_spec2.loader.exec_module(cg)

dec = sp.dec


def main():
    shutil_rm = __import__("shutil").rmtree
    shutil_rm(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_st_probe", "name": "启动项探针规则", "description": "",
                   "enabled": True, "priority": 0,
                   "conditions": {"logic": "AND", "conditions": []},
                   "applications": [], "services": [], "action_steps": []}],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    ok = True
    try:
        for _ in range(40):
            if sp.pids_of("PlugOrbit"):
                break
            time.sleep(0.5)
        time.sleep(6)
        pid = sp.pids_of("PlugOrbit")
        if not pid:
            print("UI failed to start")
            return 2
        print("UI pid:", pid, flush=True)

        print("  invoke BtnNew:", sp.uia("invoke", "BtnNew", pid), flush=True)
        time.sleep(1.5)
        print("  editor_nav apps(1):", sp.uia("editor_nav", 1, pid), flush=True)
        time.sleep(1.0)
        print("  invoke BtnChainAdd:", sp.uia("invoke", "BtnChainAdd", pid), flush=True); time.sleep(0.8)
        print("  menuclick BtnAppImport:", sp.uia("menuclick", "id:BtnAppImport", pid), flush=True)
        time.sleep(3.0)

        texts = [dec(l) for l in sp.uia("windowtexts", "", pid).splitlines() if l.strip()]
        joined = "\n".join(texts)
        hit = "任务计划程序" in joined
        print("ASSERT startup import dialog lists scheduled tasks : %s" % ("PASS" if hit else "FAIL"))
        ok &= hit
        # 断言同时包含 Run 键/启动文件夹等既有类别（扫描没被破坏）
        hit_run = ("HKCU" in joined) or ("Run" in joined) or ("启动文件夹" in joined)
        print("ASSERT legacy sources still listed                    : %s" % ("PASS" if hit_run else "FAIL"))
        ok &= hit_run
        if not hit:
            print("---- texts sample ----")
            for t in texts[:40]:
                print("  ", t)
        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for p in cg.daemon_pids():
            try:
                os.kill(p, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
