# -*- coding: utf-8 -*-
"""UIA 验收：设备类型专有条件 + 「自动创建规则 → 更多 → 编辑」卡死回归。

覆盖：
  A. 设备页对「有线网络」设备点「基于此设备自动生成规则」-> 规则编辑器 ->
     条件行「更多 → 编辑」不卡死（菜单点击有超时保护），专有设置预填为「有线网卡：已连接」；
  B. 把链路改为「未连接」并保存，条件列表摘要随之更新；
  C. 新建「无线网络：断开指定 SSID」条件（指定 SSID + 精确模式）并保存；
  D. 新建「显示器：接入数量 > 2」条件并保存；
  E. 保存整条规则后，IPC rule.get_list 中三个条件分别带 specific_kind=1/2/3 及对应参数。

用法：python scripts/verify-specific-conditions.py
隔离：artifacts/ui-autotest-specific + HL_IPC_PIPE，只清理本次启动的进程。
"""
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-specific")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.SpecificTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
RULE_NAME = "UIA专有条件规则"

import importlib.util
_spec = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(cg)

b64 = cg.b64
dec = cg.dec
check = cg.check
pids_of = cg.pids_of
daemon_pids = cg.daemon_pids
cg.PIPE = PIPE   # cg.ipc 使用模块级 PIPE，切到本脚本的隔离管道

EXTRA_ACTIONS = r"""
  'devmenu' {
    # arg = "base64(行类型文本)|base64(菜单项名)"；中文一律 base64 传递，避免 PowerShell 命令行编码乱码
    $parts = $arg.Split('|', 2)
    $e = FindById 'DeviceCards'
    if ($null -eq $e) { Write-Output 'NOLIST'; exit 0 }
    $items = Descendants $e
    $rows = @()
    for ($i = 0; $i -lt $items.Count; $i++) {
      if ($items.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) { $rows += $items.Item($i) }
    }
    $tc = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Text)
    $want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($parts[0]))
    $target = $null
    for ($i = 0; $i -lt $rows.Count; $i++) {
      $tx = $rows[$i].FindAll([System.Windows.Automation.TreeScope]::Descendants, $tc)
      $text = ($tx | ForEach-Object { $_.Current.Name }) -join ' '
      if ($text.Contains($want)) { $target = $rows[$i]; break }
    }
    if ($null -eq $target) {
      Write-Output ('NOWired:' + $rows.Count); exit 0
    }
    $kids = Descendants $target
    $btn = $null
    for ($i = 0; $i -lt $kids.Count; $i++) {
      if ($kids.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::Button) { $btn = $kids.Item($i); break }
    }
    if ($null -eq $btn) { Write-Output 'NOBTN'; exit 0 }
    try { $btn.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke() }
    catch { Write-Output ('OPENERR:' + $_.Exception.Message); exit 0 }
    $wantName = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($parts[1]))
    $hit = $null
    for ($try = 0; $try -lt 8; $try++) {
      Start-Sleep -Milliseconds 300
      $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
          (New-Object System.Windows.Automation.PropertyCondition(
              [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
              [System.Windows.Automation.ControlType]::MenuItem)))
      for ($i = 0; $i -lt $mi.Count; $i++) {
        if ($mi.Item($i).Current.Name -eq $wantName) { $hit = $mi.Item($i); break }
      }
      if ($null -ne $hit) { break }
    }
    if ($null -eq $hit) {
      $names = ($mi | ForEach-Object { B64 $_.Current.Name }) -join ','
      Write-Output ('NOITEM:' + $mi.Count + '|' + $names); exit 0
    }
    try { $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'devrows' {
    # 列出 DeviceCards 每行的 UIA Name（base64），用于定位有线网卡行
    $e = FindById 'DeviceCards'
    if ($null -eq $e) { Write-Output 'NOLIST'; exit 0 }
    $items = Descendants $e
    for ($i = 0; $i -lt $items.Count; $i++) {
      if ($items.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) {
        Write-Output (B64 $items.Item($i).Current.Name)
      }
    }
  }
  'visible' {
    # arg = AutomationId；返回控件是否在可视树中
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NO'; exit 0 }
    Write-Output $(if ($e.Current.IsOffscreen) { 'NO' } else { 'YES' })
  }
  'expand' {
    # arg = AutomationId；通过 ExpandCollapsePattern 展开「高级设置」Expander
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern).Expand()
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
"""

