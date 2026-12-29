# -*- coding: utf-8 -*-
"""第 19 轮文案统一运行时验收（隔离实例）。

查询方式说明：WinUI 3 的 UIA provider 对 NameProperty 字符串 PropertyCondition
匹配不可靠（实测 FindAll(Name=X) 返回 0，而控件存在），故统一改用
TrueCondition 全量遍历 + 客户端 Name 过滤（verify 诊断实测可靠）。

链路：种带启动链/拔出链条目的规则 → HL_UI_PAGE=RulePage → 点规则行「编辑」→
  A1 旧「设备断开时 · 本程序的停止策略」不再出现在 UIA 树中
  A2 旧「断开时动作」「断开时启动的程序（自定义动作）」Header 已清除
  A3 概览行计数统一「N 项」，无「附加项」残留
  A4 拔出链页签投影区标题「拔出时自动包含的动作」（第 18 轮回归）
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
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-disc-l10n")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.DiscL10nTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

RESULTS = []


def check(name, cond):
    print("ASSERT %-52s : %s" % (name, "PASS" if cond else "FAIL"), flush=True)
    RESULTS.append((name, bool(cond)))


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


def b64n(s):
    return base64.b64encode(s.encode("utf-8")).decode("ascii")


# TrueCondition 全量遍历 + 客户端过滤：mode=find(存在性)/click(Button Invoke)/texts(按钮清单)
NAMEFIND_SCRIPT = r"""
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
    if ($e.Current.Name -cne $want) { continue }
    if ($mode -eq 'texts') {
        Write-Output ('HIT ' + $e.Current.ControlType.ProgrammaticName + ' OFF=' + $e.Current.IsOffscreen)
        continue
    }
    if ($e.Current.IsOffscreen) { continue }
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
if ($mode -eq 'texts') { Write-Output 'NONE' } else { Write-Output 'NOTFOUND' }
"""


def uia_custom(pid, mode, name):
    e = dict(os.environ)
    e["HL_UIA_PID"] = str(pid)
    e["HL_UIA_ARG"] = b64n(name)
    e["HL_UIA_MODE"] = mode
    r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                        "-Command", NAMEFIND_SCRIPT], capture_output=True, text=True,
                       encoding="utf-8", errors="replace", env=e)
    return (r.stdout or "").strip()


def namefind(pid, name):
    return uia_custom(pid, "find", name)


def click_name(pid, name):
    return uia_custom(pid, "click", name)


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    seed_condition = {
        "id": "cond_seed", "enabled": True,
        "source": {"type": "schedule", "schedule_minute": 480, "schedule_days_mask": 127},
    }
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_discl10n", "name": "拔出文案验收", "description": "",
                   "enabled": True, "priority": 0,
                   "conditions": {"logic": "AND", "conditions": [seed_condition]},
                   "exclusions": {"logic": "OR", "conditions": []},
                   "start_chain": {"parallel": True, "items": [
                       {"kind": "action", "enabled": True, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 0}}]},
                   "stop_chain": {"parallel": True, "items": [
                       {"kind": "action", "enabled": True, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 800}}]}}],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    env["HL_NO_SINGLEINSTANCE"] = "1"
    before = pids_all()
    daemon_before = pids_all()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    pid = None
    try:
        for _ in range(40):
            new = pids_all() - before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start")
            return 2
        time.sleep(8)
        print("UI pid:", pid, flush=True)

        # 进编辑器：先 focus 置前再点规则行「编辑」按钮（客户端过滤点击）
        sp.uia("focus", "", pid)
        time.sleep(0.5)
        r = click_name(pid, "编辑")
        print("  edit rule:", r, flush=True)
        if r != "OK":
            time.sleep(2)
            sp.uia("focus", "", pid)
            r = click_name(pid, "编辑")
            print("  edit rule retry:", r, flush=True)
        time.sleep(2.5)

        # A3：概览行计数——UIA Name 只暴露行主文本（Category），「N 项」Description
        # 不进 UIA 树，存在性由静态断言 A15 覆盖；此处验证两个链分类行渲染 + 无「附加项」残留
        check("A3 概览含「插入执行链」行", namefind(pid, "插入执行链") == "OK")
        check("A3b 概览含「拔出执行链」行", namefind(pid, "拔出执行链") == "OK")
        check("A3c 概览无「附加项」残留", namefind(pid, "附加项") != "OK")

        # A1/A2：旧文案不存在（残留必显示于表单/投影区）
        check("A1 旧「设备断开时 · 本程序的停止策略」已清除",
              namefind(pid, "设备断开时 · 本程序的停止策略") != "OK")
        check("A2 旧「断开时动作」Header 已清除", namefind(pid, "断开时动作") != "OK")
        check("A2b 旧「断开时启动的程序」Header 已清除",
              namefind(pid, "断开时启动的程序（自定义动作）") != "OK")

        # A4：第 18 轮回归——拔出链投影区标题
        nav = sp.uia("editor_nav", 3, pid)
        time.sleep(1.5)
        check("A4 拔出链投影区标题(拔出时自动包含的动作)",
              namefind(pid, "拔出时自动包含的动作") == "OK")
        check("A4b 旧「停止时」标题不存在", namefind(pid, "停止时自动包含的动作") != "OK")

    finally:
        subprocess.run(["taskkill", "/PID", str(pid or 0), "/F"], capture_output=True)
        time.sleep(1)
        for p in pids_all() - before:
            subprocess.run(["taskkill", "/PID", str(p), "/F"], capture_output=True)
        print("cleanup done, remaining:", pids_all() - before or "none")

    npass = sum(1 for _, ok in RESULTS if ok)
    print("==== %d/%d passed ====" % (npass, len(RESULTS)))
    return 0 if npass == len(RESULTS) else 1


if __name__ == "__main__":
    sys.exit(main())
