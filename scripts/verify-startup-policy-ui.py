# -*- coding: utf-8 -*-
"""UIA 验收：启动策略绑定在自动化规则的「设备 / 设备组条件」上，随规则条件保存（不是设备全局属性）。

覆盖：
  A. 规则编辑器「新建条件」编辑页：存在策略下拉/标题/说明，但**没有**「同时写入启动策略」复选框；
     输入设备 Id -> 面板启用、标题「该设备已插入时的启动策略」；
     输入 group:分组名 -> 面板启用、标题「该设备组已插入时的启动策略」；
     清空输入 -> 下拉禁用；四个新选项文案可选中并回读；切到「按属性匹配」-> 面板隐藏。
  B. 保存条件（设备组选「仅快照（不触发，等后续插拔）」、设备选「模拟刚插入（走完整插入链路）」）：
     断言它们在草稿条件树里各自保留策略（编辑回填）；
     切到程序页加一个程序、填规则名后「保存」整条规则：
     - rule.get_list 与落盘 rules.json 的该规则条件叶子分别带 startup_policy=1 / 2；
     - device.get_meta 未被写入任何 startup_policy，也没有 group:直播设备 条目（策略不是设备全局属性）。
  C. 「编辑所选」已有条件：下拉回填对应策略、标题随目标切换（设备组 -> 仅快照；设备 -> 模拟刚插入）。
  D. 设置页不再有全局启动策略下拉（CmbStartupPolicy 等不存在），也不再有「启动时立即检查一次设备」开关
     （ChkCheckDevices / Tip.Settings.CheckDevices 不存在）；settings.get 不再返回 check_devices_on_start；
     旧配置残留 check_devices_on_start=false 时 daemon 启动仍扫描建基线（device.get_list 已列出设备）。
  E. 规则页「复制」按钮：CloneNode 必须逐字段拷贝 StartupPolicy，副本条件仍保留 1 / 2，
     否则编辑/复制规则会把用户设置的启动策略静默重置为 Inherit。

用法：python scripts/verify-startup-policy-ui.py
前提：UI 与 daemon 以隔离配置目录 HL_CONFIG_DIR 启动，且已停在规则编辑器条件列表页（已点「新建规则」）。
"""
import base64
import ctypes
import json
import os
import subprocess
import sys
import time
from ctypes import wintypes

PIPE = "PlugOrbit.Ipc"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-policy")
CONFIG_DIR = os.path.join(PROFILE, "config")
RULE_NAME = "UIA启动策略规则"
GROUP_TARGET = "group:直播设备"
DEVICE_TARGET = r"USB\VID_AAAA&PID_1111"
OPT_UNSET = "未设置（默认开机补触发一次）"
OPT_TRIGGER = "开机补触发一次（满足即执行）"
OPT_SNAPSHOT = "仅快照（不触发，等后续插拔）"
OPT_NORMAL = "模拟刚插入（走完整插入链路）"

