# -*- coding: utf-8 -*-
"""UIA 验收：主要界面显示友好设备名，ToolTip/HelpText 显示实际设备名（原始 DeviceId）。

覆盖：
  A. 规则页卡片：触发摘要显示友好名，ToolTip/HelpText 含实际 DeviceId；
  B. 规则编辑器条件列表：行文本显示友好名，ToolTip/HelpText 含实际 DeviceId；
  C. 条件编辑页 CmbDevice：ToolTip/HelpText 为实际 DeviceId；
     保存条件 + 整条规则后 rules.json 的 device 字段保持原始 Id（友好名不写回配置）；
  D. 设备页与概览页：设备名称显示友好名，ToolTip/HelpText 为实际 DeviceId。

说明：WinUI 3 的 ToolTipService.ToolTip 同步映射到 AutomationProperties.HelpText，
故 UIA 可直接断言悬停文案；AutoSuggestBox 的文本不暴露到 UIA，输入框友好名由
check_editor_layout.py 静态守卫与目视截图共同验收。

隔离档案：artifacts/ui-autotest-friendly-names + HL_IPC_PIPE，只清理本次启动的进程。
用法：python scripts/verify-friendly-device-names.py
"""
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-friendly-names")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.FriendlyNames"
UI_EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
DAEMON_EXE = r"D:/Program Files/PlugOrbit/PlugOrbit.Daemon.exe"
REAL_CONFIG = r"D:/Program Files/PlugOrbit/config/rules.json"

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

_spec_cg = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec_cg)
_spec_cg.loader.exec_module(cg)

b64 = sp.b64
dec = sp.dec
check = sp.check

EXTRA = r"""
  'helptext' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    Write-Output (B64 $e.Current.HelpText)
  }
  'rowtips' {
    # arg = ListId；输出每行 Text 元素的 Name|HelpText（base64）
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $items = $e.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::ListItem)))
    $tc = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Text)
    for ($i = 0; $i -lt $items.Count; $i++) {
      $tx = $items.Item($i).FindAll([System.Windows.Automation.TreeScope]::Descendants, $tc)
      for ($j = 0; $j -lt $tx.Count; $j++) {
        $n = $tx.Item($j).Current.Name
        $h = $tx.Item($j).Current.HelpText
        if ($n -or $h) { Write-Output ((B64 $n) + '|' + (B64 $h)) }
      }
      Write-Output '--ROW--'
    }
  }
  'helptexts' {
    # 列出本进程窗口内所有非空 HelpText（去重）
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        [System.Windows.Automation.Condition]::TrueCondition)
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    for ($i = 0; $i -lt $all.Count; $i++) {
      $h = $all.Item($i).Current.HelpText
      if ($h -and $seen.Add($h)) { Write-Output (B64 $h) }
    }
  }
  'rule_edit_by_name' {
    $name = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($arg))
    $items = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::ListItem)))
    $tc = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Text)
    for ($i = 0; $i -lt $items.Count; $i++) {
      $tx = $items.Item($i).FindAll([System.Windows.Automation.TreeScope]::Descendants, $tc)
      $t = ($tx | ForEach-Object { $_.Current.Name }) -join ' | '
      if ($t -and $t.Contains($name)) {
        $btns = $items.Item($i).FindAll([System.Windows.Automation.TreeScope]::Descendants,
          (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::Button)))
        for ($j = 0; $j -lt $btns.Count; $j++) {
          if ($btns.Item($j).Current.Name -eq '编辑') {
            try { $btns.Item($j).GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
            catch { Write-Output ('ERR:' + $_.Exception.Message) }
            exit 0
          }
        }
      }
    }
    Write-Output 'NOTFOUND'
  }
"""
ACTION_SCRIPT = sp.ACTION_SCRIPT.replace(
    "switch ($act) {\n", "switch ($act) {\n" + cg.EXTRA_ACTIONS + "\n" + EXTRA + "\n", 1)
UI_PID = [0]

DISPLAY_ID = "DISPLAY\\\\\\.\\DISPLAY6\\Monitor0"
DISPLAY_NAME = "ROG STRIX XG27UCGR"


def pids_of(name):
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + name + ".exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    found = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower() + ".exe":
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found


def uia(action, arg=""):
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(UI_PID[0])
    env["HL_UIA_ACTION"] = action
    env["HL_UIA_ARG"] = str(arg)
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", ACTION_SCRIPT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=env)
    return (r.stdout or "").strip()


def helptext(ctrl):
    r = uia("helptext", ctrl)
    return "" if r in ("NOTFOUND", "") else dec(r)


def helptexts():
    return [dec(x) for x in uia("helptexts").splitlines() if x.strip()]


