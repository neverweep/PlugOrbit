# -*- coding: utf-8 -*-
"""多页面批量截图（目视验收用，不做 UIA 断言）。

用法：
  python scripts/shot-ui-pages.py --out artifacts/screenshots-pages --width 1920 --height 1080 \
      --pages RulePage,RuleEditorPage,McpPage,LogPage

对每个页面：独立隔离档案 + HL_UI_PAGE 启动 release\PlugOrbit.exe，PrintWindow 抓整窗后收尾。
仅截图，不修改任何状态。
"""
import argparse
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-pages")
PIPE = "PlugOrbit.Ipc.PagesShot"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "shot", os.path.join(ROOT, "scripts", "shot-rule-editor-ux.py"))
shot_mod = importlib.util.module_from_spec(_spec)
# 避免模块级脚本执行 main()：只借用其 PS_SHOT/shot/ui_pids
_spec.loader.exec_module(shot_mod)


def ensure_profile() -> str:
    shutil.rmtree(PROFILE, ignore_errors=True)
    config_dir = os.path.join(PROFILE, "config")
    os.makedirs(config_dir, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    with open(os.path.join(config_dir, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)
    return config_dir


def main() -> int:

    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "artifacts", "screenshots-pages"))
    ap.add_argument("--width", type=int, default=1920)
    ap.add_argument("--height", type=int, default=1080)
    ap.add_argument("--pages", default="RulePage,McpPage,LogPage,RuleEditorPage")
    args = ap.parse_args()

    os.makedirs(args.out, exist_ok=True)
    config_dir = ensure_profile()
    daemon_before = shot_mod.cg.daemon_pids()
    ui_before = shot_mod.ui_pids()

    exit_code = 0
    for page in args.pages.split(","):
        page = page.strip()
        if not page:
            continue
        env = dict(os.environ)
        env["HL_CONFIG_DIR"] = config_dir
        env["HL_IPC_PIPE"] = PIPE
        env["HL_UI_PAGE"] = page
        env["HL_NO_SINGLEINSTANCE"] = "1"
        print(f"== {page} ==", flush=True)
        ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
        try:
            pid = None
            for _ in range(40):
                new = shot_mod.ui_pids() - ui_before
                if new:
                    pid = next(iter(new))
                    break
                time.sleep(0.5)
            if pid is None:
                print(f"{page}: UI failed to start", flush=True)
                exit_code = 2
                continue
            time.sleep(6)
            shot_mod.shot(pid, os.path.join(args.out, f"{page}.png"),
                          args.width, args.height)
        finally:
            try:
                ui.terminate()
            except Exception:
                pass
            time.sleep(1.0)
    for d in set(shot_mod.cg.daemon_pids()) - daemon_before:
        try:
            os.kill(d, 9)
        except Exception:
            pass
    return exit_code


if __name__ == "__main__":
    sys.exit(main())
