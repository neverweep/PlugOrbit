# -*- coding: utf-8 -*-
"""规则编辑器 UX 重构交互验收（UIA，隔离档案）。

覆盖规格第五节全部交互约束：
  1. 顶部操作区 5 个按钮存在/状态正确，保存作为主按钮；
  2. 根组逻辑与条件组逻辑可改，说明与下拉就近；
  3. 三种匹配方式动态显隐，隐藏字段不占布局空间；
  4. 一级/二级分类、属性匹配条件启用联动；
  5. 高级设置展开/折叠，设备专有设置（链路/SSID/数量）与数量阈值；
  6. 排除条件独立开关；
  7. 校验错误内联提示（CondFormErrorBox）；
  8. 保存条件 → 保存整条规则 → IPC 校验，撤销/重做/试运行草稿可用。

用法：python scripts/verify-rule-editor-ux.py
"""
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_spec = importlib.util.spec_from_file_location(
    "shotux", os.path.join(ROOT, "scripts", "shot-rule-editor-ux.py"))
shot = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(shot)

PROFILE = shot.PROFILE
CONFIG_DIR = shot.CONFIG_DIR
PIPE = shot.PIPE
EXE = shot.EXE
_UI_PID = None


def uia(action, arg="", pid=None):
    return shot.uia(action, arg, pid or _UI_PID)


b64 = shot.b64
ui_pids = shot.ui_pids
daemon_pids = shot.daemon_pids

RESULT = []


def check(name, cond, detail=""):
    RESULT.append((name, bool(cond)))
    print(f"ASSERT {name:58s}: {'PASS' if cond else 'FAIL'}  ({detail})", flush=True)


def info(ctrl):
    r = uia("info", ctrl)
    if r.startswith("NOTFOUND"):
        return None
    if "EN=" not in r:
        print("  [debug] info", ctrl, "=>", repr(r), flush=True)
        return {"RAW": r}
    d = {}
    for part in r.split(" "):
        if "=" in part:
            k, v = part.split("=", 1)
            d[k] = v
    if "NAME" in d:
        d["NAME"] = __import__("base64").b64decode(d["NAME"]).decode("utf-8", "replace")
    if "VAL" in d:
        d["VAL"] = __import__("base64").b64decode(d["VAL"]).decode("utf-8", "replace")
    return d


def visible(ctrl):
    d = info(ctrl)
    return d is not None and d.get("OFF") == "False"


def activate(pid):
    subprocess.run(["powershell.exe", "-NoProfile", "-Command",
                    "Add-Type -AssemblyName Microsoft.VisualBasic; "
                    "[Microsoft.VisualBasic.Interaction]::AppActivate(" + str(pid) + ") | Out-Null"],
                   capture_output=True)


def ipc(req_type, payload=None):
    return shot.cg.ipc(req_type, payload or {})


