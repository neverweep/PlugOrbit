# -*- coding: utf-8 -*-
"""实机 UIA 验收（隔离实例）：设置页通知开关 + MCP 提示词与一键复制。

验证：
  A1 设置页出现「启用 Windows 通知 / 运行成功 / 运行失败（含部分失败）/ 测试通知」
  A2 点击「测试通知」→ 状态显示「测试通知已发送」（daemon 侧 WinRT Toast 投递成功）
  A3 MCP 页出现「提示词（给 AI 代理）」与「复制提示词」按钮
  A4 提示词含当前端口 127.0.0.1:9388 与用户要求的说明文本
  A5 点击「复制提示词」→ 剪贴板内容与提示词一致
  A6 页面无「复制下面整段」说明、提示词无「注意：」、复制按钮位于提示词左侧
"""
import base64
import ctypes
import json
import os
import shutil
import struct
import subprocess
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-notify-mcp")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.NotifyMcpUi"
DAEMON = os.path.join(ROOT, "release", "PlugOrbit.Daemon.exe")
UI = os.path.join(ROOT, "release", "PlugOrbit.exe")
RESULTS = []


def check(name, cond, extra=""):
    print("ASSERT %-52s : %s %s" % (name, "PASS" if cond else "FAIL", extra), flush=True)
    RESULTS.append((name, bool(cond)))


def b64n(s):
    return base64.b64encode(s.encode("utf-8")).decode("ascii")


UIA_SCRIPT = r"""
[Console]::OutputEncoding = [Text.Encoding]::UTF8
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $pidCond)
if ($null -eq $win) { Write-Output 'NOWINDOW'; exit 0 }
$want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($env:HL_UIA_ARG))
$all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                    [System.Windows.Automation.Condition]::TrueCondition)
$mode = $env:HL_UIA_MODE
for ($i = 0; $i -lt $all.Count; $i++) {
    $e = $all.Item($i)
    if ($mode -eq 'contains') {
        if ($e.Current.Name -notlike ('*' + $want + '*')) { continue }
        Write-Output ('HIT ' + $e.Current.ControlType.ProgrammaticName + ' | ' + $e.Current.Name)
        continue
    }
    if ($mode -eq 'value') {
        try {
            $vp = $e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
            $v = $vp.Current.Value
            if ($v -like ('*' + $want + '*')) {
                Write-Output ('HIT ' + $e.Current.ControlType.ProgrammaticName + ' | ' + $v)
                exit 0
            }
        } catch {}
        continue
    }
    if ($mode -eq 'rect') {
        $v = ''
        if ($e.Current.Name -cne $want) {
            try { $v = $e.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern).Current.Value } catch {}
            if ($v -notlike ('*' + $want + '*')) { continue }
        }
        $r = $e.Current.BoundingRectangle
        Write-Output ('RECT ' + [int]$r.X + ',' + [int]$r.Y + ',' + [int]$r.Width + ',' + [int]$r.Height)
        exit 0
    }
    if ($e.Current.Name -cne $want) { continue }
    if ($mode -eq 'scrollclick') {
        try {
            $sp = $e.GetCurrentPattern([System.Windows.Automation.ScrollItemPattern]::Pattern)
            $sp.ScrollIntoView()
        } catch {}
        try {
            $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
            Write-Output 'OK'
        } catch { Write-Output ('ERR:' + $_.Exception.Message) }
        exit 0
    }
    if ($mode -eq 'click' -and $e.Current.IsOffscreen) { continue }
    if ($mode -eq 'click') {
        try {
            $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke()
            Write-Output 'OK'
        } catch { Write-Output ('ERR:' + $_.Exception.Message) }
        exit 0
    }
    Write-Output 'OK'
    exit 0
}
if ($mode -eq 'contains') { Write-Output 'NONE' } else { Write-Output 'NOTFOUND' }
"""


def uia(pid, mode, name):
    e = dict(os.environ)
    e.update({"HL_UIA_PID": str(pid), "HL_UIA_ARG": b64n(name), "HL_UIA_MODE": mode})
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", UIA_SCRIPT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=e)
    return (r.stdout or "").strip()


def pids_all():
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


