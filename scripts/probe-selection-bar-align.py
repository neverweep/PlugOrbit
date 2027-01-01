# -*- coding: utf-8 -*-
"""运行时验证：选择工具条「已选 N 项」与同行按钮是否垂直居中对齐。

复用 verify-startup-policy-ui.py 的 UIA 动作框架；隔离档案只清理本次启动的进程。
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
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-selbar-align")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.SelBarAlignTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

EXTRA = r"""
  'align' {
    $status = FindById 'StatusToastText'
    $bar = FindById 'CondSelectionBar'
    if ($null -eq $status -or $null -eq $bar) { Write-Output 'NOTFOUND'; exit 0 }
    $btnCond = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Button)
    $btns = $bar.FindAll([System.Windows.Automation.TreeScope]::Descendants, $btnCond)
    $centers = @()
    for ($i = 0; $i -lt $btns.Count; $i++) {
      $r = $btns.Item($i).Current.BoundingRectangle
      $centers += ($r.Top + $r.Height / 2.0)
      Write-Output ("BTN=" + $btns.Item($i).Current.Name + " CY=" + ($r.Top + $r.Height / 2.0) + " H=" + $r.Height)
    }
    $min = ($centers | Measure-Object -Minimum).Minimum
    $max = ($centers | Measure-Object -Maximum).Maximum
    $rs = $status.Current.BoundingRectangle
    $toast = FindById 'ToastText'
    Write-Output ("STATUS=" + (B64 $status.Current.Name))
    Write-Output ("SRECT=" + $rs.Top + "," + $rs.Bottom)
    if ($toast -ne $null) {
      $rt = $toast.Current.BoundingRectangle
      Write-Output ("TRECT=" + $rt.Top + "," + $rt.Bottom)
    }
    Write-Output ("DELTA=" + [Math]::Abs($max - $min))
    if ((FindById 'TxtCondSelCount') -ne $null) { Write-Output 'INLINE_COUNT_STILL_PRESENT' }
  }
"""
_head, _ = sp.ACTION_SCRIPT.rsplit("}", 1)
sp.ACTION_SCRIPT = _head + EXTRA + "\n}\n"


def ui_pids():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PlugOrbit.exe",
                          "/FO", "CSV", "/NH"], capture_output=True, text=True,
                         encoding="utf-8", errors="replace").stdout or ""
    found = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == "plugorbit.exe":
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found


def daemon_pids():
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq PlugOrbit.Daemon.exe",
                          "/FO", "CSV", "/NH"], capture_output=True, text=True,
                         encoding="utf-8", errors="replace").stdout or ""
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
    cfg["rules"] = cfg["rules"][:1] if cfg.get("rules") else []
    cfg["device_meta"] = []
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    env["HL_NO_SINGLEINSTANCE"] = "1"
    # 测试钩子：让临时反馈 Toast 常驻 60s，验证固定状态条与其不重叠
    env["HL_UI_TOAST"] = "已删除 1 项"
    ui_before = ui_pids()
    daemon_before = daemon_pids()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = ui_pids() - ui_before
            if new and (daemon_pids() - daemon_before):
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start")
            return 2
        time.sleep(5)
        print("open editor:", sp.uia("invoke", "BtnNew", pid))
        time.sleep(1.5)
        print("add group:", sp.uia("invoke", "BtnAddGroup", pid))
        time.sleep(0.8)
        print("save group:", sp.uia("invoke", "BtnCondSave", pid))
        time.sleep(1.2)
        print("check row 0:", sp.uia("checkrow", "ConditionTree|0|on", pid))
        time.sleep(0.8)
        res = sp.uia("align", "", pid)
        print(res)
        delta = None
        status = ""
        s_top = s_bottom = t_top = t_bottom = None
        for line in res.splitlines():
            if line.startswith("DELTA="):
                delta = float(line.split("=", 1)[1])
            elif line.startswith("STATUS="):
                status = base64.b64decode(line.split("=", 1)[1].strip()).decode("utf-8")
            elif line.startswith("SRECT="):
                s_top, s_bottom = [float(v) for v in line.split("=", 1)[1].split(",")]
            elif line.startswith("TRECT="):
                t_top, t_bottom = [float(v) for v in line.split("=", 1)[1].split(",")]
        non_overlap = (s_top is not None and t_bottom is not None and s_top > t_bottom)
        ok = (delta is not None and delta <= 2.0
              and "已选 1 项" in status
              and non_overlap
              and "INLINE_COUNT_STILL_PRESENT" not in res)
        print("RESULT:", "PASS" if ok else "FAIL", "buttons delta=", delta,
              "status=", status, "status_top=", s_top, "toast_bottom=", t_bottom)
        return 0 if ok else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for d in set(daemon_pids()) - daemon_before:
            try:
                os.kill(d, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
