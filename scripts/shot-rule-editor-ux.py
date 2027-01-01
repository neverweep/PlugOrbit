# -*- coding: utf-8 -*-
"""规则编辑器 UX 实机截图验收（可指定窗口尺寸 / 输出目录）。

用法：
  python scripts/shot-rule-editor-ux.py --out artifacts/screenshots-rule-editor-ux-before --width 1600 --height 900
  python scripts/shot-rule-editor-ux.py --out artifacts/screenshots-rule-editor-ux-after --width 1920 --height 1080
  python scripts/shot-rule-editor-ux.py --out artifacts/screenshots-rule-editor-ux-1440 --width 2560 --height 1440

隔离档案：artifacts/ui-autotest-editor-ux + HL_IPC_PIPE，只清理本次启动的进程。
"""
import argparse
import base64
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-editor-ux")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.EditorUxTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(cg)

daemon_pids = cg.daemon_pids
cg.PIPE = PIPE


def ui_pids():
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


PS_ACTION = r"""
[Console]::OutputEncoding = [Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$targetPid = [int]$env:HL_UIA_PID
$cond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, $targetPid)
$wins = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cond)
if ($wins.Count -eq 0) { Write-Output 'NOWIN'; exit 0 }
$win = $wins.Item(0)
$action = $env:HL_UIA_ACTION
$arg = $env:HL_UIA_ARG
function FindById($id) {
    return $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $id)))
}
function ShowEl($e) {
    try {
        $sp = $e.GetCurrentPattern([System.Windows.Automation.ScrollItemPattern]::Pattern)
        $sp.ScrollIntoView()
    } catch {}
}
switch ($action) {
  'invoke' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    try { $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'nav' {
    $nav = FindById 'EditorNav'
    if ($null -eq $nav) { Write-Output 'NOEDITORNAV'; exit 0 }
    $hosts = $nav.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::AutomationIdProperty, 'MenuItemsHost')))
    if ($hosts.Count -eq 0) { Write-Output 'NOHOST'; exit 0 }
    $items = $hosts.Item(0).FindAll([System.Windows.Automation.TreeScope]::Children,
        (New-Object System.Windows.Automation.PropertyCondition(
            [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
            [System.Windows.Automation.ControlType]::ListItem)))
    $idx = [int]$arg
    if ($idx -ge $items.Count) { Write-Output ('NAVCOUNT:' + $items.Count); exit 0 }
    try { $items.Item($idx).GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'focus' {
    try {
      Add-Type -AssemblyName Microsoft.VisualBasic
      [Microsoft.VisualBasic.Interaction]::AppActivate([int]$env:HL_UIA_PID) | Out-Null
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'enav' {
    # SelectorBar 不向 UIA 暴露 EditorNav AutomationId，且 Invoke/Select 不触发
    # SelectionChanged：按已知导航项名称定位 ListItem 并做真实鼠标点击。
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
      Add-Type -Name MouseClick -Namespace Win32 -MemberDefinition @'
[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
[DllImport("user32.dll")] public static extern void mouse_event(uint dwFlags, uint dx, uint dy, uint dwData, UIntPtr dwExtraInfo);
'@ -ErrorAction Stop
    } catch { }
    $r = $target.Current.BoundingRectangle
    [void][Win32.MouseClick]::SetCursorPos([int]($r.Left + $r.Width / 2), [int]($r.Top + $r.Height / 2))
    [Win32.MouseClick]::mouse_event(0x0002, 0, 0, 0, [UIntPtr]::Zero)
    [Win32.MouseClick]::mouse_event(0x0004, 0, 0, 0, [UIntPtr]::Zero)
    Write-Output 'OK'
  }
  'expand' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    try {
      $ecp = $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
      if ($ecp.Current.ExpandCollapseState -ne [System.Windows.Automation.ExpandCollapseState]::Expanded) { $ecp.Expand() }
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'combo' {
    $parts = $arg.Split('|', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    try { $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern).Expand() }
    catch { Write-Output ('OPENERR:' + $_.Exception.Message); exit 0 }
    Start-Sleep -Milliseconds 400
    $want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($parts[1]))
    $c1 = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::ListItem)
    $c2 = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::ComboBoxItem)
    $items = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants,
        (New-Object System.Windows.Automation.OrCondition($c1, $c2)))
    $hit = $null
    for ($i = 0; $i -lt $items.Count; $i++) {
      if ($items.Item($i).Current.Name -eq $want) { $hit = $items.Item($i); break }
    }
    if ($null -eq $hit) { Write-Output ('NOITEM:' + $items.Count + '|' + $want); exit 0 }
    try { $hit.GetCurrentPattern([System.Windows.Automation.SelectionItemPattern]::Pattern).Select(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'collapse' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $ecp = $e.GetCurrentPattern([System.Windows.Automation.ExpandCollapsePattern]::Pattern)
      if ($ecp.Current.ExpandCollapseState -ne [System.Windows.Automation.ExpandCollapseState]::Collapsed) { $ecp.Collapse() }
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'text' {
    $parts = $arg.Split('|', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    $val = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($parts[1]))
    try { $e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).SetValue($val); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'check' {
    $parts = $arg.Split('|', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    $want = $parts[1] -eq 'on'
    try {
      $tp = $e.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
      if (($tp.Current.ToggleState -eq [System.Windows.Automation.ToggleState]::On) -ne $want) { $tp.Toggle() }
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'scroll' {
    $e = FindById 'EditorScroll'
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try {
      $sp = $e.GetCurrentPattern([System.Windows.Automation.ScrollPattern]::Pattern)
      $sp.SetScrollPercent(-1, [double]$arg)
      Write-Output 'OK'
    } catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'info' {
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    ShowEl $e
    Start-Sleep -Milliseconds 120
    $r = $e.Current.BoundingRectangle
    $nm = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($e.Current.Name))
    $vl = ''
    try { $vl = [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value)) } catch {}
    Write-Output ("OFF=" + $e.Current.IsOffscreen + " EN=" + $e.Current.IsEnabled + " RECT=" + [int]$r.Width + "x" + [int]$r.Height + " NAME=" + $nm + " VAL=" + $vl)
  }
}
"""


