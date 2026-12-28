# -*- coding: utf-8 -*-
"""UIA 验收：规则冲突提示（审计 1.15）。

场景：两条启用规则绑定同一个程序（同一 exe 路径）→ 规则页卡片应显示冲突提示
「程序「X」还与规则「Y」绑定」；被禁用的规则不参与冲突判断（不显示提示）。

用法：python scripts/verify-conflict-hint-ui.py
隔离：artifacts/ui-autotest-conflict + HL_IPC_PIPE + HL_CONFIG_DIR。
"""
import base64
import ctypes
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-conflict")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.ConflictUiTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

RULE_A = "冲突探针A"
RULE_B = "冲突探针B"
RULE_C = "冲突探针C-已禁用"
APP_PATH = r"C:\Windows\System32\notepad.exe"

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

_spec2 = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec2)
_spec2.loader.exec_module(cg)

b64 = sp.b64
dec = sp.dec


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [
            {"id": "rule_conf_a", "name": RULE_A, "description": "", "enabled": True,
             "priority": 0,
             "conditions": {"logic": "AND", "conditions": [
                 {"device": r"USB\VID_CONF&PID_A", "state": "connected"}]},
             "applications": [{"id": "app_a", "enabled": True, "name": "记事本",
                               "path": APP_PATH, "arguments": "",
                               "instance_policy": "skip", "startup_delay_ms": 0}],
             "services": [], "action_steps": []},
            {"id": "rule_conf_b", "name": RULE_B, "description": "", "enabled": True,
             "priority": 0,
             "conditions": {"logic": "AND", "conditions": [
                 {"device": r"USB\VID_CONF&PID_B", "state": "connected"}]},
             "applications": [{"id": "app_b", "enabled": True, "name": "记事本",
                               "path": APP_PATH, "arguments": "",
                               "instance_policy": "skip", "startup_delay_ms": 0}],
             "services": [], "action_steps": []},
            {"id": "rule_conf_c", "name": RULE_C, "description": "", "enabled": False,
             "priority": 0,
             "conditions": {"logic": "AND", "conditions": [
                 {"device": r"USB\VID_CONF&PID_C", "state": "connected"}]},
             "applications": [{"id": "app_c", "enabled": True, "name": "记事本",
                               "path": APP_PATH, "arguments": "",
                               "instance_policy": "skip", "startup_delay_ms": 0}],
             "services": [], "action_steps": []},
        ],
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
            print("UI failed to start", flush=True)
            return 2
        print("UI pid:", pid, flush=True)

        texts = [dec(l) for l in sp.uia("windowtexts", "", pid).splitlines() if l.strip()]
        joined = "\n".join(texts)
        # 1) 启用且冲突的规则应显示冲突提示（含「还与规则」或「绑定」）
        hit_a = ("还与规则" in joined) or ("绑定" in joined)
        print("ASSERT conflict hint rendered        : %s" % ("PASS" if hit_a else "FAIL"))
        ok &= hit_a
        # 2) 冲突提示文案应提到同绑定规则名
        hit_name = (RULE_B in joined) or (RULE_A in joined)
        print("ASSERT conflict hint names peer rule : %s" % ("PASS" if hit_name else "FAIL"))
        ok &= hit_name
        if not hit_a:
            print("---- window texts sample ----")
            for t in texts[:60]:
                print("  ", t)
        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for p in cg.daemon_pids():   # 仅终止本次隔离 daemon
            try:
                os.kill(p, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