_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def wait_pipe(timeout=15):
    deadline = time.time() + timeout
    while time.time() < deadline:
        h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
        if h and h != wintypes.HANDLE(-1).value:
            _k32.CloseHandle(h)
            return True
        time.sleep(0.3)
    return False


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True,
                     "mcp_enabled": True, "mcp_port": 9388, "mcp_token": "",
                     "notifications_enabled": True, "notify_on_success": True,
                     "notify_on_failure": True},
        "rules": [],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env.update({"HL_CONFIG_DIR": CONFIG_DIR, "HL_IPC_PIPE": PIPE,
                "HL_NO_SINGLEINSTANCE": "1"})
    daemon = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    env["HL_UI_PAGE"] = "SettingsPage"
    before = pids_all()
    ui = subprocess.Popen([UI], cwd=os.path.dirname(UI), env=env)
    try:
        assert wait_pipe(), "daemon pipe not ready"
        pid = None
        for _ in range(40):
            new = pids_all() - before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            check("UI launched", False)
            return 2
        time.sleep(7)
        print("UI pid:", pid, flush=True)

        for label in ("启用 Windows 通知", "运行成功", "运行失败（含部分失败）", "测试通知"):
            check("A1 Settings has " + label, uia(pid, "find", label) == "OK")

        click = uia(pid, "scrollclick", "测试通知")
        time.sleep(2.0)
        check("A2 test notification status", uia(pid, "find", "测试通知已发送") == "OK",
              "click=" + click)

        # 用 HL_UI_PAGE=McpPage 起独立 UI 实例直接验收 MCP 页
        ui.terminate()
        try: ui.wait(timeout=5)
        except Exception: pass
        env["HL_UI_PAGE"] = "McpPage"
        before2 = pids_all()
        ui = subprocess.Popen([UI], cwd=os.path.dirname(UI), env=env)
        pid = None
        for _ in range(40):
            new = pids_all() - before2
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            check("MCP UI launched", False)
            return 2
        time.sleep(7)
        check("A3 MCP prompt expander", uia(pid, "find", "提示词（给 AI 代理）") == "OK")
        check("A3 MCP copy button", uia(pid, "find", "复制提示词") == "OK")
        hits = uia(pid, "contains", "127.0.0.1:9388")
        check("A4 prompt has configured port", "127.0.0.1:9388" in hits, hits[:160])
        hits2 = uia(pid, "value", "PlugOrbit 是硬件事件驱动的自动化工具")
        check("A4 prompt has required text", "PlugOrbit 是硬件事件驱动的自动化工具" in hits2,
              hits2[:160])

        click2 = uia(pid, "scrollclick", "复制提示词")
        time.sleep(1.0)
        check("A5 copy status", uia(pid, "find", "提示词已复制到剪贴板") == "OK",
              "click=" + click2)
        clip = subprocess.run(["powershell.exe", "-NoProfile", "-Command", "[Console]::OutputEncoding = [Text.Encoding]::UTF8; Get-Clipboard -Raw"],
                              capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
        check("A5 clipboard contains prompt", "127.0.0.1:9388" in clip and "MCP 工具" in clip,
              clip[:140].replace("\n", " "))
        check("A6 no '复制下面整段' caption", uia(pid, "contains", "复制下面整段") == "NONE")
        check("A6 no '注意：' in prompt", "注意：" not in clip, clip[:140].replace("\n", " "))
        rbtn = uia(pid, "rect", "复制提示词")
        rprompt = uia(pid, "rect", "PlugOrbit 是硬件事件驱动的自动化工具")
        def rect_xywh(s):
            parts = s.replace("RECT ", "").split(",")
            return tuple(int(v) for v in parts) if len(parts) == 4 else None
        rb, rp = rect_xywh(rbtn), rect_xywh(rprompt)
        # 按钮左边缘与提示词文本框左对齐（不再贴右侧），且按钮右侧远未到文本框右边缘
        check("A6 copy button left of prompt",
              rb is not None and rp is not None and
              abs(rb[0] - rp[0]) <= 20 and rb[0] + rb[2] < rp[0] + rp[2] - 200,
              "btn=%s prompt=%s" % (rbtn, rprompt))
    finally:
        for p in (ui, daemon):
            try:
                p.terminate()
                p.wait(timeout=5)
            except Exception:
                pass
    bad = [n for n, ok in RESULTS if not ok]
    print("SUMMARY: %d/%d PASS" % (len(RESULTS) - len(bad), len(RESULTS)))
    return 1 if bad else 0


if __name__ == "__main__":
    raise SystemExit(main())
