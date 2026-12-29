# -*- coding: utf-8 -*-
"""v1.8.0 截图验收：抓三个关键状态——启动链列表/类型选择页/程序编辑页。"""
import importlib.util
import json
import os
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-shot")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.ShotTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

OUT = os.path.join(ROOT, "artifacts", "screenshots-v180")

PS_SHOT = r"""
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
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
}
'@
$target = [uint32]$env:SHOT_PID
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
Write-Output 'OK'
"""


def shot(pid, path):
    env = dict(os.environ)
    env["SHOT_PID"] = str(pid)
    env["SHOT_OUT"] = path
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", PS_SHOT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=env)
    print("shot:", (r.stdout or r.stderr or "").strip(), "->", os.path.basename(path), flush=True)


def main():
    os.makedirs(OUT, exist_ok=True)
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    _daemon_before = daemon_pids_before()
    _ui_before = pids_all_ui()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        # 只认「本脚本新拉起的 UI pid」：机器上可能已有用户手动实例，
        # 按映像名找 pid 会误抓用户实例、把验收操作打到真实数据上。
        pid = None
        for _ in range(40):
            new = pids_all_ui() - _ui_before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start (single-instance mutex may have rejected a second instance; "
                  "close the existing PlugOrbit window and rerun)")
            return 2
        time.sleep(6)
        print("UI pid:", pid, flush=True)

        sp.uia("invoke", "BtnNew", pid); time.sleep(1.5)
        sp.uia("editor_nav", 2, pid); time.sleep(1.2)  # 启动执行链
        shot(pid, os.path.join(OUT, "01-start-chain-list.png"))
        print("shot 01 ok", flush=True)

        sp.uia("invoke", "BtnChainAdd", pid); time.sleep(1.0)
        shot(pid, os.path.join(OUT, "02-chain-add-menu.png"))
        print("shot 02 ok", flush=True)

        sp.uia("menuclick", "id:BtnPickApp", pid); time.sleep(1.0)
        shot(pid, os.path.join(OUT, "03-app-edit-page.png"))
        print("shot 03 ok", flush=True)

        sp.uia("invoke", "BtnAppCancel", pid); time.sleep(1.0)
        sp.uia("editor_nav", 3, pid); time.sleep(1.2)  # 停止执行链
        shot(pid, os.path.join(OUT, "04-stop-chain.png"))
        print("shot 04 ok", flush=True)
        return 0
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)   # 等 UI 退出、看门狗停止，再清理它拉起的 daemon
        kill_new_daemons(_daemon_before)


if __name__ == "__main__":
    sys.exit(main())