def rowtips(list_id):
    out = []
    for line in uia("rowtips", list_id).splitlines():
        if line == "--ROW--":
            out.append([])
        elif "|" in line:
            n, h = line.split("|", 1)
            (out[-1] if out else out.append([]) or out[-1]).append((dec(n), dec(h)))
    return out


def start_isolated():
    os.makedirs(CONFIG_DIR, exist_ok=True)
    shutil.copyfile(REAL_CONFIG, os.path.join(CONFIG_DIR, "rules.json"))
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    daemon = subprocess.Popen([DAEMON_EXE], env=env)
    time.sleep(2.5)
    ui = subprocess.Popen([UI_EXE], env=env)
    return daemon, ui


def main():
    global UI_PID
    daemon = ui = None
    ok = True
    try:
        daemon, ui = start_isolated()
        UI_PID = [ui.pid]
        time.sleep(4.0)   # 等设备快照同步到 UI
        print("isolated UI pid:", ui.pid, "daemon pid:", daemon.pid, flush=True)

        print("--- A. 规则页：触发摘要主显友好名、ToolTip 显示实际 DeviceId ---", flush=True)
        uia("mainnav", 2)
        time.sleep(1.5)
        texts = [dec(x) for x in uia("windowtexts").splitlines() if x.strip()]
        ok &= check("rule card shows friendly name and hides raw DISPLAY Id",
                    any(DISPLAY_NAME in t for t in texts) and
                    not any(DISPLAY_ID in t for t in texts))
        tips = helptexts()
        ok &= check("rule card ToolTip/HelpText exposes real DeviceId",
                    any(DISPLAY_ID in t for t in tips), repr(tips[:4]))

        print("--- B. 规则编辑器条件列表：行主显友好名、ToolTip 实际 DeviceId ---", flush=True)
        print("  rule_edit_by_name 多显示器:", uia("rule_edit_by_name", b64("多显示器")))
        time.sleep(1.5)
        rows = rowtips("ConditionTree")
        flat = [(n, h) for row in rows for n, h in row]
        ok &= check("condition list row shows friendly name",
                    any(DISPLAY_NAME in n for n, _ in flat) and
                    not any(DISPLAY_ID in n for n, _ in flat), repr(flat[:4]))
        ok &= check("condition list row ToolTip carries real DeviceId",
                    any(DISPLAY_ID in h for _, h in flat), repr(flat[:4]))

        print("--- C. 条件编辑页：CmbDevice ToolTip 实际 Id，保存不失真 ---", flush=True)
        idx = next((i for i, row in enumerate(rows)
                    if any(DISPLAY_NAME in n for n, _ in row)), -1)
        ok &= check("located display condition row", idx >= 0, "idx=%d" % idx)
        if idx >= 0:
            for _ in range(3):
                uia("focus")
                uia("rowmenu", "ConditionTree|%d|%s" % (idx, b64("编辑")))
                time.sleep(1.2)
                if uia("has", "CmbDevice") == "YES":
                    break
            cmb_tip = helptext("CmbDevice")
            ok &= check("CmbDevice ToolTip/HelpText shows real DeviceId",
                        DISPLAY_ID in cmb_tip, repr(cmb_tip))
            uia("invoke", "BtnCondSave")
            time.sleep(1.0)
            uia("invoke", "BtnSave")
            time.sleep(1.5)
            cfg = json.loads(open(os.path.join(CONFIG_DIR, "rules.json"),
                                  encoding="utf-8-sig").read())
            ids = []
            def walk(g):
                for n in g.get("conditions", []):
                    if "group" in n:
                        walk(n["group"])
                    elif n.get("device"):
                        ids.append(n["device"])
            for r in cfg.get("rules", []):
                walk(r.get("conditions", {}))
            ok &= check("saved rules.json still holds original DeviceIds",
                        DISPLAY_ID in ids and DISPLAY_NAME not in ids, repr(ids))

        print("--- D. 设备页与概览页：友好名主显 + ToolTip 实际 Id ---", flush=True)
        uia("mainnav", 1)
        time.sleep(1.2)
        d_texts = [dec(x) for x in uia("windowtexts").splitlines() if x.strip()]
        ok &= check("device page shows friendly name",
                    any(DISPLAY_NAME in t for t in d_texts))
        d_tips = helptexts()
        ok &= check("device page ToolTip/HelpText exposes real DeviceId",
                    any(DISPLAY_ID in t for t in d_tips), repr(d_tips[:4]))

        uia("mainnav", 0)
        time.sleep(1.2)
        o_tips = helptexts()
        ok &= check("overview page ToolTip/HelpText exposes real DeviceId",
                    any(DISPLAY_ID in t for t in o_tips), repr(o_tips[:4]))
    finally:
        for p in (ui, daemon):
            if p:
                try:
                    p.terminate()
                    p.wait(timeout=5)
                except Exception:
                    try:
                        p.kill()
                    except Exception:
                        pass
    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
