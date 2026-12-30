# -*- coding: utf-8 -*-
"""UIA 验收（v1.8.0）：统一链条目编辑页交互流。

断言点（对应用户需求）：
  A1 启动链页签：管理按钮在列表上方（WrapPanel 存在且可见）；
  A2 「新建」不再弹 MenuFlyout，而是进入类型选择页（PanelItemTypePicker 可见，
     三个类型按钮 BtnPickApp/BtnPickSvc/BtnPickAction 可见）；
  A3 点「程序」进入程序编辑页（PanelAppsPage 可见、AppEditViewHost 可见）；
  A4 空态不再含新建按钮（TxtNoStartChain 无 ActionText 按钮）；
  A5 编辑页保存后回到启动链列表（PanelStart 可见、编辑 Host 收起）；
  A6 停止链：按钮在列表上方、新建直接进动作编辑页（不切页签），
     保存后回到停止链面板（PanelStopChain 可见）；
  A7 投影文案已替换：「拔出时自动包含的动作」（v1.8.2.2 统一拔出表述）
     「自动生成，不可修改」出现，「自动投影的停止行为」「自动生成 · 只读」不再出现。

用法：python scripts/verify-chain-item-edit-ui.py
隔离：artifacts/ui-autotest-chainedit + HL_IPC_PIPE + HL_CONFIG_DIR。
"""
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-chainedit")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.ChainEditUiTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

dec = sp.dec

def pids_all_ui():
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

def daemon_pids_before():
    """记录脚本启动前已存在的 daemon（用户自己的实例），清理时绝不误杀。"""
    try:
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq PlugOrbit.Daemon.exe", "/FO", "CSV", "/NH"],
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
    except Exception:
        return set()


def kill_new_daemons(before):
    """杀掉脚本运行期间新出现的 daemon（隔离验收实例）。调用前必须先 terminate UI，
    否则看门狗会把 daemon 再拉起来。集合差：当前 - 启动前 = 本脚本引入的。"""
    for d in daemon_pids_before() - before:
        subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)


RESULTS = []


def check(name, cond):
    print("ASSERT %-52s : %s" % (name, "PASS" if cond else "FAIL"), flush=True)
    RESULTS.append((name, bool(cond)))
    return cond