_head, _ = cg.ACTION_SCRIPT.rsplit("}", 1)
ACTION_SCRIPT = _head + EXTRA_ACTIONS + "\n}\n"


def uia(action, arg="", pid=None, timeout=25):
    pid = pid or pids_of("PlugOrbit")
    if not pid:
        return "UIDEAD"
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(pid)
    env["HL_UIA_ACTION"] = action
    env["HL_UIA_ARG"] = str(arg)
    try:
        r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                            "-Command", ACTION_SCRIPT], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", env=env, timeout=timeout)
    except subprocess.TimeoutExpired:
        return "TIMEOUT"
    return (r.stdout or "").strip()


def info(ctrl):
    r = uia("info", ctrl)
    if r in ("NOTFOUND", "UIDEAD", "TIMEOUT", ""):
        return None
    en = r.split("EN=")[1].split(" ")[0] == "True"
    vis = r.split("VIS=")[1].split(" ")[0] == "True"
    name = dec(r.split("NAME=")[1].split(" SEL=")[0])
    sel = dec(r.split("SEL=")[1])
    return {"enabled": en, "visible": vis, "name": name, "sel": sel}


def rows():
    return [dec(l) for l in uia("rows", "ConditionTree").splitlines() if l.strip()]


def ipc(mtype, payload=None):
    return cg.ipc(mtype, payload)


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
    env["HL_UI_PAGE"] = "DevicePage"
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
        print("  isolated UI pid=%s" % pid, flush=True)

        print("--- A. 有线网卡自动创建规则 -> 更多 -> 编辑（卡死回归）---", flush=True)
        r = uia("devmenu", b64("有线网络") + "|" + b64("基于此设备自动生成规则"), pid, timeout=30)
        print("  devmenu:", r, flush=True)
        ok &= check("auto-created rule opened editor", r == "OK", r)
        time.sleep(1.5)
        r1 = rows()
        print("  initial rows:", repr(r1), flush=True)
        ok &= check("auto-created wired rule prefilled with link connected",
                    len(r1) == 1 and "有线网卡已连接" in r1[0], repr(r1))
        edit = uia("rowmenu", "ConditionTree|0|" + b64("编辑"), pid, timeout=30)
        print("  rowmenu 编辑:", edit, flush=True)
        ok &= check("row menu 编辑 did not hang", edit == "OK", edit)
        time.sleep(1.0)
        print("  expand ExpCondAdvancedAttr:", uia("expand", "ExpCondAdvancedAttr", pid), flush=True)
        time.sleep(0.5)
        sk = info("CmbSpecificKind")
        lk = info("CmbLinkState")
        ok &= check("link edit panel visible", lk is not None and lk["visible"], repr(lk))
        ok &= check("specific kind restored to wired link",
                    sk is not None and sk["sel"] == "有线网卡：连接 / 未连接", repr(sk))
        ok &= check("link state restored to connected",
                    lk is not None and lk["sel"] == "已连接", repr(lk))

        print("--- B. 改为「未连接」并保存 ---", flush=True)
        cp = uia("combo_pick", "CmbLinkState|" + b64("未连接"), pid)
        print("  pick CmbLinkState=未连接:", cp, flush=True)
        ok &= check("link state changed to 未连接", cp == "OK", cp)
        time.sleep(0.4)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(1.0)
        r2 = rows()
        ok &= check("condition summary reflects 有线网卡未连接",
                    len(r2) == 1 and "有线网卡未连接" in r2[0], repr(r2))

        print("--- C. 新建 WiFi「断开指定 SSID」条件 ---", flush=True)
        print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf", pid), flush=True)
        time.sleep(0.8)
        rc = uia("combo_pick", "CmbMatchKind|" + b64("按属性匹配"), pid)
        print("  pick CmbMatchKind=按属性匹配:", rc, flush=True)
        ok &= check("switch to attribute match", rc == "OK", rc)
        time.sleep(0.4)
        print("  expand ExpCondAdvancedAttr:", uia("expand", "ExpCondAdvancedAttr", pid), flush=True)
        time.sleep(0.5)
        for c, v in [("CmbCategory", "网络"), ("CmbSubType", "无线网络"),
                     ("CmbSpecificKind", "无线网络：SSID 连接 / 断开"),
                     ("CmbWifiMode", "断开指定 SSID（当前未连接）"),
                     ("CmbSsidMode", "精确")]:
            rc = uia("combo_pick", c + "|" + b64(v), pid)
            print("  pick %s=%s: %s" % (c, v, rc), flush=True)
            ok &= check("pick " + c, rc == "OK", rc)
            time.sleep(0.3)
        print("  set TxtSsid=OfficeWiFi:", uia("text", "TxtSsid=OfficeWiFi", pid), flush=True)
        time.sleep(0.3)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(1.0)
        r3 = rows()
        ok &= check("wifi SSID condition added",
                    len(r3) == 2 and "断开 SSID =OfficeWiFi" in r3[1], repr(r3))

        print("--- D. 新建显示器「接入数量 > 2」条件 ---", flush=True)
        print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf", pid), flush=True)
        time.sleep(0.8)
        rc = uia("combo_pick", "CmbMatchKind|" + b64("按属性匹配"), pid)
        print("  pick CmbMatchKind=按属性匹配:", rc, flush=True)
        ok &= check("switch to attribute match", rc == "OK", rc)
        time.sleep(0.4)
        print("  expand ExpCondAdvancedAttr:", uia("expand", "ExpCondAdvancedAttr", pid), flush=True)
        time.sleep(0.5)
        for c, v in [("CmbCategory", "显示器"),
                     ("CmbSpecificKind", "同类设备接入数量"),
                     ("CmbCountOp", "大于")]:
            rc = uia("combo_pick", c + "|" + b64(v), pid)
            print("  pick %s=%s: %s" % (c, v, rc), flush=True)
            ok &= check("pick " + c, rc == "OK", rc)
            time.sleep(0.3)
        print("  set TxtCountValue=2:", uia("text", "TxtCountValue=2", pid), flush=True)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(1.0)
        r4 = rows()
        ok &= check("display count condition added",
                    len(r4) == 3 and "接入数量 > 2" in r4[2], repr(r4))

        print("--- E. 保存规则并检查 JSON ---", flush=True)
        print("  set TxtName:", uia("text", "TxtName=" + RULE_NAME, pid), flush=True)
        print("  editor_nav 1:", uia("editor_nav", 1, pid), flush=True)
        time.sleep(0.6)
        print("  invoke BtnAppAdd:", uia("invoke", "BtnAppAdd", pid), flush=True)
        time.sleep(0.8)
        print("  set TxtAppName:", uia("text", "TxtAppName=notepad", pid), flush=True)
        print("  set TxtAppPath:", uia("text", r"TxtAppPath=C:\Windows\System32\notepad.exe", pid), flush=True)
        print("  invoke BtnAppSave:", uia("invoke", "BtnAppSave", pid), flush=True)
        time.sleep(1.0)
        print("  invoke BtnSave:", uia("invoke", "BtnSave", pid), flush=True)
        time.sleep(1.8)

        rule = None
        for r in ipc("rule.get_list").get("payload", {}).get("rules", []):
            if r.get("name") == RULE_NAME:
                rule = r
                break
        ok &= check("saved rule found via IPC", rule is not None)
        if rule is not None:
            children = rule.get("conditions", {}).get("conditions", [])
            print("  children:", repr(children), flush=True)
            ok &= check("3 conditions saved", len(children) == 3, repr(children))
            if len(children) == 3:
                c0, c1, c2 = children
                ok &= check("wired link JSON specific_kind=1 link_connected=false",
                            c0.get("specific_kind") == 1 and c0.get("link_connected") is False,
                            repr(c0))
                ok &= check("wifi JSON specific_kind=2 wifi_mode=1 ssid=OfficeWiFi(exact)",
                            c1.get("specific_kind") == 2 and c1.get("wifi_mode") == 1 and
                            c1.get("ssid", {}).get("pattern") == "OfficeWiFi" and
                            c1.get("ssid", {}).get("mode") == "exact", repr(c1))
                ok &= check("display JSON specific_kind=3 count_op=1 count_value=2",
                            c2.get("specific_kind") == 3 and c2.get("count_op") == 1 and
                            c2.get("count_value") == 2, repr(c2))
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