def uia(action, arg, pid):
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(pid)
    env["HL_UIA_ACTION"] = action
    env["HL_UIA_ARG"] = str(arg)
    res = ""
    for attempt in range(2):
        r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                            "-Command", PS_ACTION], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", env=env)
        res = (r.stdout or r.stderr or "").strip()
        if res != "NOWIN":
            break
        time.sleep(0.4)
    if os.environ.get("SHOT_UIA_VERBOSE") == "1":
        print(f"  uia {action} {str(arg)[:40]}: {res}", flush=True)
    return res


def b64(text):
    return base64.b64encode(text.encode("utf-8")).decode("ascii")


PS_SHOT = r"""
[Console]::OutputEncoding = [Text.Encoding]::UTF8
Add-Type -AssemblyName System.Drawing
Add-Type @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class W32 {
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, IntPtr l);
    public delegate bool EnumWindowsProc(IntPtr h, IntPtr l);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr h);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetWindowText(IntPtr h, StringBuilder s, int n);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr h, out uint pid);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] public static extern bool MoveWindow(IntPtr h, int x, int y, int w, int ht, bool repaint);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int nCmdShow);
    [DllImport("shcore.dll")] public static extern int SetProcessDpiAwareness(int level);
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
'@
[void][W32]::SetProcessDpiAwareness(2)
$target = [uint32]$env:SHOT_PID
$W = [int]$env:SHOT_W
$H = [int]$env:SHOT_H
$script:found = [IntPtr]::Zero
$cb = [W32+EnumWindowsProc]{ param($h, $l)
    $p = 0
    [void][W32]::GetWindowThreadProcessId($h, [ref]$p)
    if ($p -eq $target -and [W32]::IsWindowVisible($h)) {
        $sb = New-Object System.Text.StringBuilder 256
        [void][W32]::GetWindowText($h, $sb, 256)
        if ($sb.ToString() -like '*PlugOrbit*') { $script:found = $h; return $false }
    }
    return $true
}
[void][W32]::EnumWindows($cb, [IntPtr]::Zero)
if ($script:found -eq [IntPtr]::Zero) { Write-Output 'NOWINDOW'; exit 0 }
if ($W -gt 0 -and $H -gt 0) {
    [void][W32]::ShowWindow($script:found, 9)
    [void][W32]::MoveWindow($script:found, 0, 0, $W, $H, $true)
    Start-Sleep -Milliseconds 800
}
$r = New-Object W32+RECT
[void][W32]::GetWindowRect($script:found, [ref]$r)
$w = $r.Right - $r.Left; $h = $r.Bottom - $r.Top
if ($w -le 0 -or $h -le 0) { Write-Output 'BADSIZE'; exit 0 }
$bmp = New-Object System.Drawing.Bitmap $w, $h
$g = [System.Drawing.Graphics]::FromImage($bmp)
$dc = $g.GetHdc()
[void][W32]::PrintWindow($script:found, $dc, 2)
$g.ReleaseHdc($dc); $g.Dispose()
$bmp.Save($env:SHOT_OUT, [System.Drawing.Imaging.ImageFormat]::Png)
$bmp.Dispose()
Write-Output ("OK ${w}x${h} (req ${W}x${H})")
"""


