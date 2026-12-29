# -*- coding: utf-8 -*-
"""UIA 端到端验收（v1.8.2）：停止策略/服务动作的 UI 逻辑优化。

验证链路：
  1. 插入链新建程序 → 默认（启动程序）→ 停止策略块可见（探针=CmbDiscAction）；
  2. 切「终止程序」→ 策略块立即隐藏；切回「启动程序」→ 恢复；
  3. 插入链新建服务 → 两列可见（探针=两个 ComboBox）；插入时=停止服务 → 「设备拔出时」隐藏；
  4. 停止链新建程序 → 策略块隐藏；停止链新建服务 → 只显示「设备拔出时」；
  5. 保存规则 → IPC rule.get_list：启动链程序在 applications 顶层；停止链程序 app_op=terminate。
注意：StackPanel 没有 UIA peer，显隐探针必须用面板内部的 ComboBox（Visibility=Collapsed
时元素从 UIA 树移除 → has=NO；可见但 Expander 折叠 → has=YES，仅 IsOffscreen）。
"""
import base64
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-uilogic")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.UiLogicTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

RESULTS = []

def check(name, cond):
    print("ASSERT %-56s : %s" % (name, "PASS" if cond else "FAIL"), flush=True)
    RESULTS.append((name, bool(cond)))
    return bool(cond)

def pid_set(image):
    out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq " + image, "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, encoding="utf-8", errors="replace").stdout or ""
    found = set()
    low = image.lower()
    for line in out.splitlines():
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2 and parts[0].lower() == low:
            try:
                found.add(int(parts[1]))
            except ValueError:
                pass
    return found

def pids_all_ui():
    return pid_set("PlugOrbit.exe")

def daemon_pids_before():
    return pid_set("PlugOrbit.Daemon.exe")

def kill_new_daemons(before):
    """杀掉脚本运行期间新出现的 daemon（隔离验收实例）。先 terminate UI 再差集 kill。"""
    for d in daemon_pids_before() - before:
        subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)

def b64(s):
    return base64.b64encode(s.encode("utf-8")).decode("ascii")

