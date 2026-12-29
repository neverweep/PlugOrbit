# -*- coding: utf-8 -*-
"""UIA 验收：条件组（逻辑分组）的设置与「把设备放进条件组」的完整路径。

覆盖：
  A. 列表页直接可见/可改「根组逻辑」，并显示「新条件将加入哪里」；
  B. 新建条件组时「本组逻辑」下拉代表**新组自己的逻辑**（此前错误显示父组逻辑却写入新组）；
  C. 新建条件组保存后自动勾选，紧接着「新建条件」即落入该组；
  D. 编辑叶子时「所在组逻辑」只读展示，避免误以为改下拉会影响条件；
  E. 组行「⋯ → 在组内新建条件」可直接往组内添加设备，无需先勾选；
  F. 取消勾选组行后插入目标回到根组；保存整条规则后 JSON 里是嵌套条件组（非平铺）。

用法：python scripts/verify-condition-groups.py
隔离：自动使用 artifacts/ui-autotest-condgroups 与 HL_IPC_PIPE，只清理本次启动的进程。
"""
import base64
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-condgroups")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.CondGroupTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
RULE_NAME = "UIA条件组规则"
DEV1 = r"USB\VID_AAAA&PID_1111"
DEV2 = r"USB\VID_BBBB&PID_2222"
DEV3 = r"USB\VID_CCCC&PID_3333"
DEV4 = r"USB\VID_DDDD&PID_4444"

import importlib.util
_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

b64 = sp.b64
dec = sp.dec
check = sp.check
pids_of = sp.pids_of

EXTRA_ACTIONS = r"""
  'rows' {
    # arg = ListId；列出列表每行的文本（base64），用于断言嵌套组与子条件
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $all = Descendants $e
    $tc = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Text)
    for ($i = 0; $i -lt $all.Count; $i++) {
      if ($all.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) {
        $tx = $all.Item($i).FindAll([System.Windows.Automation.TreeScope]::Descendants, $tc)
        $s = ($tx | ForEach-Object { $_.Current.Name }) -join ' | '
        Write-Output (B64 $s)
      }
    }
  }
  'rowmenu' {
    # arg = "ListId|rowIndex|menuItemName(base64)" 或 "ListId|rowIndex|parent(base64)#child(base64)"
    $parts = $arg.Split('|', 3)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $all = Descendants $e
    $rows = @()
    for ($i = 0; $i -lt $all.Count; $i++) {
      if ($all.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) { $rows += $all.Item($i) }
    }
    $idx = [int]$parts[1]
    if ($idx -ge $rows.Count) { Write-Output ('ROWCOUNT:' + $rows.Count); exit 0 }
    $kids = Descendants $rows[$idx]
    $btn = $null
    for ($i = 0; $i -lt $kids.Count; $i++) {
      if ($kids.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::Button -and
          $kids.Item($i).Current.Name -eq '更多操作') { $btn = $kids.Item($i); break }
    }
    if ($null -eq $btn) { Write-Output 'NOBTN'; exit 0 }
    try { $btn.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke() }
    catch { Write-Output ('OPENERR:' + $_.Exception.Message); exit 0 }
    Start-Sleep -Milliseconds 500
    # 只搜本进程的菜单项：$root 覆盖整个桌面，其他应用的「编辑」菜单项会先被命中，
    # 且其支持的模式不同，导致 GetCurrentPattern(InvokePattern) 抛「不支持的模式」。
    $menuCond = New-Object System.Windows.Automation.AndCondition(
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::MenuItem)),
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
    $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $menuCond)
    $wantName = $parts[2]
    if ($wantName.Contains('#')) {
      $segs = $wantName.Split('#', 2)
      $parentName = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($segs[0]))
      $childName = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($segs[1]))
      $parentHit = $null
      for ($i = 0; $i -lt $mi.Count; $i++) {
        if ($mi.Item($i).Current.Name -eq $parentName) { $parentHit = $mi.Item($i); break }
      }
      if ($null -eq $parentHit) { Write-Output ('NOPARENT:' + $mi.Count); exit 0 }
      try { $parentHit.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern).Expand() }
      catch {
        try { $parentHit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke() } catch {}
      }
      Start-Sleep -Milliseconds 500
      $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $menuCond)
      $wantName = $segs[1]   # 保持 base64，下面统一用 B64 比较
    }
    $hit = $null
    for ($i = 0; $i -lt $mi.Count; $i++) {
      if ((B64 $mi.Item($i).Current.Name) -eq $wantName) { $hit = $mi.Item($i); break }
    }
    if ($null -eq $hit) {
      $names = ($mi | ForEach-Object { B64 $_.Current.Name }) -join ','
      Write-Output ('NOITEM:' + $mi.Count + '|' + $names); exit 0
    }
    try {
      $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK'
    } catch {
      # 个别菜单项（如可勾选项）暴露的不是 InvokePattern，按可用模式依次回退
      try {
        $hit.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern).Toggle(); Write-Output 'OK'
      } catch {
        try {
          $hit.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select(); Write-Output 'OK'
        } catch { Write-Output ('ERR:' + $_.Exception.Message) }
      }
    }
  }
  'condbar' {
    # arg = AutomationId（CondBtnSelectAll / CondBtnSelectNone）
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try { $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'condbar_move' {
    # arg = base64(目标菜单项名)：点批量「移入条件组」后选目标组
    $btn = FindById 'CondBtnMoveToGroup'
    if ($null -eq $btn) { Write-Output 'NOTFOUND'; exit 0 }
    try { $btn.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke() }
    catch { Write-Output ('OPENERR:' + $_.Exception.Message); exit 0 }
    Start-Sleep -Milliseconds 500
    $want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($arg))
    $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::MenuItem)))
    $hit = $null
    for ($i = 0; $i -lt $mi.Count; $i++) {
      if ($mi.Item($i).Current.Name -eq $want) { $hit = $mi.Item($i); break }
    }
    if ($null -eq $hit) {
      $names = ($mi | ForEach-Object { B64 $_.Current.Name }) -join ','
      Write-Output ('NOITEM:' + $mi.Count + '|' + $names); exit 0
    }
    try { $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
"""

