# -*- coding: utf-8 -*-
"""UIA 端到端验收（v1.8.0）：停止链新建动作 → 填写 → 保存 → 数据落盘验证。

链路：新建规则 → 停止链页签 → 新建（动作编辑页）→ 填等待步骤 → 保存 →
      回停止链面板 → 顶部保存规则 → IPC rule.get_list 确认 StopChain 含等待步骤。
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
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-stopadd")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.StopAddTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

RESULTS = []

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




def check(name, cond):
    print("ASSERT %-52s : %s" % (name, "PASS" if cond else "FAIL"), flush=True)
    RESULTS.append((name, bool(cond)))
    return bool(cond)



# ---- 本地 IPC（sp.ipc 的 CreateFileW 参数在 c_char_p 转换时溢出，本地实现带 argtypes 约束）----
import ctypes
from ctypes import wintypes as wt
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, wt.LPVOID, wt.DWORD, wt.DWORD, wt.HANDLE]
_k32.CreateFileW.restype = wt.HANDLE
_k32.WriteFile.argtypes = [wt.HANDLE, wt.LPCVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]
_k32.ReadFile.argtypes = [wt.HANDLE, wt.LPVOID, wt.DWORD, ctypes.POINTER(wt.DWORD), wt.LPVOID]


def ipc(mtype, payload=None, timeout=6):
    GENERIC_READ_WRITE = 0xC0000000
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, GENERIC_READ_WRITE, 0, None,
                        3, 0, None)
    if not h or h == -1:
        raise SystemExit("IPC 打开失败: " + str(ctypes.get_last_error()))
    body = json.dumps({"protocol_version": 1,
                       "message_id": "stopadd-%d" % int(time.time() * 1000),
                       "type": mtype, "payload": payload or {}},
                      ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wt.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
    import struct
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
    # 种子条件：事件源-定时（不依赖设备，HasEmptyDeviceLeaf 对 IsSource 节点放行）。
    # 格式对齐 daemon 侧 modeljson（ModelJson.cpp eventSourceToJson/jsonToEventSource 的权威契约）：
    #   source.type 为字符串枚举；schedule 参数为平铺键 schedule_minute(0-1439)/schedule_days_mask(0x7F)。
    # 注意：BtnNew 打开的是空白草稿（RulePage.xaml.cs BtnNew_Click new RuleConfig），
    # 种子规则不进编辑器 → Validate「请至少添加一个触发条件」拦截保存。因此本脚本
    # 走 BtnEdit 编辑种子规则，条件已合法存在，只需补停止链后整体保存。
    seed_condition = {
        "id": "cond_seed", "enabled": True,
        "source": {"type": "schedule", "schedule_minute": 480, "schedule_days_mask": 127},
    }
    # Validate 还要求至少一个启用的程序/服务动作/动作链步骤（RuleEditorPage Validate
    # activeApps/activeSvcs/activeSteps 全空时拒绝保存）→ 种子 start_chain 放一个等待步骤兜底。
    # ActionSteps 投影到 StartChain 的 Action 条目（Models.cs ChainItemList）。
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{"id": "rule_stopadd", "name": "停止链端到端验收", "description": "",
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
    # 隔离验收钩子：机器上可能有用户手动实例（持单实例互斥体），不跳过会被
    # 拒启动/激活旧窗口导致 NOWINDOW。生产环境不设该变量，行为不变。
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

        # 编辑种子规则（行内第一个「编辑」按钮无 AutomationId，按按钮文本匹配列表行内按钮）
        print("  edit rule row:", sp.uia("textbtn", base64.b64encode("编辑".encode()).decode(), pid), flush=True)
        time.sleep(2.0)
        # 停止执行链（EditorNav index 3）
        print("  editor_nav 3:", sp.uia("editor_nav", 3, pid)); time.sleep(1.2)
        print("  focus:", sp.uia("focus", "", pid), flush=True); time.sleep(0.5)
        print("  invoke BtnStopStepAdd:", sp.uia("invoke", "BtnStopStepAdd", pid), flush=True)
        time.sleep(1.0)
        print("  menuclick BtnStopPickFlow:", sp.uia("menuclick", "id:BtnStopPickFlow", pid), flush=True)
        time.sleep(1.2)

        # 动作编辑页默认类型=等待（v1.8.2：「流程」入口只有延时）；填延迟
        sp.uia("text", "TxtActionDelayMs=1500", pid); time.sleep(0.5)
        check("action edit page entered (save btn)", sp.uia("has", "BtnActionSave", pid) == "YES")
        print("  invoke BtnActionSave:", sp.uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(1.2)

        # 回到停止链面板
        check("back to stop chain (ChkStopParallel)", sp.uia("has", "ChkStopParallel", pid) == "YES")

        # 顶部保存规则
        print("  invoke EditorToolbar save:", sp.uia("invoke", "BtnSave", pid), flush=True)
        time.sleep(2.0)

        # IPC 读回规则（用本地 ipc）
        r = ipc("rule.get_list")
        rules = r.get("payload", {}).get("rules", [])
        target = next((x for x in rules if x.get("id") == "rule_stopadd"), None)
        ok = check("rule.get_list found the rule", target is not None)
        if target:
            stop_items = (target.get("stop_chain") or {}).get("items", [])
            # daemon 序列化：chainItemKind "action" + actionStepToString "wait"（字符串枚举）
            wait_items = [i for i in stop_items if i.get("kind") == "action"
                          and (i.get("action") or {}).get("kind") == "wait"]
            ok &= check("stop chain contains wait step", len(wait_items) >= 1)
            if wait_items:
                ok &= check("wait delay persisted as 1500",
                            wait_items[0]["action"].get("delay_ms") == 1500)
            else:
                check("wait delay persisted as 1500", False)
                print("  debug stop_items:", json.dumps(stop_items, ensure_ascii=False)[:400])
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