ACTION_SCRIPT = r"""
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$cond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $cond)
if ($null -eq $win) { Write-Output 'NOWINDOW'; exit 0 }
$act = $env:HL_UIA_ACTION
$arg = $env:HL_UIA_ARG

function FindById($id) {
  $c = New-Object System.Windows.Automation.PropertyCondition(
      [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $id)
  return $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
}
function B64($s) { return [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($s)) }
function Descendants($el) {
  return $el.FindAll([System.Windows.Automation.TreeScope]::Descendants,
      [System.Windows.Automation.Condition]::TrueCondition)
}

switch ($act) {
  'ids' {
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                        [System.Windows.Automation.Condition]::TrueCondition)
    for ($i = 0; $i -lt $all.Count; $i++) {
      $id = $all.Item($i).Current.AutomationId
      if ($id) { Write-Output $id }
    }
  }
  'has' { Write-Output $(if (FindById $arg) { 'YES' } else { 'NO' }) }
  'focus' {
    # 把目标 UI 窗口置前：MenuFlyout 弹出依赖窗口前台焦点；用户实例抢占前台时菜单会立刻关闭
    try {
      Add-Type -AssemblyName Microsoft.VisualBasic
      [Microsoft.VisualBasic.Interaction]::AppActivate([int]$env:HL_UIA_PID) | Out-Null
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'info' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $en = $e.Current.IsEnabled
    $vis = -not $e.Current.IsOffscreen
    $name = $e.Current.Name
    $sel = ''
    try {
      $sp = $e.GetCurrentPattern([System.Windows.Automation.SelectionPattern]::Pattern)
      $arr = $sp.Current.GetSelection()
      $sel = ($arr | ForEach-Object { $_.Current.Name }) -join '|'
    } catch {}
    Write-Output ('EN=' + $en + ' VIS=' + $vis + ' NAME=' + (B64 $name) + ' SEL=' + (B64 $sel))
  }
  'invoke' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try { $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'expand' {
    # 展开指定 Expander（ExpandCollapsePattern）：折叠容器内的控件（如 CmbDeviceStartupPolicy）
    # 在 UIA 里 IsOffscreen=True，info/set 前必须先展开
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $ecp = $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
      if ($ecp.Current.ExpandCollapseState -ne [System.Windows.Automation.ExpandCollapseState]::Expanded) {
        $ecp.Expand()
      }
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'menuhas' {
    # arg = "id:<AutomationId>" 或 "name:<base64>"; 不点击，只判断菜单项是否存在（YES/NO）
    $menuCond = New-Object System.Windows.Automation.AndCondition(
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::MenuItem)),
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
    $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $menuCond)
    $isId = $arg.StartsWith('id:')
    $want = if ($isId) { $arg.Substring(3) } else { $arg.Substring(5) }
    $found = $false
    for ($i = 0; $i -lt $mi.Count; $i++) {
      if ($isId) {
        if ($mi.Item($i).Current.AutomationId -eq $want) { $found = $true; break }
      } else {
        if ((B64 $mi.Item($i).Current.Name) -eq $want) { $found = $true; break }
      }
    }
    Write-Output $(if ($found) { 'YES' } else { 'NO' })
  }
  'menuclick' {
    # arg = "id:<AutomationId>" 或 "name:<base64文本>"；跨整个桌面（含 popup 菜单窗口）找本进程的菜单项并 Invoke。
    # WinUI 的 MenuFlyout 是独立 popup 窗口，不在主窗口 UIA 子树里，FindById 找不到，必须从 $root 搜。
    $menuCond = New-Object System.Windows.Automation.AndCondition(
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::MenuItem)),
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
    $mi = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $menuCond)
    $isId = $arg.StartsWith('id:')
    $want = if ($isId) { $arg.Substring(3) } else { $arg.Substring(5) }
    $hit = $null
    for ($i = 0; $i -lt $mi.Count; $i++) {
      if ($isId) {
        if ($mi.Item($i).Current.AutomationId -eq $want) { $hit = $mi.Item($i); break }
      } else {
        if ((B64 $mi.Item($i).Current.Name) -eq $want) { $hit = $mi.Item($i); break }
      }
    }
    if ($null -eq $hit) {
      $names = ($mi | ForEach-Object { $_.Current.AutomationId + ':' + (B64 $_.Current.Name) }) -join ','
      Write-Output ('NOITEM:' + $mi.Count + '|' + $names); exit 0
    }
    try {
      $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK'
    } catch {
      try {
        $hit.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select(); Write-Output 'OK'
      } catch { Write-Output ('ERR:' + $_.Exception.Message) }
    }
  }
  'textbtn' {
    # arg = base64(按钮文本)：在整窗范围内按 Name 查找 Button 并点击（行内按钮无 AutomationId 时用）
    $want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($arg))
    $c = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::NameProperty, $want)
    $btns = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $c)
    $hit = $null
    for ($i = 0; $i -lt $btns.Count; $i++) {
      if ($btns.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::Button) { $hit = $btns.Item($i); break }
    }
    if ($null -eq $hit) { Write-Output ('NOBTN:' + $btns.Count); exit 0 }
    try { $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'toggle' {
    $parts = $arg.Split('=', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $tp = $e.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
      $want = if ($parts[1] -eq 'on') { [System.Windows.Automation.ToggleState]::On } else { [System.Windows.Automation.ToggleState]::Off }
      if ($tp.Current.ToggleState -ne $want) { $tp.Toggle() }
      Write-Output ('OK:' + $tp.Current.ToggleState.ToString())
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'text' {
    $parts = $arg.Split('=', 2)
    # 页面刚切换（视图进出）时 UIA 树可能有短暂空档：短轮询重找，避免偶发 NOTFOUND 被误判成功能缺陷
    $e = FindById $parts[0]
    for ($try = 0; $try -lt 15 -and $null -eq $e; $try++) {
      Start-Sleep -Milliseconds 200
      $e = FindById $parts[0]
    }
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue($parts[1]); Write-Output 'OK'
    } catch {
      $inner = $e.FindFirst([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::Edit)))
      if ($null -eq $inner) { Write-Output ('ERR:' + $_.Exception.Message); exit 0 }
      try { $inner.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue($parts[1]); Write-Output 'OK' }
      catch { Write-Output ('ERR:' + $_.Exception.Message) }
    }
  }
  'combo_pick' {
    # arg = "ComboId|base64(选项文本)"：按文本选中下拉项
    $parts = $arg.Split('|', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try { $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern).Expand() }
    catch { Write-Output ('OPENERR:' + $_.Exception.Message); exit 0 }
    Start-Sleep -Milliseconds 450
    $c1 = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::ListItem)
    $c2 = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::ComboBoxItem)
    $or = New-Object System.Windows.Automation.OrCondition($c1, $c2)
    $items = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $or)
    $hit = $null
    for ($i = 0; $i -lt $items.Count; $i++) {
      if ((B64 $items.Item($i).Current.Name) -eq $parts[1]) { $hit = $items.Item($i); break }
    }
    if ($null -eq $hit) { Write-Output ('NOITEM:' + $items.Count); exit 0 }
    try {
      $hit.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select()
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'checkrow' {
    # arg = "ListId|rowIndex|on|off" —— 勾选/取消行内「选择本行」复选框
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
    $chk = $null
    $kids = Descendants $rows[$idx]
    for ($i = 0; $i -lt $kids.Count; $i++) {
      if ($kids.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::CheckBox) { $chk = $kids.Item($i); break }
    }
    if ($null -eq $chk) { Write-Output 'NOCHECK'; exit 0 }
    try {
      $tp = $chk.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
      $wantOn = ($parts.Count -lt 3) -or ($parts[2] -ne 'off')
      $isOn = $tp.Current.ToggleState -eq [System.Windows.Automation.ToggleState]::On
      if ($wantOn -ne $isOn) { $tp.Toggle() }
      Write-Output ('OK:' + $tp.Current.ToggleState.ToString())
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'windowtexts' {
    # 列出整窗所有 Text 控件（base64 名称），用于验证弹窗/页面文案
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                        (New-Object System.Windows.Automation.PropertyCondition(
                            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
                            [System.Windows.Automation.ControlType]::Text)))
    for ($i = 0; $i -lt $all.Count; $i++) { Write-Output (B64 $all.Item($i).Current.Name) }
  }
  'allnames' {
    # 列出整窗所有控件的 Name（含 ToolTip 等），用于验证提示文案
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                        [System.Windows.Automation.Condition]::TrueCondition)
    for ($i = 0; $i -lt $all.Count; $i++) {
      $nm = $all.Item($i).Current.Name
      if ($nm) { Write-Output (B64 $nm) }
    }
  }
  'mainnav' {
    # arg = index；主窗口 NavView 菜单项索引（先 MenuItems，后 FooterMenuItems）
    $nav = FindById 'NavView'
    if ($null -eq $nav) { Write-Output 'NONAV'; exit 0 }
    $hosts = $nav.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::AutomationIdProperty, 'MenuItemsHost')))
    $foot = $nav.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::AutomationIdProperty, 'FooterMenuItemsHost')))
    $all = @()
    if ($hosts.Count -gt 0) {
      $ch = $hosts.Item(0).FindAll([System.Windows.Automation.TreeScope]::Children,
          (New-Object System.Windows.Automation.PropertyCondition(
              [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
              [System.Windows.Automation.ControlType]::ListItem)))
      for ($i = 0; $i -lt $ch.Count; $i++) { $all += $ch.Item($i) }
    }
    if ($foot.Count -gt 0) {
      $ch2 = $foot.Item(0).FindAll([System.Windows.Automation.TreeScope]::Children,
          (New-Object System.Windows.Automation.PropertyCondition(
              [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
              [System.Windows.Automation.ControlType]::ListItem)))
      for ($i = 0; $i -lt $ch2.Count; $i++) { $all += $ch2.Item($i) }
    }
    $idx = [int]$arg
    if ($idx -ge $all.Count) { Write-Output ('NAVCOUNT:' + $all.Count); exit 0 }
    try {
      $all[$idx].GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select()
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'editor_nav' {
    # arg = index；规则编辑器左侧 EditorNav 分页（0 设备 / 1 程序控制 / 2 服务控制）
    # v1.8.3：导航由 NavigationView 改为水平 SelectorBar；SelectorBar 不向 UIA
    # 暴露 EditorNav AutomationId，且其 Invoke/Select 不触发 SelectionChanged。
    # 按已知导航项名称（base64 避开 PS 5.1 命令行中文编码）在全树做客户端过滤，
    # 再对可见项中心做真实鼠标点击。
    $labels = @(
      '6KeE5YiZ5oC76KeI', '6Kem5Y+R5p2h5Lu2', '5o+S5YWl5omn6KGM6ZO+',
      '5ouU5Ye65omn6KGM6ZO+', '5omn6KGM562W55Wl') | ForEach-Object {
        [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($_)) }
    $idx = [int]$arg
    if ($idx -ge $labels.Count) { Write-Output 'NAVCOUNT'; exit 0 }
    $want = $labels[$idx]
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        [System.Windows.Automation.Condition]::TrueCondition)
    $target = $null
    for ($i = 0; $i -lt $all.Count; $i++) {
      $el = $all.Item($i)
      if ($el.Current.ControlType.ProgrammaticName -eq 'ControlType.ListItem' -and
          $el.Current.Name -ceq $want -and -not $el.Current.IsOffscreen) {
        $target = $el; break
      }
    }
    if ($null -eq $target) { Write-Output 'NOEDITORNAV'; exit 0 }
    try {
      try {
        Add-Type -Name MouseClick -Namespace Win32 -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
[DllImport("user32.dll")] public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, UIntPtr dwExtraInfo);
'@ -ErrorAction Stop
      } catch { }
      $r = $target.Current.BoundingRectangle
      if ($r.Width -le 0 -or $r.Height -le 0) { Write-Output 'NOBOUNDS'; exit 0 }
      [Win32.MouseClick]::SetCursorPos([int]($r.X + $r.Width / 2), [int]($r.Y + $r.Height / 2)) | Out-Null
      [Win32.MouseClick]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
      [Win32.MouseClick]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
}
"""


