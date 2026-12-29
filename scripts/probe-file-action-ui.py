# -*- coding: utf-8 -*-
"""UIA 验收：文件操作动作表单（第 7 轮，审计 1.10）。

流程：隔离启动 UI（RulePage）→ 新建规则 → 动作链页签 → 新建步骤 → 选「文件操作」
  → 断言表单控件齐全 → 填源/目标路径 → 提交步骤 → 断言列表摘要 → 保存规则
  → 断言 rules.json 中 action_steps 的 file_operation 字段完整。
用法：python scripts/probe-file-action-ui.py
隔离：artifacts/probe-file-action-ui + HL_IPC_PIPE，只清理本次启动的进程。
"""
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "probe-file-action-ui")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.FileActionUITest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
RULE_NAME = "UIA-文件操作动作"

_spec = importlib.util.spec_from_file_location(
    "v12", os.path.join(ROOT, "scripts", "verify-v12-features.py"))
v12 = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(v12)

uia, info, has_ctrl, wait_ctrl, rows_of, b64, dec, check = (
    v12.uia, v12.info, v12.has_ctrl, v12.wait_ctrl, v12.rows_of,
    v12.b64, v12.dec, v12.check)
pids_of, daemon_pids = v12.pids_of, v12.daemon_pids

# 覆盖 v12 脚本的 PIPE 以便 ipc() 指向隔离管道
v12.PIPE = PIPE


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
            print("UI failed to start", flush=True)
            return 2
        print("  isolated UI pid=%s daemon=%s" % (pid, sorted(daemon_pids() - before_daemons)), flush=True)

        print("  invoke BtnNew:", uia("invoke", "BtnNew", pid), flush=True)
        ok &= wait_ctrl("BtnSave", 10)
        # 保存规则要求至少一个触发条件：先建一个进程事件源条件
        print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf", pid), flush=True)
        ok &= wait_ctrl("BtnCondSave", 8)
        r = uia("combo_pick", "CmbMatchKind|" + b64("事件源（进程/窗口/定时）"), pid)
        ok &= check("switch match kind to source", r == "OK", r)
        r = uia("text", "TxtSourceProcess=chrome.exe", pid)
        ok &= check("fill process name", r == "OK", r)
        r = uia("combo_pick", "CmbSourceProcessEvent|" + b64("未运行"), pid)
        ok &= check("pick process event", r == "OK", r)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(0.8)
        print("  editor_nav 3 (actions):", uia("editor_nav", 3, pid), flush=True)
        time.sleep(0.8)
        print("  invoke BtnActionAdd:", uia("invoke", "BtnActionAdd", pid), flush=True)
        ok &= wait_ctrl("CmbActionKind", 8)
        r = uia("combo_pick", "CmbActionKind|" + b64("文件操作"), pid)
        ok &= check("pick File operation kind", r == "OK", r)
        time.sleep(0.5)

        for ctrl in ("CmbActionFileOp", "TxtActionFileSource", "TxtActionFileDestination",
                     "ChkActionFileOverwrite", "ChkActionFileCreateDirs", "ChkActionFileAsk"):
            hit = has_ctrl(ctrl)
            ok &= check("form control " + ctrl, hit, "visible=%s" % hit)

        r = uia("combo_pick", "CmbActionFileOp|" + b64("复制目录（递归）"), pid)
        ok &= check("pick Copy directory", r == "OK", r)
        src = os.path.join(PROFILE, "src")
        dst = os.path.join(PROFILE, "dst")
        r1 = uia("text", "TxtActionFileSource=" + src, pid)
        r2 = uia("text", "TxtActionFileDestination=" + dst, pid)
        ok &= check("fill source/destination", r1 == "OK" and r2 == "OK", r1 + "|" + r2)
        r = uia("toggle", "ChkActionFileOverwrite=on", pid)
        ok &= check("toggle overwrite", r == "OK:On", r)

        print("  ensure ChkActionEnabled=on:", uia("toggle", "ChkActionEnabled=on", pid), flush=True)
        print("  invoke BtnActionSave:", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.8)
        rows = rows_of("ActionList")
        print("  action rows:", rows, flush=True)
        ok &= check("action row shows copy-directory summary",
                    any("复制目录" in s and "dst" in s for s in rows), repr(rows))

        # 规则名称
        r = uia("text", "TxtName=" + RULE_NAME, pid)
        ok &= check("set rule name", r == "OK", r)
        print("  invoke BtnSave:", uia("invoke", "BtnSave", pid), flush=True)
        time.sleep(0.7)
        print("  toast right after save:", uia("info2", "ToastText", pid),
              "| still editor:", has_ctrl("BtnSave"), flush=True)
        rules = []
        for _ in range(20):
            time.sleep(0.5)
            try:
                rules = [x for x in v12.ipc("rule.get_list").get("payload", {}).get("rules", [])
                         if x.get("name") == RULE_NAME]
            except Exception:
                continue
            if rules:
                break
        if not rules:
            print("  toast:", uia("info2", "ToastText", pid), flush=True)
        ok &= check("rule saved (IPC)", len(rules) == 1, "count=%d" % len(rules))
        if rules:
            steps = rules[0].get("action_steps", [])
            ok &= check("one step saved", len(steps) == 1, repr(steps))
            if steps:
                s = steps[0]
                ok &= check("step JSON kind/op/fields",
                            s.get("kind") == "file_operation" and s.get("file_op") == 1
                            and s.get("file_source") == src and s.get("file_destination") == dst
                            and s.get("file_overwrite") is True,
                            repr(s))
        time.sleep(1.0)
        with open(os.path.join(CONFIG_DIR, "rules.json"), encoding="utf-8") as f:
            saved = json.load(f)
        disk = [x for x in saved.get("rules", []) if x.get("name") == RULE_NAME]
        ok &= check("rule persisted to rules.json", len(disk) == 1, "count=%d" % len(disk))
    finally:
        try:
            v12.ipc("system.quit")
        except Exception:
            pass
        time.sleep(1.0)
        for p in pids_of("PlugOrbit") or []:
            try:
                subprocess.run(["taskkill", "/F", "/PID", str(p)], capture_output=True)
            except Exception:
                pass
        for p in daemon_pids() - before_daemons:
            try:
                subprocess.run(["taskkill", "/F", "/PID", str(p)], capture_output=True)
            except Exception:
                pass

    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
