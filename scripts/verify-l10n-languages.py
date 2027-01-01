# -*- coding: utf-8 -*-
"""Runtime verification of all newly added UI language packs.

For each culture:
  1. Writes an isolated config with settings.language = <culture>.
  2. Starts PlugOrbit.exe with isolated HL_CONFIG_DIR / HL_IPC_PIPE.
  3. Reads UIA element names and checks translated navigation / button labels.
  4. Checks the dynamic fragment translation path via HL_UI_TOAST="已选 3 项".
  5. Terminates only the processes started by this test.
"""
from __future__ import annotations

import base64
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import time
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STR = os.path.join(ROOT, "src", "ui", "Strings")
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-l10n")
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
CULTURES = ["zh-TW", "ja-JP", "ko-KR", "de-DE", "fr-FR",
            "es-ES", "it-IT", "pt-BR", "ru-RU"]
CJK = re.compile(r"[\u4e00-\u9fff]")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

EXTRA = r"""
  'names' {
    $all = $win.FindAll([System.Windows.Automation.TreeScope]::Descendants,
                        [System.Windows.Automation.Condition]::TrueCondition)
    $seen = New-Object 'System.Collections.Generic.HashSet[string]'
    for ($i = 0; $i -lt $all.Count; $i++) {
      $n = $all.Item($i).Current.Name
      if ($n -and $seen.Add($n)) { Write-Output ('N=' + (B64 $n)) }
    }
  }
  'status' {
    $e = FindById 'StatusToastText'
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    Write-Output ('NAME=' + (B64 $e.Current.Name))
  }
"""
_head, _ = sp.ACTION_SCRIPT.rsplit("}", 1)
sp.ACTION_SCRIPT = _head + EXTRA + "\n}\n"


def pids_of(image: str) -> set[int]:
    out = subprocess.run(["tasklist", "/FI", f"IMAGENAME eq {image}", "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    found = set()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == image.lower():
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found


def load_resw(c: str) -> dict[str, str]:
    return {e.get("name"): (e.find("value").text or "")
            for e in ET.parse(os.path.join(STR, c, "Resources.resw")).getroot().findall("data")}


def fragment_expected(culture: str, text: str) -> str:
    """Mirror L10n.Translate fragment replacement for the given culture."""
    en = load_resw("en-US")
    cur = load_resw(culture)
    s = text
    for key in sorted((k for k in en if CJK.search(k)), key=len, reverse=True):
        if key in s:
            s = s.replace(key, cur.get(key, en[key]))
    return s


def check_culture(culture: str) -> bool:
    profile = os.path.join(PROFILE, culture)
    cfg_dir = os.path.join(profile, "config")
    shutil.rmtree(profile, ignore_errors=True)
    os.makedirs(cfg_dir, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = cfg["rules"][:1] if cfg.get("rules") else []
    cfg["device_meta"] = []
    cfg.setdefault("settings", {})["language"] = culture
    with open(os.path.join(cfg_dir, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = cfg_dir
    env["HL_IPC_PIPE"] = "PlugOrbit.Ipc.L10nTest." + culture.replace("-", "")
    env["HL_NO_SINGLEINSTANCE"] = "1"
    env["HL_UI_PAGE"] = "RulePage"
    ui_before = pids_of("PlugOrbit.exe")
    daemon_before = pids_of("PlugOrbit.Daemon.exe")
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = pids_of("PlugOrbit.exe") - ui_before
            if new and (pids_of("PlugOrbit.Daemon.exe") - daemon_before):
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print(f"[FAIL] {culture}: UI did not start")
            return False
        time.sleep(4.5)
        res = sp.uia("names", "", pid)
        names = [base64.b64decode(line[2:].strip()).decode("utf-8", "replace")
                 for line in res.splitlines() if line.startswith("N=")]
        blob = "\n".join(names)
        resw = load_resw(culture)
        nav_keys = ["设备", "规则", "设置", "日志", "应用", "关于"]
        expected = [resw.get(k, "") for k in nav_keys if resw.get(k, "").strip()]
        hits = [v for v in expected if v in blob]
        cjk_leak = (culture not in ("zh-TW", "ja-JP")
                    and any(k in blob for k in ("设备", "规则", "设置", "日志")))
        simp_leak = (culture == "zh-TW" and any(k in blob for k in ("规则", "设备", "设置", "日志")))

        # Verify dynamic fragment translation via the real StatusToastText selection bar.
        expected_toast = fragment_expected(culture, "已选 1 项")
        sp.uia("invoke", "BtnNew", pid)
        time.sleep(1.2)
        sp.uia("invoke", "BtnAddGroup", pid)
        time.sleep(0.6)
        sp.uia("invoke", "BtnCondSave", pid)
        time.sleep(0.8)
        sp.uia("checkrow", "ConditionTree|0|on", pid)
        time.sleep(0.6)
        st = sp.uia("status", "", pid)
        actual_toast = ""
        for line in st.splitlines():
            if line.startswith("NAME="):
                actual_toast = base64.b64decode(line[5:].strip()).decode("utf-8", "replace")
        toast_ok = bool(expected_toast) and actual_toast == expected_toast

        # 幂等性：反复导航触发 ApplyToPage 后，已本地化的静态文案不得被片段替换二次改写
        # （繁中/日语曾出现「程序→程式」「成功しました→成功しましたしました」）。
        sp.uia("mainnav", 1, pid)
        time.sleep(0.6)
        sp.uia("mainnav", 2, pid)
        time.sleep(0.8)
        res2 = sp.uia("names", "", pid)
        names2 = set(base64.b64decode(line[2:].strip()).decode("utf-8", "replace")
                     for line in res2.splitlines() if line.startswith("N="))
        drifted = [n for n in names if n and n not in names2
                   and not n.startswith("已选") and n != actual_toast]
        # 动态状态条切换会改变选中项文本，取交集时排除状态相关文案
        idem_ok = len(drifted) == 0
        ok = len(hits) >= 4 and toast_ok and not cjk_leak and not simp_leak and idem_ok
        print(f"[{'PASS' if ok else 'FAIL'}] {culture}: nav {len(hits)}/{len(expected)} "
              f"({', '.join(hits[:3])}...), dynamic expected='{expected_toast}' "
              f"actual='{actual_toast}', leak={cjk_leak or simp_leak}, "
              f"idempotent={idem_ok}, names={len(names)}")
        if not ok:
            print("  sample names:", names[:18])
            if drifted:
                print("  drifted:", drifted[:8])
        return ok
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(0.8)
        for d in pids_of("PlugOrbit.Daemon.exe") - daemon_before:
            try:
                os.kill(d, 9)
            except Exception:
                pass
        for u in pids_of("PlugOrbit.exe") - ui_before:
            try:
                os.kill(u, 9)
            except Exception:
                pass


def main() -> int:
    shutil.rmtree(PROFILE, ignore_errors=True)
    results = {c: check_culture(c) for c in CULTURES}
    shutil.rmtree(PROFILE, ignore_errors=True)
    print(f"SUMMARY: {sum(results.values())}/{len(results)} languages passed")
    return 0 if all(results.values()) else 1


if __name__ == "__main__":
    sys.exit(main())