_head, _ = sp.ACTION_SCRIPT.rsplit("}", 1)
ACTION_SCRIPT = _head + EXTRA_ACTIONS + "\n}\n"


_ISOLATED_UI_PID = None


def uia(action, arg="", pid=None):
    pid = pid or _ISOLATED_UI_PID or pids_of("PlugOrbit")
    if not pid:
        return "UIDEAD"
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(pid)
    env["HL_UIA_ACTION"] = action
    env["HL_UIA_ARG"] = str(arg)
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", ACTION_SCRIPT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=env)
    return (r.stdout or "").strip()


def info(ctrl):
    r = uia("info", ctrl)
    if r in ("NOTFOUND", "UIDEAD", ""):
        return None
    en = r.split("EN=")[1].split(" ")[0] == "True"
    vis = r.split("VIS=")[1].split(" ")[0] == "True"
    name = dec(r.split("NAME=")[1].split(" SEL=")[0])
    sel = dec(r.split("SEL=")[1])
    return {"enabled": en, "visible": vis, "name": name, "sel": sel}


def rows():
    return [dec(l) for l in uia("rows", "ConditionTree").splitlines() if l.strip()]


def ipc(mtype, payload=None):
    import ctypes
    from ctypes import wintypes
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                                wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
    k32.CreateFileW.restype = wintypes.HANDLE
    h = k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == -1:
        raise SystemExit("IPC 打开失败: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "cg-%d" % int(time.time() * 1000),
                       "type": mtype, "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wintypes.DWORD(0)
    k32.WriteFile(h, ctypes.c_char_p(frame), len(frame), ctypes.byref(written), None)
    import struct
    head = ctypes.create_string_buffer(4)
    got = wintypes.DWORD(0)
    k32.ReadFile(h, head, 4, ctypes.byref(got), None)
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    k32.ReadFile(h, buf, n, ctypes.byref(got), None)
    k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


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
    # 只认本脚本新拉起的 UI pid：用户实例运行中时 pids_of(映像名) 会误抓用户实例
    before_ui = pids_of("PlugOrbit")
    def all_ui_pids():
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PlugOrbit.exe", "/FO", "CSV", "/NH"],
                             capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
        found = set()
        for line in out.splitlines():
            parts = [p.strip('"') for p in line.split('","')]
            if len(parts) >= 2 and parts[0].lower() == "plugorbit.exe":
                try:
                    found.add(int(parts[1]))
                except ValueError:
                    pass
        return found
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    # 验收钩子：跳过单实例互斥体（用户实例运行中持锁会拒启动隔离 UI）
    env["HL_NO_SINGLEINSTANCE"] = "1"
    ui_before = all_ui_pids()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    ok = True
    try:
        # 等待 UI 与隔离 daemon 就绪
        pid = None
        for _ in range(40):
            new = all_ui_pids() - ui_before
            if new and (daemon_pids() - before_daemons):
                pid = next(iter(new))
                break
            time.sleep(0.5)
        time.sleep(5)
        if not pid:
            print("UI failed to start")
            return 2
        global _ISOLATED_UI_PID
        _ISOLATED_UI_PID = pid
        print("  isolated UI pid=%s, daemon pids=%s" % (pid, sorted(daemon_pids() - before_daemons)), flush=True)
        print("  invoke BtnNew:", uia("invoke", "BtnNew", pid))
        time.sleep(1.5)

        print("--- A. 列表页根组逻辑与插入目标可见 ---", flush=True)
        ok &= check("CmbRootLogic and TxtInsertTarget exist",
                    uia("has", "CmbRootLogic", pid) == "YES" and
                    uia("has", "TxtInsertTarget", pid) == "YES")
        root = info("CmbRootLogic")
        target0 = info("TxtInsertTarget")
        ok &= check("root logic defaults to 全部满足", root is not None and root["sel"] == "全部满足",
                    repr(root))
        ok &= check("insert target shows root group", target0 is not None and "根组" in target0["name"],
                    target0["name"] if target0 else "none")
        cp = uia("combo_pick", "CmbRootLogic|" + b64("任一满足"), pid)
        if cp != "OK":
            time.sleep(0.6)
            cp = uia("combo_pick", "CmbRootLogic|" + b64("任一满足"), pid)
        print("  pick CmbRootLogic=任一满足:", cp)
        time.sleep(0.5)
        root2 = info("CmbRootLogic")
        target1 = info("TxtInsertTarget")
        ok &= check("root logic changed to 任一满足", root2 is not None and root2["sel"] == "任一满足",
                    repr(root2))
        ok &= check("insert target text follows root logic",
                    target1 is not None and "根组（任一满足" in target1["name"],
                    target1["name"] if target1 else "none")

        print("--- B. 新建条件组：下拉代表新组自己的逻辑，不是父组逻辑 ---", flush=True)
        print("  invoke BtnAddGroup:", uia("invoke", "BtnAddGroup", pid))
        time.sleep(0.8)
        lg = info("CmbLogic")
        gt = info("TxtCondGroupTitle")
        ok &= check("new group combo shows 全部满足 (new group default), NOT parent 任一满足",
                    lg is not None and lg["enabled"] and lg["sel"] == "全部满足", repr(lg))
        ok &= check("new group title is 本组逻辑", gt is not None and gt["name"] == "本组逻辑",
                    gt["name"] if gt else "none")
        print("  pick CmbLogic=取反:", uia("combo_pick", "CmbLogic|" + b64("取反"), pid))
        time.sleep(0.4)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid))
        time.sleep(1.2)
        r1 = rows()
        ok &= check("created group row shows 条件组：取反（0 项）（空组，永不成立）",
                    len(r1) == 1 and "条件组：取反（0 项）" in r1[0] and "空组" in r1[0], repr(r1))
        ok &= check("root logic unchanged after creating group",
                    (info("CmbRootLogic") or {}).get("sel") == "任一满足")
        ok &= check("new group auto-selected", uia("checkrow", "ConditionTree|0|on", pid).startswith("OK:On"))
        time.sleep(0.4)
        t2 = info("TxtInsertTarget")
        ok &= check("insert target points to new group",
                    t2 is not None and "条件组「取反" in t2["name"], t2["name"] if t2 else "none")

        print("--- C/D. 勾选组后新建条件：叶子表单的所在组逻辑只读，设备落入组内 ---", flush=True)
        print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf", pid))
        time.sleep(0.8)
        # 启动策略下拉在「高级设置」Expander 内（默认折叠），先展开才能被 UIA 读到
        print("  expand ExpCondAdvancedDevice:", uia("expand", "ExpCondAdvancedDevice", pid))
        time.sleep(0.6)
        ll = info("CmbLogic")
        ok &= check("leaf form shows disabled read-only 所在组逻辑 = 取反",
                    ll is not None and not ll["enabled"] and ll["sel"] == "取反", repr(ll))
        print("  set CmbDevice=" + DEV1 + ":", uia("text", "CmbDevice=" + DEV1, pid))
        time.sleep(0.4)
        pol = info("CmbDeviceStartupPolicy")
        ok &= check("startup policy enabled for device condition",
                    pol is not None and pol["enabled"], repr(pol))
        print("  toggle ChkAsExclusion=on:", uia("toggle", "ChkAsExclusion=on", pid))
        time.sleep(0.4)
        pol2 = info("CmbDeviceStartupPolicy")
        cap2 = info("TxtDevicePolicyCaption")
        ok &= check("startup policy disabled when marked as exclusion",
                    pol2 is not None and not pol2["enabled"], repr(pol2))
        ok &= check("policy caption explains exclusion",
                    cap2 is not None and "排除条件" in cap2["name"],
                    cap2["name"] if cap2 else "none")
        print("  toggle ChkAsExclusion=off:", uia("toggle", "ChkAsExclusion=off", pid))
        time.sleep(0.4)
        ok &= check("startup policy re-enabled after unchecking exclusion",
                    (info("CmbDeviceStartupPolicy") or {}).get("enabled", False))
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid))
        time.sleep(1.2)
        r2 = rows()
        ok &= check("device condition added INSIDE group (2 rows: group + child)",
                    len(r2) == 2 and "条件组：取反（1 项）" in r2[0] and DEV1 in r2[1], repr(r2))

        print("--- E. 组行「⋯ → 在组内新建条件」---", flush=True)
        print("  rowmenu:", uia("rowmenu", "ConditionTree|0|" + b64("在组内新建条件"), pid))
        time.sleep(1.0)
        ll2 = info("CmbLogic")
        ok &= check("row menu enters leaf edit with group logic 取反",
                    ll2 is not None and not ll2["enabled"] and ll2["sel"] == "取反", repr(ll2))
        print("  set CmbDevice=" + DEV2 + ":", uia("text", "CmbDevice=" + DEV2, pid))
        time.sleep(0.4)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid))
        time.sleep(1.2)
        r3 = rows()
        ok &= check("second device added inside same group (3 rows)",
                    len(r3) == 3 and "条件组：取反（2 项）" in r3[0] and
                    DEV1 in r3[1] and DEV2 in r3[2], repr(r3))

        print("--- F. 取消勾选组行 -> 插入目标回根组；保存规则后 JSON 为嵌套组 ---", flush=True)
        print("  checkrow 0 off:", uia("checkrow", "ConditionTree|0|off", pid))
        time.sleep(0.4)
        t3 = info("TxtInsertTarget")
        ok &= check("unchecking group returns insert target to root",
                    t3 is not None and "根组" in t3["name"], t3["name"] if t3 else "none")
        # 多选工具条仅在已有勾选时出现；勾一行后验证全选/取消选择确实作用于条件列表
        print("  checkrow 1 on:", uia("checkrow", "ConditionTree|1|on", pid))
        time.sleep(0.5)
        print("  condbar 全选:", uia("condbar", "CondBtnSelectAll", pid))
        time.sleep(0.5)
        t4 = info("TxtInsertTarget")
        ok &= check("select-all updates insert target hint (3 rows)",
                    t4 is not None and "已勾选 3 项" in t4["name"],
                    t4["name"] if t4 else "none")
        print("  condbar 取消选择:", uia("condbar", "CondBtnSelectNone", pid))
        time.sleep(0.5)
        t5 = info("TxtInsertTarget")
        ok &= check("select-none restores insert target hint",
                    t5 is not None and t5["name"].startswith("新条件将加入：根组"),
                    t5["name"] if t5 else "none")

        print("--- G. 已有条件移入条件组（单条 / 批量 / 移回根组）---", flush=True)
        # 在根组新建 DEV3
        print("  invoke BtnAddLeaf (DEV3):", uia("invoke", "BtnAddLeaf", pid))
        time.sleep(0.8)
        print("  set CmbDevice=" + DEV3 + ":", uia("text", "CmbDevice=" + DEV3, pid))
        time.sleep(0.3)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid))
        time.sleep(1.0)
        r4 = rows()
        ok &= check("DEV3 created at root after group (4 rows)",
                    len(r4) == 4 and "条件组：取反（2 项）" in r4[0] and DEV3 in r4[3], repr(r4))
        # 单条：行「更多 → 移入条件组 → 条件组 1」
        move_menu = b64("移入条件组") + "#" + b64("条件组 1（取反，2 项）")
        print("  rowmenu move DEV3 into group:", uia("rowmenu", "ConditionTree|3|" + move_menu, pid))
        time.sleep(1.0)
        r5 = rows()
        ok &= check("single move: DEV3 now inside group (4 rows, 3 items)",
                    len(r5) == 4 and "条件组：取反（3 项）" in r5[0] and DEV3 in r5[3], repr(r5))
        # 批量：在根组新建 DEV4，勾选后点多选工具条「移入条件组」
        print("  invoke BtnAddLeaf (DEV4):", uia("invoke", "BtnAddLeaf", pid))
        time.sleep(0.8)
        print("  set CmbDevice=" + DEV4 + ":", uia("text", "CmbDevice=" + DEV4, pid))
        time.sleep(0.3)
        print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave", pid))
        time.sleep(1.0)
        print("  checkrow 4 on:", uia("checkrow", "ConditionTree|4|on", pid))
        time.sleep(0.4)
        print("  condbar_move DEV4 into group:",
              uia("condbar_move", b64("条件组 1（取反，3 项）"), pid))
        time.sleep(1.0)
        r6 = rows()
        ok &= check("batch move: DEV4 now inside group (5 rows, 4 items)",
                    len(r6) == 5 and "条件组：取反（4 项）" in r6[0] and DEV4 in r6[4], repr(r6))
        # 移回根组：把组内最后一行（DEV4）移出
        back_menu = b64("移入条件组") + "#" + b64("根组（移出条件组）")
        print("  rowmenu move DEV4 back to root:", uia("rowmenu", "ConditionTree|4|" + back_menu, pid))
        time.sleep(1.0)
        r7 = rows()
        ok &= check("move back to root: group 3 items + DEV4 at root (5 rows)",
                    len(r7) == 5 and "条件组：取反（3 项）" in r7[0] and DEV4 in r7[4], repr(r7))
        # 填规则名 + 程序页加一个程序 + 保存整条规则
        # v1.8.0 统一链：editor_nav 1 = 触发条件（旧「程序控制」页签已取消）；
        # v1.8.2：新建程序走 启动执行链(2) → BtnChainAdd（下拉菜单）→ menuclick BtnPickApp → AppFormShell 表单。
        print("  set TxtName:", uia("text", "TxtName=" + RULE_NAME, pid))
        print("  editor_nav 2:", uia("editor_nav", 2, pid))
        time.sleep(0.8)
        print("  focus:", uia("focus", "", pid))
        time.sleep(0.5)
        print("  invoke BtnChainAdd:", uia("invoke", "BtnChainAdd", pid))
        time.sleep(0.8)
        print("  menuclick BtnPickApp:", uia("menuclick", "id:BtnPickApp", pid))
        time.sleep(0.8)
        print("  set TxtAppName:", uia("text", "TxtAppName=notepad", pid))
        print("  set TxtAppPath:", uia("text", r"TxtAppPath=C:\Windows\System32\notepad.exe", pid))
        print("  invoke BtnAppSave:", uia("invoke", "BtnAppSave", pid))
        time.sleep(1.0)
        print("  invoke BtnSave:", uia("invoke", "BtnSave", pid))
        time.sleep(1.8)

        rule = None
        for r in ipc("rule.get_list").get("payload", {}).get("rules", []):
            if r.get("name") == RULE_NAME:
                rule = r
                break
        ok &= check("saved rule found via IPC", rule is not None)
        if rule is not None:
            cond = rule.get("conditions", {})
            children = cond.get("conditions", [])
            print("  root logic:", cond.get("logic"), "children:", repr(children), flush=True)
            ok &= check("root logic saved as OR", cond.get("logic") == "OR", str(cond.get("logic")))
            ok &= check("root has nested group + root leaf DEV4",
                        len(children) == 2 and "group" in children[0] and
                        children[1].get("device") == DEV4, repr(children))
            if len(children) == 2 and "group" in children[0]:
                g = children[0]["group"]
                leaves = g.get("conditions", [])
                devs = sorted(n.get("device", "") for n in leaves)
                ok &= check("nested group logic is NOT", g.get("logic") == "NOT", str(g.get("logic")))
                ok &= check("nested group contains DEV1/DEV2/DEV3",
                            devs == sorted([DEV1, DEV2, DEV3]), repr(devs))
    finally:
        for d in (daemon_pids() - before_daemons):
            subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)
        subprocess.run(["taskkill", "/F", "/PID", str(ui.pid)], capture_output=True)
        if _ISOLATED_UI_PID:
            subprocess.run(["taskkill", "/F", "/PID", str(_ISOLATED_UI_PID)], capture_output=True)
        time.sleep(0.5)
        shutil.rmtree(PROFILE, ignore_errors=True)

    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