# ---- 本地 IPC（同 verify-stop-add-e2e.py：sp.ipc 的 CreateFileW 参数溢出，本地实现带 argtypes）----
import ctypes
from ctypes import wintypes as wt
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, wt.LPVOID, wt.DWORD, wt.DWORD, wt.HANDLE]
_k32.CreateFileW.restype = wt.HANDLE
_k32.WriteFile.argtypes = [wt.HANDLE, wt.LPCVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
_k32.ReadFile.argtypes = [wt.HANDLE, wt.LPVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]

def ipc(mtype, payload=None, timeout=6):
    GENERIC_READ_WRITE = 0xC0000000
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, GENERIC_READ_WRITE, 0, None, 3, 0, None)
    if not h or h == -1:
        raise SystemExit("IPC open failed: " + str(ctypes.get_last_error()))
    body = json.dumps({"protocol_version": 1,
                       "message_id": "uilogic-%d" % int(time.time() * 1000),
                       "type": mtype, "payload": payload or {}},
                      ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wt.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
    head = ctypes.create_string_buffer(4)
    got = wt.DWORD(0)
    _k32.ReadFile(h, head, 4, ctypes.byref(got), None)
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    got2 = wt.DWORD(0)
    _k32.ReadFile(h, buf, n, ctypes.byref(got2), None)
    _k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    # 种子规则：事件源-定时（不依赖设备）；启动链放一个等待步骤兜底 Validate。
    seed_condition = {
        "id": "cond_seed", "enabled": True,
        "source": {"type": "schedule", "schedule_minute": 480, "schedule_days_mask": 127},
    }
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_uilogic", "name": "UI逻辑验收", "description": "",
                   "enabled": True, "priority": 0,
                   "conditions": {"logic": "AND", "conditions": [seed_condition]},
                   "exclusions": {"logic": "OR", "conditions": []},
                   "start_chain": {"parallel": True, "items": [
                       {"kind": "action", "enabled": True, "stage": 0, "ask_user": False,
                        "action": {"kind": "wait", "enabled": True, "delay_ms": 0}}]},
                   "stop_chain": {"parallel": True, "items": []}}],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    env["HL_NO_SINGLEINSTANCE"] = "1"
    _daemon_before = daemon_pids_before()
    _ui_before = pids_all_ui()
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    try:
        pid = None
        for _ in range(40):
            new = pids_all_ui() - _ui_before
            if new:
                pid = next(iter(new))
                break
            time.sleep(0.5)
        if pid is None:
            print("UI failed to start (single-instance mutex may have rejected a second instance)")
            return 2
        time.sleep(6)
        print("UI pid:", pid, flush=True)

        # 打开编辑器：编辑种子规则 → 插入执行链（EditorNav index 2）
        print("  edit rule row:", sp.uia("textbtn", b64("编辑"), pid), flush=True)
        time.sleep(2.0)
        print("  editor_nav 2:", sp.uia("editor_nav", 2, pid)); time.sleep(1.2)

        # ===== A1/A2 程序表单：停止策略显隐（探针 CmbDiscAction）=====
        print("  focus:", sp.uia("focus", "", pid), flush=True); time.sleep(0.5)
        print("  invoke BtnChainAdd:", sp.uia("invoke", "BtnChainAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnPickApp:", sp.uia("menuclick", "id:BtnPickApp", pid), flush=True)
        time.sleep(1.5)
        # 折叠的 Expander 内容不进 UIA 树：先展开「高级设置」再断言可见性
        print("  expand ExpAppAdvanced:", sp.uia("expand", "ExpAppAdvanced", pid), flush=True)
        time.sleep(0.8)
        # 新建程序默认「启动程序」→ 停止策略整块可见
        check("A1 disc policy visible on launch default", sp.uia("has", "CmbDiscAction", pid) == "YES")

        # 切「终止程序」→ 策略块立即隐藏；切回「启动程序」→ 恢复
        print("  combo_pick 终止程序:", sp.uia("combo_pick", "CmbAppOp|" + b64("终止程序"), pid), flush=True)
        time.sleep(0.8)
        check("A2 disc policy hidden after terminate", sp.uia("has", "CmbDiscAction", pid) == "NO")
        print("  combo_pick 启动程序:", sp.uia("combo_pick", "CmbAppOp|" + b64("启动程序"), pid), flush=True)
        time.sleep(0.8)
        check("A2 disc policy back after launch", sp.uia("has", "CmbDiscAction", pid) == "YES")

        # 填最小信息并保存 → 落入 applications / 启动链投影
        sp.uia("text", "TxtAppName=UI逻辑程序", pid); time.sleep(0.3)
        sp.uia("text", "TxtAppPath=C:/Windows/System32/notepad.exe", pid); time.sleep(0.5)
        print("  invoke BtnAppSave:", sp.uia("invoke", "BtnAppSave", pid), flush=True)
        time.sleep(1.5)

        # ===== A4/A5 服务表单：两列显隐（探针 = 两个 ComboBox）=====
        print("  invoke BtnChainAdd:", sp.uia("invoke", "BtnChainAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnPickSvc:", sp.uia("menuclick", "id:BtnPickSvc", pid), flush=True)
        time.sleep(1.5)
        # 插入链新建服务：默认不动作 → 两列都可见
        check("A4 svc both columns visible on insert chain",
              sp.uia("has", "CmbSvcConnect", pid) == "YES" and sp.uia("has", "CmbSvcDisconnect", pid) == "YES")
        # 插入时=停止服务 → 「设备拔出时」整列隐藏
        print("  combo_pick 停止服务:", sp.uia("combo_pick", "CmbSvcConnect|" + b64("停止服务"), pid), flush=True)
        time.sleep(0.8)
        check("A5 disc column hidden when connect=stop", sp.uia("has", "CmbSvcDisconnect", pid) == "NO")
        check("A5 connect column still visible", sp.uia("has", "CmbSvcConnect", pid) == "YES")
        # 切回「启动服务」→ 恢复
        print("  combo_pick 启动服务:", sp.uia("combo_pick", "CmbSvcConnect|" + b64("启动服务"), pid), flush=True)
        time.sleep(0.8)
        check("A5 disc column back when connect=start", sp.uia("has", "CmbSvcDisconnect", pid) == "YES")
        print("  invoke BtnSvcCancel:", sp.uia("invoke", "BtnSvcCancel", pid), flush=True)
        time.sleep(1.2)

        # ===== A6/A7 停止链：程序 / 服务 =====
        print("  editor_nav 3:", sp.uia("editor_nav", 3, pid)); time.sleep(1.2)
        print("  focus:", sp.uia("focus", "", pid), flush=True); time.sleep(0.5)
        print("  invoke BtnStopStepAdd:", sp.uia("invoke", "BtnStopStepAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnStopPickApp:", sp.uia("menuclick", "id:BtnStopPickApp", pid), flush=True)
        time.sleep(1.5)
        # 停止链新建程序（默认终止）→ 停止策略整块隐藏（先展开高级设置排除折叠干扰）
        print("  expand ExpAppAdvanced:", sp.uia("expand", "ExpAppAdvanced", pid), flush=True)
        time.sleep(0.8)
        check("A6 stop-chain app hides disc policy", sp.uia("has", "CmbDiscAction", pid) == "NO")
        sp.uia("text", "TxtAppName=停止链程序", pid); time.sleep(0.3)
        sp.uia("text", "TxtAppPath=C:/Windows/System32/cmd.exe", pid); time.sleep(0.5)
        print("  invoke BtnAppSave:", sp.uia("invoke", "BtnAppSave", pid), flush=True)
        time.sleep(1.5)

        print("  invoke BtnStopStepAdd:", sp.uia("invoke", "BtnStopStepAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnStopPickSvc:", sp.uia("menuclick", "id:BtnStopPickSvc", pid), flush=True)
        time.sleep(1.5)
        # 停止链新建服务 → 只显示「设备拔出时」，隐藏「设备插入时」
        check("A7 stop-chain svc hides connect column", sp.uia("has", "CmbSvcConnect", pid) == "NO")
        check("A7 stop-chain svc shows disconnect column", sp.uia("has", "CmbSvcDisconnect", pid) == "YES")
        print("  invoke BtnSvcCancel:", sp.uia("invoke", "BtnSvcCancel", pid), flush=True)
        time.sleep(1.2)

        # ===== A8 持久化验证 =====
        print("  invoke EditorToolbar save:", sp.uia("invoke", "BtnSave", pid), flush=True)
        time.sleep(2.0)
        r = ipc("rule.get_list")
        rules = r.get("payload", {}).get("rules", [])
        target = next((x for x in rules if x.get("id") == "rule_uilogic"), None)
        ok = check("A8 rule.get_list found the rule", target is not None)
        if target:
            # 启动链新建的程序 → start_chain.items（UI 保存契约：kind=application + app.name）
            start_items = (target.get("start_chain") or {}).get("items", [])
            start_apps = [i for i in start_items if i.get("kind") == "application"]
            ok &= check("A8 inserted app in start chain", any(
                ((i.get("app") or {}).get("name") == "UI逻辑程序") for i in start_apps))
            ok &= check("A8 start chain app_op absent (launch default)",
                        all(i.get("app_op") in (None, "", "launch") for i in start_apps))
            # 停止链新建的程序 → stop_chain.items，app_op=terminate
            stop_items = (target.get("stop_chain") or {}).get("items", [])
            stop_apps = [i for i in stop_items if i.get("kind") == "application"]
            ok &= check("A8 stop chain app item exists", len(stop_apps) >= 1)
            if stop_apps:
                ok &= check("A8 stop chain app_op=terminate",
                            stop_apps[0].get("app_op") == "terminate"
                            and (stop_apps[0].get("app") or {}).get("name") == "停止链程序")
            else:
                check("A8 stop chain app_op=terminate", False)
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