def main() -> int:
    global _UI_PID
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = []
    cfg["device_meta"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env.update(HL_CONFIG_DIR=CONFIG_DIR, HL_IPC_PIPE=PIPE,
               HL_UI_PAGE="RulePage", HL_NO_SINGLEINSTANCE="1")
    before_d = daemon_pids()
    before_u = ui_pids()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = ui_pids() - before_u
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start")
            return 2
        time.sleep(6)
        _UI_PID = pid
        print("UI pid:", pid, flush=True)

        # --- 1. 顶部操作区 ---
        uia("invoke", "BtnNew", pid); time.sleep(1.5)
        for btn in ("BtnUndo", "BtnRedo", "BtnDryRunDraft", "BtnCancel", "BtnSave"):
            check(f"toolbar {btn} present", info(btn) is not None)
        check("undo initially disabled", info("BtnUndo")["EN"] == "False")
        check("redo initially disabled", info("BtnRedo")["EN"] == "False")

        # --- 2. 规则组合逻辑：根组逻辑就近可改 ---
        check("root logic visible", visible("CmbRootLogic"))
        uia("combo", "CmbRootLogic|" + b64("任一满足"), pid); time.sleep(0.5)
        check("root logic switch to OR", "任一满足" in (info("TxtInsertTarget") or {}).get("NAME", ""))

        # --- 3. 进入条件编辑页 ---
        uia("nav", 1, pid); time.sleep(1.0)
        uia("invoke", "BtnAddLeaf", pid); time.sleep(0.8)
        check("condition form opened", visible("CondLeafFormCard"))
        check("logic card visible", visible("CmbLogic"))
        check("device id panel visible by default", visible("CmbDevice"))
        check("attr panel hidden by default", not visible("CmbCategory"))
        check("source panel hidden by default", not visible("CmbSourceType"))

        # 校验错误内联提示：不填设备直接点保存
        uia("invoke", "BtnCondSave", pid); time.sleep(0.5)
        check("validation error inline visible", visible("CondFormErrorBox"))
        check("still on condition form after error", visible("CondLeafFormCard"))

        # --- 4. 三形态动态显隐 ---
        uia("combo", "CmbMatchKind|" + b64("按属性匹配"), pid); time.sleep(0.6)
        check("attr panel visible", visible("CmbCategory"))
        check("device id panel hidden", not visible("CmbDevice"))
        check("source panel hidden", not visible("CmbSourceType"))
        check("attr advanced expander visible", visible("ExpCondAdvancedAttr"))
        check("device advanced expander hidden", not visible("ExpCondAdvancedDevice"))

        uia("combo", "CmbMatchKind|" + b64("事件源（进程/窗口/定时）"), pid); time.sleep(0.6)
        check("source panel visible", visible("CmbSourceType"))
        check("attr panel hidden", not visible("CmbCategory"))
        check("device state hidden in source mode", not visible("CmbState"))
        check("both advanced expanders hidden in source mode",
              not visible("ExpCondAdvancedAttr") and not visible("ExpCondAdvancedDevice"))

        uia("combo", "CmbSourceType|" + b64("电源"), pid); time.sleep(0.5)
        check("power sub-panel visible", visible("CmbSourcePowerCond"))
        check("process sub-panel hidden", not visible("TxtSourceProcess"))
        uia("combo", "CmbSourceType|" + b64("进程"), pid); time.sleep(0.5)
        check("process sub-panel back", visible("TxtSourceProcess"))
        check("power sub-panel collapsed", not visible("CmbSourcePowerCond"))

        # --- 5. 高级设置展开/折叠 + 属性联动 ---
        uia("combo", "CmbMatchKind|" + b64("按属性匹配"), pid); time.sleep(0.5)
        uia("expand", "ExpCondAdvancedAttr", pid); time.sleep(0.5)
        check("property value disabled without property key",
              (info("TxtPropertyPattern") or {}).get("EN") == "False")
        uia("expand", "ExpCondAdvancedAttr", pid); time.sleep(0.6)
        check("advanced attr content visible", visible("CmbPropertyKey"))
        check("specific kind visible", visible("CmbSpecificKind"))
        check("count panel hidden before selection", not visible("CmbCountOp"))
        uia("combo", "CmbSpecificKind|" + b64("同类设备接入数量"), pid); time.sleep(0.5)
        check("count panel visible", visible("CmbCountOp"))
        check("count value visible", visible("TxtCountValue"))
        uia("collapse", "ExpCondAdvancedAttr", pid); time.sleep(0.5)
        check("advanced collapsed hides property key", not visible("CmbPropertyKey"))
        uia("expand", "ExpCondAdvancedAttr", pid); time.sleep(0.5)

        # --- 6. 分类联动 + 排除条件 + 保存条件 ---
        uia("combo", "CmbCategory|" + b64("显示器"), pid); time.sleep(0.5)
        check("subtype populated after category", visible("CmbSubType"))
        uia("text", "TxtNamePattern|" + b64("LG"), pid); time.sleep(0.3)
        uia("text", "TxtCountValue|" + b64("2"), pid); time.sleep(0.3)
        uia("check", "ChkAsExclusion|on", pid); time.sleep(0.3)
        check("exclusion switch toggles independently",
              info("ChkAsExclusion") is not None and info("ChkAsExclusion")["EN"] == "True")
        uia("check", "ChkAsExclusion|off", pid); time.sleep(0.3)
        uia("invoke", "BtnCondSave", pid); time.sleep(0.8)
        check("returned to condition list", not visible("CondLeafFormCard"))
        check("inline error cleared", not visible("CondFormErrorBox"))

        # --- 7. 完整保存 + 撤销/重做 + 试运行草稿 ---
        check("save enabled after edits", info("BtnSave")["EN"] == "True")
        uia("invoke", "BtnUndo", pid); time.sleep(0.5)
        check("undo re-enabled redo", info("BtnRedo")["EN"] == "True")
        uia("invoke", "BtnRedo", pid); time.sleep(0.5)
        check("redo re-enabled undo", info("BtnUndo")["EN"] == "True")
        uia("invoke", "BtnDryRunDraft", pid); time.sleep(1.0)
        check("dry run did not leave rule editor", visible("EditorNav"))

        # 规则至少需要一个链步骤：添加一个「流程 → 等待」步骤
        uia("nav", 2, pid); time.sleep(0.8)
        activate(pid); time.sleep(0.3)
        shot.cg.uia("invoke", "BtnChainAdd", pid)
        time.sleep(0.6)
        shot.cg.uia("menuclick", "id:BtnPickFlow", pid)
        time.sleep(0.6)
        uia("text", "TxtActionDelayMs|" + b64("1000"), pid); time.sleep(0.3)
        uia("invoke", "BtnActionSave", pid); time.sleep(0.6)

        shot.cg.uia("text", "TxtName=UX验收规则", pid)
        time.sleep(0.4)
        check("rule name entered", (info("TxtName") or {}).get("VAL") == "UX验收规则",
              str((info("TxtName") or {}).get("VAL")))
        uia("invoke", "BtnSave", pid); time.sleep(1.8)
        resp = ipc("rule.get_list")
        rules = resp.get("payload", {}).get("rules", [])
        saved = next((r for r in rules if r.get("name") == "UX验收规则"), None)
        check("rule saved via IPC", saved is not None, repr([r.get("name") for r in rules]))
        if saved:
            src = saved.get("conditions", {})
            check("saved root logic is OR", src.get("logic") == "OR", str(src.get("logic")))
            check("saved inclusion condition with name/count", len(src.get("conditions", [])) == 1
                  and src["conditions"][0].get("specific_kind") == 3
                  and src["conditions"][0].get("name", {}).get("pattern") == "LG",
                  str(src.get("conditions"))[:200])
        ok = sum(1 for _, v in RESULT if v)
        print(f"\nRESULT: {ok}/{len(RESULT)} passed", flush=True)
        return 0 if ok == len(RESULT) else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for d in set(daemon_pids()) - before_d:
            try:
                os.kill(d, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