def shot(pid, path, width, height):
    env = dict(os.environ)
    env["SHOT_PID"] = str(pid)
    env["SHOT_OUT"] = path
    env["SHOT_W"] = str(width)
    env["SHOT_H"] = str(height)
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", PS_SHOT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=env)
    print("shot:", (r.stdout or r.stderr or "").strip(), "->", os.path.basename(path), flush=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "artifacts", "screenshots-rule-editor-ux"))
    ap.add_argument("--width", type=int, default=1600)
    ap.add_argument("--height", type=int, default=900)
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = []
    cfg["device_meta"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    env["HL_NO_SINGLEINSTANCE"] = "1"
    _daemon_before = daemon_pids()
    _ui_before = ui_pids()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = ui_pids() - _ui_before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start")
            return 2
        time.sleep(6)
        print("UI pid:", pid, flush=True)

        uia("invoke", "BtnNew", pid); time.sleep(1.5)
        shot(pid, os.path.join(args.out, "01-editor-toolbar.png"), args.width, args.height)

        uia("nav", 1, pid); time.sleep(1.2)   # 触发条件
        shot(pid, os.path.join(args.out, "02-condition-list.png"), args.width, args.height)

        uia("invoke", "BtnAddLeaf", pid); time.sleep(1.0)
        shot(pid, os.path.join(args.out, "03-condition-basic.png"), args.width, args.height)

        uia("combo", "CmbMatchKind|" + b64("按属性匹配"), pid); time.sleep(0.8)
        uia("expand", "ExpCondAdvanced", pid); time.sleep(0.8)
        shot(pid, os.path.join(args.out, "04-condition-attr-advanced.png"), args.width, args.height)

        uia("combo", "CmbSpecificKind|" + b64("同类设备接入数量"), pid); time.sleep(0.8)
        uia("scroll", 100, pid); time.sleep(0.6)
        shot(pid, os.path.join(args.out, "05-condition-count.png"), args.width, args.height)

        uia("focus", "", pid); time.sleep(0.3)
        uia("enav", 4, pid); time.sleep(0.8)   # 执行策略（P2 语义分组）
        uia("scroll", 0, pid); time.sleep(0.4)
        shot(pid, os.path.join(args.out, "06-execution-policy.png"), args.width, args.height)
        uia("check", "ChkExecTimeWindow|on", pid); time.sleep(0.6)
        uia("scroll", 100, pid); time.sleep(0.5)
        shot(pid, os.path.join(args.out, "07-execution-timewindow.png"), args.width, args.height)
        return 0
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for d in set(daemon_pids()) - _daemon_before:
            try:
                os.kill(d, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