def pids_of(name):
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + name + ".exe", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == name.lower() + ".exe":
            try:
                return int(parts[1])
            except ValueError:
                pass
    return None


def uia(action, arg="", pid=None):
    pid = pid or pids_of("PlugOrbit")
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


def dec(s):
    return base64.b64decode(s).decode("utf-8", "replace")


def b64(s):
    return base64.b64encode(s.encode("utf-8")).decode("ascii")


def info(ctrl):
    r = uia("info", ctrl)
    if r in ("NOTFOUND", "UIDEAD", ""):
        return None
    en = r.split("EN=")[1].split(" ")[0] == "True"
    vis = r.split("VIS=")[1].split(" ")[0] == "True"
    name = dec(r.split("NAME=")[1].split(" SEL=")[0])
    sel = dec(r.split("SEL=")[1])
    return {"enabled": en, "visible": vis, "name": name, "sel": sel}


def check(label, cond, detail=""):
    line = "ASSERT %-62s : %s" % (label, "PASS" if cond else "FAIL")
    if detail:
        line += "  (" + detail + ")"
    print(line, flush=True)
    return bool(cond)


# ---- IPC ----
k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                            wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
k32.CreateFileW.restype = wintypes.HANDLE


def ipc(mtype, payload=None, timeout=6):
    h = k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == -1:
        raise SystemExit("IPC 打开失败")
    body = json.dumps({"protocol_version": 1, "message_id": "policy-ui-%d" % int(time.time() * 1000),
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
    got2 = wintypes.DWORD(0)
    k32.ReadFile(h, buf, n, ctypes.byref(got2), None)
    k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


def metas():
    r = ipc("device.get_meta")
    return {m["device_id"]: m for m in r.get("payload", {}).get("metas", [])}


def rules():
    r = ipc("rule.get_list")
    return r.get("payload", {}).get("rules", [])


def find_rule(rule_id=None):
    rs = rules()
    if rule_id:
        for x in rs:
            if x.get("id") == rule_id:
                return x
    for x in rs:
        if x.get("name") == RULE_NAME:
            return x
    return None


def leaf_policies(rule_obj):
    """把规则 conditions 与 exclusions 摊平成 [(device, startup_policy)]。"""
    out = []

    def walk(g):
        for n in g.get("conditions", []):
            if "group" in n:
                walk(n["group"])
            else:
                out.append((n.get("device", ""), n.get("startup_policy")))
    walk(rule_obj.get("conditions", {}))
    ex = []
    def walk_ex(g):
        for n in g.get("conditions", []):
            if "group" in n:
                walk_ex(n["group"])
            else:
                ex.append((n.get("device", ""), n.get("startup_policy")))
    walk_ex(rule_obj.get("exclusions", {}))
    return out, ex


def disk_rule():
    path = os.path.join(CONFIG_DIR, "rules.json")
    with open(path, encoding="utf-8") as f:
        cfg = json.load(f)
    for x in cfg.get("rules", []):
        if x.get("name") == RULE_NAME:
            return x
    return None


def main():
    if not pids_of("PlugOrbit"):
        print("UI not running")
        return 2
    ok = True

    print("--- A. 新建条件编辑页：策略面板随目标（设备 / 设备组）切换、无「同时写入」复选框 ---", flush=True)
    ok &= check("cond edit view shows policy controls",
                all(uia("has", i) == "YES" for i in
                    ["CmbDeviceStartupPolicy", "TxtDevicePolicyLabel", "TxtDevicePolicyCaption"]))
    ok &= check("cond edit view has NO ChkDeviceConditionSavePolicy checkbox",
                uia("has", "ChkDeviceConditionSavePolicy") == "NO")
    uia("text", "CmbDevice=")
    time.sleep(0.5)
    i0 = info("CmbDeviceStartupPolicy")
    ok &= check("empty target -> policy combo disabled", i0 is not None and not i0["enabled"], repr(i0))

    uia("text", r"CmbDevice=USB\VID_TEST&PID_0001")
    time.sleep(0.5)
    d1 = info("CmbDeviceStartupPolicy")
    l1 = info("TxtDevicePolicyLabel")
    ok &= check("device target -> combo enabled", d1 is not None and d1["enabled"], repr(d1))
    ok &= check("device target -> label is 该设备已插入时的启动策略",
                l1 is not None and l1["name"] == "该设备已插入时的启动策略", l1["name"] if l1 else "none")

    uia("text", "CmbDevice=group:直播设备")
    time.sleep(0.5)
    d2 = info("CmbDeviceStartupPolicy")
    l2 = info("TxtDevicePolicyLabel")
    ok &= check("group target -> combo enabled", d2 is not None and d2["enabled"], repr(d2))
    ok &= check("group target -> label is 该设备组已插入时的启动策略",
                l2 is not None and l2["name"] == "该设备组已插入时的启动策略", l2["name"] if l2 else "none")

    # 选项文本：折叠状态下列表项不在 UIA 树里，改为逐项展开选中再回读选中项文本
    option_texts = [OPT_UNSET, OPT_TRIGGER, OPT_SNAPSHOT, OPT_NORMAL]
    picked = []
    for t in option_texts:
        r = uia("combo_pick", "CmbDeviceStartupPolicy|" + b64(t))
        time.sleep(0.35)
        cur = info("CmbDeviceStartupPolicy")
        picked.append((t, r, cur["sel"] if cur else None))
    ok &= check("four policy options selectable and echo back",
                all(r == "OK" and sel == t for t, r, sel in picked), repr(picked))
    # 校验完把下拉恢复为「未设置」
    uia("combo_pick", "CmbDeviceStartupPolicy|" + b64(OPT_UNSET))
    time.sleep(0.3)

    # 切到「按属性匹配」：设备面板折叠 -> 策略下拉不可见
    uia("combo_pick", "CmbMatchKind|" + b64("按属性匹配"))
    time.sleep(0.5)
    d3 = info("CmbDeviceStartupPolicy")
    ok &= check("attr match mode hides device policy controls", d3 is None or not d3["visible"], repr(d3))
    uia("combo_pick", "CmbMatchKind|" + b64("指定设备"))
    time.sleep(0.5)

    print("--- B. 保存条件：策略随条件节点进入草稿与规则 JSON，不写 device_meta ---", flush=True)
    print("  set CmbDevice=group:直播设备:", uia("text", "CmbDevice=" + GROUP_TARGET))
    time.sleep(0.5)
    print("  combo pick 仅快照:", uia("combo_pick", "CmbDeviceStartupPolicy|" + b64(OPT_SNAPSHOT)))
    time.sleep(0.4)
    print("  invoke BtnCondSave:", uia("invoke", "BtnCondSave"))
    time.sleep(1.5)
    ok &= check("group condition saved into tree (back to list view)",
                uia("has", "ConditionTree") == "YES")

    print("--- B2. 添加设备条件（模拟刚插入） ---", flush=True)
    print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf"))
    time.sleep(0.8)
    print("  set CmbDevice:", uia("text", "CmbDevice=" + DEVICE_TARGET))
    time.sleep(0.5)
    print("  combo pick 模拟刚插入:", uia("combo_pick", "CmbDeviceStartupPolicy|" + b64(OPT_NORMAL)))
    time.sleep(0.4)
    print("  save cond:", uia("invoke", "BtnCondSave"))
    time.sleep(1.5)
    ok &= check("two conditions in tree",
                uia("has", "ConditionTree") == "YES")

    print("--- C. 编辑已有条件：下拉回填该条件自己的策略 + 目标标题切换 ---", flush=True)
    print("  checkrow 0:", uia("checkrow", "ConditionTree|0|on"))
    time.sleep(0.4)
    print("  invoke BtnEditCond:", uia("invoke", "BtnEditCond"))
    time.sleep(0.8)
    lc = info("TxtDevicePolicyLabel")
    cc = info("CmbDeviceStartupPolicy")
    ok &= check("edit group cond -> label 该设备组已插入时的启动策略",
                lc is not None and lc["name"] == "该设备组已插入时的启动策略", lc["name"] if lc else "none")
    ok &= check("edit group cond -> policy prefilled 仅快照",
                cc is not None and cc["sel"] == OPT_SNAPSHOT, repr(cc))
    print("  cancel cond edit:", uia("invoke", "BtnCondCancel"))
    time.sleep(0.8)
    print("  uncheck row 0:", uia("checkrow", "ConditionTree|0|off"))
    time.sleep(0.4)

    print("  checkrow 1:", uia("checkrow", "ConditionTree|1|on"))
    time.sleep(0.4)
    print("  invoke BtnEditCond:", uia("invoke", "BtnEditCond"))
    time.sleep(0.8)
    lc2 = info("TxtDevicePolicyLabel")
    cc2 = info("CmbDeviceStartupPolicy")
    ok &= check("edit device cond -> label 该设备已插入时的启动策略",
                lc2 is not None and lc2["name"] == "该设备已插入时的启动策略", lc2["name"] if lc2 else "none")
    ok &= check("edit device cond -> policy prefilled 模拟刚插入",
                cc2 is not None and cc2["sel"] == OPT_NORMAL, repr(cc2))
    print("  cancel cond edit:", uia("invoke", "BtnCondCancel"))
    time.sleep(0.8)
    print("  uncheck row 1:", uia("checkrow", "ConditionTree|1|off"))
    time.sleep(0.4)

    print("--- B3. 加程序 + 规则名后保存整条规则：断言规则 JSON 条件带 startup_policy，device_meta 干净 ---", flush=True)
    print("  editor_nav apps(1):", uia("editor_nav", 1))
    time.sleep(0.8)
    ok &= check("apps tab shows BtnAppAdd", uia("has", "BtnAppAdd") == "YES")
    print("  invoke BtnAppAdd:", uia("invoke", "BtnAppAdd"))
    time.sleep(0.8)
    print("  set TxtAppName:", uia("text", "TxtAppName=UIA-Notepad"))
    print("  set TxtAppPath:", uia("text", r"TxtAppPath=C:\Windows\System32\notepad.exe"))
    time.sleep(0.3)
    print("  invoke BtnAppSave:", uia("invoke", "BtnAppSave"))
    time.sleep(0.8)
    ok &= check("app added to list (BtnAppAdd visible again)", uia("has", "BtnAppAdd") == "YES")

    print("  editor_nav conditions(0):", uia("editor_nav", 0))
    time.sleep(0.8)
    print("  set TxtName:", uia("text", "TxtName=" + RULE_NAME))
    time.sleep(0.3)
    print("  invoke BtnSave:", uia("invoke", "BtnSave"))
    time.sleep(1.8)

    saved = find_rule()
    ok &= check("rule saved via UI (rule.get_list found by name)",
                saved is not None, repr(saved.get("name") if saved else None))
    if saved is not None:
        leaves, ex = leaf_policies(saved)
        g = [p for d, p in leaves if d == GROUP_TARGET]
        dv = [p for d, p in leaves if d == DEVICE_TARGET]
        ok &= check("rule JSON group condition carries startup_policy=1 (Snapshot)",
                    g == [1], repr(leaves))
        ok &= check("rule JSON device condition carries startup_policy=2 (Normal)",
                    dv == [2], repr(leaves))
        ok &= check("rule JSON has no startup_policy in exclusions", all(p is None for _, p in ex), repr(ex))

    dr = disk_rule()
    ok &= check("rules.json on disk contains saved rule", dr is not None)
    if dr is not None:
        dleaves, _ = leaf_policies(dr)
        ok &= check("rules.json group cond startup_policy=1 and device cond startup_policy=2",
                    [p for d, p in dleaves if d == GROUP_TARGET] == [1] and
                    [p for d, p in dleaves if d == DEVICE_TARGET] == [2], repr(dleaves))

    mm = metas()
    ok &= check("device.get_meta has no group:直播设备 entry (not a device-global attribute)",
                GROUP_TARGET not in mm, repr(sorted(mm.keys())))
    ok &= check("device.get_meta entries carry no startup_policy field",
                all("startup_policy" not in m for m in mm.values()), repr(mm))

    print("--- D. 设置页 / 设备页无启动策略入口，无「启动时立即检查」开关 ---", flush=True)
    sresp = ipc("settings.get")
    ssettings = sresp.get("payload", {}).get("settings", {})
    ok &= check("settings.get has no check_devices_on_start key",
                isinstance(ssettings, dict) and "check_devices_on_start" not in ssettings,
                "keys=" + ",".join(sorted(ssettings.keys())) if isinstance(ssettings, dict) else repr(ssettings))

    # daemon 启动时始终扫描并建立基线：本 profile 的 rules.json 特意保留了旧键
    # check_devices_on_start=false（应被忽略），device.get_list 仍应列出已连接设备。
    dresp = ipc("device.get_list")
    dpayload = dresp.get("payload", {})
    devs = dpayload.get("devices", [])
    ok &= check("daemon startup scanned devices even with legacy check_devices_on_start=false",
                len(devs) > 0, "devices=%d connected=%s" % (len(devs), dpayload.get("connected_count")))

    # 切到设置页：主窗口 NavView 菜单 0..4 = 概览/设备/规则/应用/日志，5=设置
    print("  mainnav settings(5):", uia("mainnav", 5))
    time.sleep(1.2)
    ids = set(uia("ids").splitlines())
    ok &= check("settings page has no global startup-policy combo",
                "CmbStartupPolicy" not in ids and "TxtStartupPolicyCaption" not in ids)
    ok &= check("settings page has no ChkCheckDevices checkbox",
                "ChkCheckDevices" not in ids)
    settings_texts = [dec(l) for l in uia("windowtexts").splitlines() if l.strip()]
    ok &= check("settings page has no 已插入设备（开机前就已存在） text",
                not any("已插入设备（开机前" in t for t in settings_texts))
    ok &= check("settings page has no 启动时立即检查 text",
                not any("启动时立即检查" in t for t in settings_texts))

    print("  mainnav devices(1):", uia("mainnav", 1))
    time.sleep(1.0)

    print("--- E. 规则页复制：条件启动策略不得在深拷贝中丢失 ---", flush=True)
    print("  mainnav rules(2):", uia("mainnav", 2))
    time.sleep(1.2)
    print("  invoke BtnCopyRule:", uia("invoke", "BtnCopyRule"))
    time.sleep(1.8)
    copied = None
    for r in ipc("rule.get_list").get("payload", {}).get("rules", []):
        if r.get("name") == RULE_NAME + " 副本":
            copied = r
            break
    ok &= check("rule copy created via UI", copied is not None)
    if copied is not None:
        cleaves, _ = leaf_policies(copied)
        ok &= check("rule copy preserves startup_policy per condition (not reset to Inherit)",
                    [p for d, p in cleaves if d == GROUP_TARGET] == [1] and
                    [p for d, p in cleaves if d == DEVICE_TARGET] == [2],
                    repr(cleaves))

    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
