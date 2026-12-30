# -*- coding: utf-8 -*-
"""UIA 运行时验收（v1.8.2.2）：启用列表化 + 拔出链文案 + 批量控制。

链路：隔离配置种一条含停止链条目的规则 → 启动 UI 进规则编辑器 →
  1) 编辑器导航「拔出执行链」→ 断言投影区标题「拔出时自动包含的动作」；
  2) 停止链行首出现多选复选框（选择本行）→ 勾选 →
  3) 断言批量工具条出现（全选/批量禁用/批量启用/批量删除/取消选择）→
  4) 取消勾选 → 工具条消失。
"""
import base64
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-rowtoggle")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.RowToggleTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

RESULTS = []


def check(name, cond):
    print("ASSERT %-52s : %s" % (name, "PASS" if cond else "FAIL"), flush=True)
    RESULTS.append((name, bool(cond)))


def pids_all(exe_name):
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + exe_name, "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    found = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == exe_name.lower():
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found


def b64n(s):
    return base64.b64encode(s.encode("utf-8")).decode("ascii")


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    # 种子：条件（定时源，免设备依赖）+ 启动链等待步骤 + 停止链一个等待步骤。
    # 停止链条目让拔出链列表非空，行首复选框与批量工具条才有测试前提。
    seed_condition = {
        "id": "cond_seed", "enabled": True,
        "source": {"type": "schedule", "schedule_minute": 480, "schedule_days_mask": 127},
    }
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_rowtoggle", "name": "拔出链批量验收", "description": "",
                   "enabled": True, "priority": 0,
                   "conditions": {"logic": "AND", "conditions": [seed_condition]},
                   "exclusions": {"logic": "OR", "conditions": []},
                   "start_chain": {"parallel": True, "items": [
                       {"kind": "action", "enabled": True, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 0}}]},
                   "stop_chain": {"parallel": True, "items": [
                       {"kind": "action", "enabled": True, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 800}},
                       {"kind": "action", "enabled": False, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 300}}]}}],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    env["HL_NO_SINGLEINSTANCE"] = "1"
    ui_before = pids_all("PlugOrbit.exe")
    daemon_before = pids_all("PlugOrbit.Daemon.exe")
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = pids_all("PlugOrbit.exe") - ui_before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start")
            return 2
        time.sleep(7)
        print("UI pid:", pid, flush=True)

        # 进编辑器：点规则行「编辑」按钮
        print("  edit rule:", sp.uia("textbtn", b64n("编辑"), pid), flush=True)
        time.sleep(2.5)
        sp.uia("focus", "", pid)
        time.sleep(0.5)

        # 1. 拔出执行链页签（EditorNav index 3）
        nav = sp.uia("editor_nav", 3, pid)
        print("  editor_nav stop:", nav, flush=True)
        time.sleep(1.5)

        # namefind：按 Name 在整窗找任意控件（Button/TextBlock/CheckBox 均可），
        # 只查找不点击——R2 标题是 TextBlock、R4 只需存在性判断，用 textbtn 会误触按钮。
        namefind_script = r"""
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $pidCond)
if ($null -eq $win) { Write-Output 'NOWINDOW'; exit 0 }
$want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($env:HL_UIA_ARG))
# WinUI 3 下 NamePropertyCondition 对 Button 漏检（控件存在但返回 0），
# 统一用 TrueCondition 全量遍历 + 客户端精确过滤，避免「不存在」断言假阴性。
$els = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                    [System.Windows.Automation.Condition]::TrueCondition)
$any = $false
for ($i = 0; $i -lt $els.Count; $i++) {
    if ($els.Item($i).Current.Name -ceq $want) {
        $any = $true
        if (-not $els.Item($i).Current.IsOffscreen) { Write-Output 'OK'; exit 0 }
    }
}
if ($any) { Write-Output 'OFFSCREEN' } else { Write-Output 'NOTFOUND' }
"""
        def namefind(name):
            e = dict(os.environ)
            e["HL_UIA_PID"] = str(pid)
            e["HL_UIA_ARG"] = base64.b64encode(name.encode("utf-8")).decode("ascii")
            r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                "-Command", namefind_script], capture_output=True, text=True,
                               encoding="utf-8", errors="replace", env=e)
            return (r.stdout or "").strip()

        # 投影区标题是 TextBlock（非 Button），namefind 按 Name 找任意控件
        check("R2 拔出链投影区标题(拔出时自动包含的动作)",
              namefind("拔出时自动包含的动作") == "OK")
        check("R2b 旧标题已不存在", namefind("停止时自动包含的动作") != "OK")

        # 2. 停止链行内复选框（行首「选择本行」）；textbtn 用 Name 匹配可点击元素
        #    复选框 Name=选择本行；先统计个数
        # 用 info 探测:通过 toggle 动作找不到 id（模板内无 AutomationId），改走名称点击路径:
        # sp.uia 无 name-toggle 动作 → 直接在 UIA 脚本里扩展。此处用 textbtn 点击（复选框支持 Invoke? 不支持）。
        # 改法：toggle 动作按 id 找。行内复选框无 id → 用本文件自己的 UIA 片段按 Name toggle。
        toggle_script = r"""
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition(
    [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)
$win = $root.FindFirst([System.Windows.Automation.TreeScope]::Children, $pidCond)
if ($null -eq $win) { Write-Output 'NOWINDOW'; exit 0 }
$cbCond = New-Object System.Windows.Automation.AndCondition(
    (New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::CheckBox)), $pidCond)
$cbs = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants, $cbCond)
$count = 0
$hit = $null
for ($i = 0; $i -lt $cbs.Count; $i++) {
    if ($cbs.Item($i).Current.Name -eq '选择本行') { $count++ }
}
if ($count -eq 0) { Write-Output 'CB0'; exit 0 }
for ($i = 0; $i -lt $cbs.Count; $i++) {
    $c = $cbs.Item($i)
    if ($c.Current.Name -ne '选择本行') { continue }
    # 取消勾选不限 IsOffscreen：工具条出现后可能把下方行挤出视口，
    # 若跳过它们会留下未取消的行，导致工具条不消失（假失败）。
    if ($env:HL_UIA_ARG -eq 'on' -and $c.Current.IsOffscreen) { continue }
    try {
        $tp = $c.GetCurrentPattern([System.Windows.Automation.TogglePattern]::Pattern)
        if ($env:HL_UIA_ARG -eq 'on' -and $tp.Current.ToggleState -ne [System.Windows.Automation.ToggleState]::On) { $tp.Toggle() }
        elseif ($env:HL_UIA_ARG -eq 'off' -and $tp.Current.ToggleState -ne [System.Windows.Automation.ToggleState]::Off) { $tp.Toggle() }
    } catch { Write-Output ('ERR:' + $_.Exception.Message); exit 0 }
}
Write-Output ('OK:' + $count)
"""
        def toggle_row(state):
            e = dict(os.environ)
            e["HL_UIA_PID"] = str(pid)
            e["HL_UIA_ARG"] = state
            r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                                "-Command", toggle_script], capture_output=True, text=True,
                               encoding="utf-8", errors="replace", env=e)
            return (r.stdout or "").strip()

        r = toggle_row("on")
        print("  toggle on:", r, flush=True)
        check("R3 停止链行内多选复选框存在", r.startswith("OK:"))
        time.sleep(1.0)

        # 3. 批量工具条出现（namefind 只查找不点击，无副作用）
        r4a = namefind("全选")
        print("  R4a probe:", r4a, flush=True)
        check("R4a 批量工具条出现(全选)", r4a == "OK")
        check("R4b 批量禁用按钮可见", namefind("批量禁用") == "OK")
        check("R4c 批量启用按钮可见", namefind("批量启用") == "OK")
        check("R4d 批量删除按钮可见", namefind("批量删除") == "OK")

        # 4. 取消勾选 → 工具条消失
        r_off = toggle_row("off")
        time.sleep(1.0)
        r5 = namefind("批量禁用")
        print("  toggle off:", r_off, "R5 probe:", r5, flush=True)
        check("R5 取消勾选后工具条消失", r5 != "OK")

        passed = sum(1 for _, ok in RESULTS if ok)
        print("==== %d/%d passed ====" % (passed, len(RESULTS)))
        return 0 if passed == len(RESULTS) else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.5)
        for d in pids_all("PlugOrbit.Daemon.exe") - daemon_before:
            subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)


if __name__ == "__main__":
    sys.exit(main())