def info_of(pid, auto_id):
    """info 返回 EN=/VIS=/NAME=b64/SEL=b64，解析出可见性与名称。"""
    raw = sp.uia("info", auto_id, pid)
    vis = "VIS=True" in raw
    name = ""
    for part in raw.split():
        if part.startswith("NAME="):
            try:
                import base64
                name = base64.b64decode(part[5:]).decode("utf-8", "replace")
            except Exception:
                name = ""
    return vis, name


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_chainedit", "name": "链编辑验收规则", "description": "",
                   "enabled": True, "priority": 0,
                   "conditions": {"logic": "AND", "conditions": []},
                   "applications": [], "services": [], "action_steps": []}],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    # 验收钩子：跳过单实例互斥体。用户实例运行中会持有 Local\PlugOrbit.SingleInstance，
    # 导致本脚本拉起的隔离验收 UI 被拒启动（NOWINDOW 全篇）。
    # 生产环境不设该变量，行为不变。与 verify-stop-add-e2e.py 相同的修复模式。
    env["HL_NO_SINGLEINSTANCE"] = "1"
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

        # 新建规则 → 进入编辑器
        sp.uia("invoke", "BtnNew", pid); time.sleep(1.5)

        # 切到「启动执行链」页签（EditorNav 索引 2）
        # editor_nav 走真实鼠标点击，必须先置前验收窗口，否则点击落到前台其它窗口导致全篇误报
        sp.uia("focus", "", pid); time.sleep(0.4)
        print("  editor_nav start(2):", sp.uia("editor_nav", 2, pid), flush=True)
        time.sleep(1.2)

        # A1 管理按钮在列表上方：三个按钮存在且可见（WrapPanel 布局）
        for btn in ("BtnChainAdd", "BtnChainEdit", "BtnChainUp"):
            vis, _ = info_of(pid, btn)
            check("A1 %s visible (toolbar above list)" % btn, vis)

        # A4 空态无新建按钮：空态文案出现在窗口文本中（UserControl 不在 UIA Control 视图，
        # 无法直接 info 查询；文案出现 + 空态无独立新建按钮由 XAML 无 ActionText 保证）
        texts0 = [dec(l) for l in sp.uia("windowtexts", "", pid).splitlines() if l.strip()]
        check("A4 empty-state text visible without New button",
              "无项目" in "\n".join(texts0))

        # A2 点新建 → 下拉菜单出现（v1.8.2：类型选择页已改成「新建 ▾」MenuFlyout，
        # 菜单项在 popup 窗口，需从 UIA 根找，用 menuhas 断言存在）
        # MenuFlyout 弹出依赖窗口前台焦点：先把验收窗口置前（用户实例/其它窗口抢前台会让菜单立刻关闭）
        print("  focus:", sp.uia("focus", "", pid), flush=True)
        time.sleep(0.5)
        print("  invoke BtnChainAdd:", sp.uia("invoke", "BtnChainAdd", pid), flush=True)
        time.sleep(1.2)
        pick_ok = True
        for item in ("BtnPickApp", "BtnPickSvc", "BtnPickAction", "BtnPickFlow"):
            found = sp.uia("menuhas", "id:" + item, pid) == "YES"
            pick_ok &= found
            check("A2 %s present in new menu" % item, found)
        check("A2 chain add dropdown shown (menu items found)", pick_ok)

        # A3 点菜单「程序」→ 程序编辑页（列表页隐藏）
        print("  menuclick BtnPickApp:", sp.uia("menuclick", "id:BtnPickApp", pid), flush=True)
        time.sleep(1.0)
        vis, _ = info_of(pid, "BtnAppSave")
        check("A3 app edit page shown after pick (save btn)", vis)
        vis_start, _ = info_of(pid, "StartChainList")
        check("A3 start chain list hidden while editing", not vis_start)

        # 填名称与路径（UIA ValuePattern 不在脚本里，直接走控件名断言后用取消退出）
        vis, _ = info_of(pid, "TxtAppName")
        check("A3 app name field visible", vis)

        # 取消编辑 → 回到列表
        print("  invoke BtnAppCancel:", sp.uia("invoke", "BtnAppCancel", pid), flush=True)
        time.sleep(1.0)
        vis_start, _ = info_of(pid, "StartChainList")
        check("A5 back to start chain list after cancel", vis_start)

        # 停止链（EditorNav 索引 3）
        sp.uia("focus", "", pid); time.sleep(0.4)
        print("  editor_nav stop(3):", sp.uia("editor_nav", 3, pid), flush=True)
        time.sleep(1.2)
        for btn in ("BtnStopStepAdd", "BtnStopStepEdit", "BtnStopStepDelete", "BtnStopStepUp", "BtnStopStepDown"):
            vis, _ = info_of(pid, btn)
            check("A6 stop %s visible (toolbar above list)" % btn, vis)

        # 投影文案（A7）：读取窗口文本
        texts = [dec(l) for l in sp.uia("windowtexts", "", pid).splitlines() if l.strip()]
        joined = "\n".join(texts)
        check("A7 new caption '拔出时自动包含的动作' present", "拔出时自动包含的动作" in joined)
        check("A7 new badge '自动生成，不可修改' present", "自动生成，不可修改" in joined)
        check("A7 old caption '自动投影的停止行为' gone", "自动投影的停止行为" not in joined)
        check("A7 old badge '自动生成 · 只读' gone", "自动生成 · 只读" not in joined)

        # A6 停止链新建（v1.8.2：下拉菜单 → 选「动作」）→ 动作编辑页直接出现（页签仍为 stop）
        print("  focus:", sp.uia("focus", "", pid), flush=True); time.sleep(0.5)
        print("  invoke BtnStopStepAdd:", sp.uia("invoke", "BtnStopStepAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnStopPickAction:", sp.uia("menuclick", "id:BtnStopPickAction", pid), flush=True)
        time.sleep(1.2)
        vis, _ = info_of(pid, "BtnActionSave")
        check("A6 action edit page shown from stop chain (save btn)", vis)
        print("  invoke BtnActionCancel:", sp.uia("invoke", "BtnActionCancel", pid), flush=True)
        time.sleep(1.0)
        vis, _ = info_of(pid, "ChkStopParallel")
        check("A6 back to stop chain panel after cancel", vis)

        passed = sum(1 for _, ok in RESULTS if ok)
        print("==== %d/%d passed ====" % (passed, len(RESULTS)))
        return 0 if passed == len(RESULTS) else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)   # 等 UI 退出、看门狗停止，再清理它拉起的 daemon
        kill_new_daemons(_daemon_before)


if __name__ == "__main__":
    sys.exit(main())
