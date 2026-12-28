# -*- coding: utf-8 -*-
"""UIA 验收：v1.2.0 六项新功能（EventGhost 借鉴项，除命令行触发与局域网广播）。

覆盖：
  A. 事件源条件（v3）：条件编辑页切「事件源（进程/窗口/定时）」，依次建
     进程（chatty.exe / 未运行）、前台窗口（标题=记事本）、定时（09:30 + 每天），
     断言条件行摘要文案、非法定时时间被拦截、保存后 JSON source 三形态字段；
  B. 动作链（v3）：动作页依次新建「等待 500 毫秒」「启动程序 notepad」「服务控制 Spooler 停止」
     「执行命令 ver」「触发规则 RULE_B」；校验越界等待毫秒被 Toast 拦截、
     上移/下移调序、多选工具条计数，保存后 action_steps JSON 顺序与字段；
  C. 撤销/重做：动作链提交后 BtnUndo 回退少一步、BtnRedo 恢复；
     条件页改根组逻辑 AND→NOT→Undo 回 AND→Redo 回 NOT→Undo 回 AND；
  D. 保存整条规则后检查 JSON（A+B 的落盘结果）；
  E. 单条规则导出/导入：rule.export → rule.import roundtrip，
     Id 冲突自动生成新 Id、重名加「 (2)」后缀、导入保留 source 与 action_steps；
  F. 场景（互斥启用一组规则）：scene.save/apply/delete IPC 语义；
     规则页 CmbScene 可见、BtnSceneApply 应用后启用场景内规则并禁用其余；
  G. 日志面板增强：rule.test 产生带规则名日志 → 搜索收敛日志列表 →
     右键行「按此规则过滤」出现过滤条与 TxtFilterChip 文案 → 「清除过滤」恢复 →
     「清空日志」确认后 log.get 为空。

用法：python scripts/verify-v12-features.py
隔离：artifacts/ui-autotest-v12 + HL_IPC_PIPE，只清理本次启动的进程。
"""
import ctypes
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-v12")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.V12Test"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")

RULE_NAME = "UIA-v12-事件源动作链"
RULE_B = "UIA-v12-场景规则B"
RULE_C = "UIA-v12-场景规则C"
SCENE_A = "UIA场景工作"
SCENE_B = "UIA场景游戏"
DEV_FAKE = r"USB\VID_AAAA&PID_0001"

# ---- 复用既有脚本的 UIA 动作集（info/invoke/text/combo_pick/checkrow/windowtexts/...）----
_spec = importlib.util.spec_from_file_location(
    "sp", os.path.join(ROOT, "scripts", "verify-startup-policy-ui.py"))
sp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sp)

_spec2 = importlib.util.spec_from_file_location(
    "cg", os.path.join(ROOT, "scripts", "verify-condition-groups.py"))
cg = importlib.util.module_from_spec(_spec2)
_spec2.loader.exec_module(cg)

b64 = sp.b64
dec = sp.dec
check = sp.check
pids_of = sp.pids_of
daemon_pids = cg.daemon_pids

EXTRA_ACTIONS = r"""
  'dlgbtn' {
    # arg = AutomationId（ContentDialog 按钮通常是 PrimaryButton / CloseButton）。
    # ContentDialog 是独立弹层，不在主窗口 $win 子树里，必须从桌面根节点按「本进程 + AutomationId」查找。
    $c = New-Object System.Windows.Automation.AndCondition(
      (New-Object System.Windows.Automation.PropertyCondition(
          [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $arg)),
      (New-Object System.Windows.Automation.PropertyCondition(
          [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
    $e = $root.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $c)
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    try { $e.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'righttap' {
    # arg = "ListId|rowIndex"：鼠标右键点击列表第 rowIndex 行（WinUI 弹菜单需真实鼠标事件）
    $parts = $arg.Split('|', 2)
    $e = FindById $parts[0]
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $all = Descendants $e
    $rows = @()
    for ($i = 0; $i -lt $all.Count; $i++) {
      if ($all.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) { $rows += $all.Item($i) }
    }
    $idx = [int]$parts[1]
    if ($idx -ge $rows.Count) { Write-Output ('ROWCOUNT:' + $rows.Count); exit 0 }
    Add-Type @"
using System;
using System.Runtime.InteropServices;
public class U32RT {
  [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] public static extern void mouse_event(uint f, uint dx, uint dy, uint d, UIntPtr e);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int n);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x, int y, int cx, int cy, uint flags);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
}
"@
    $hwnd = [IntPtr]$win.Current.NativeWindowHandle
    [U32RT]::ShowWindow($hwnd, 9) | Out-Null
    # 临时置顶，避免浏览器等窗口遮挡导致右键点空
    [U32RT]::SetWindowPos($hwnd, [IntPtr](-1), 0, 0, 0, 0, 0x0003) | Out-Null
    [U32RT]::SetForegroundWindow($hwnd) | Out-Null
    Start-Sleep -Milliseconds 350
    $r = $rows[$idx].Current.BoundingRectangle
    $x = [int]($r.Left + $r.Width / 2); $y = [int]($r.Top + $r.Height / 2)
    [U32RT]::SetCursorPos($x, $y) | Out-Null
    Start-Sleep -Milliseconds 200
    [U32RT]::mouse_event(0x0008, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 80
    [U32RT]::mouse_event(0x0010, 0, 0, 0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 700
    [U32RT]::SetWindowPos($hwnd, [IntPtr](-2), 0, 0, 0, 0, 0x0003) | Out-Null
    Write-Output ('OK fg=' + [U32RT]::GetForegroundWindow() + ' hwnd=' + $hwnd + ' xy=' + $x + ',' + $y)
  }
  'menuitem' {
    # arg = base64(菜单项文本)：点击当前已弹出的本进程 MenuFlyoutItem
    $want = [Text.Encoding]::UTF8.GetString([Convert]::FromBase64String($arg))
    $mc = New-Object System.Windows.Automation.AndCondition(
      (New-Object System.Windows.Automation.PropertyCondition(
          [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
          [System.Windows.Automation.ControlType]::MenuItem)),
      (New-Object System.Windows.Automation.PropertyCondition(
          [System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]$env:HL_UIA_PID)))
    $items = $root.FindAll([System.Windows.Automation.TreeScope]::Descendants, $mc)
    $hit = $null
    for ($i = 0; $i -lt $items.Count; $i++) {
      if ($items.Item($i).Current.Name -eq $want) { $hit = $items.Item($i); break }
    }
    if ($null -eq $hit) {
      $names = ($items | ForEach-Object { B64 $_.Current.Name }) -join ','
      Write-Output ('NOITEM:' + $items.Count + '|' + $names); exit 0
    }
    try { $hit.GetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern).Invoke(); Write-Output 'OK' }
    catch { Write-Output ('ERR:' + $_.Exception.Message) }
  }
  'listitems' {
    # arg = ListId：列出 ListView 每行文本（base64），用于断言日志/动作链列表行
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $all = Descendants $e
    $tc = New-Object System.Windows.Automation.PropertyCondition(
        [System.Windows.Automation.AutomationElement]::ControlTypeProperty,
        [System.Windows.Automation.ControlType]::Text)
    for ($i = 0; $i -lt $all.Count; $i++) {
      if ($all.Item($i).Current.ControlType -eq [System.Windows.Automation.ControlType]::ListItem) {
        $tx = $all.Item($i).FindAll([System.Windows.Automation.TreeScope]::Descendants, $tc)
        $s = ($tx | ForEach-Object { $_.Current.Name }) -join ' | '
        Write-Output (B64 $s)
      }
    }
  }
  'info2' {
    # WinUI 3 在 ScrollViewer 内的 TextBox 会把 IsOffscreen 误报为 True 且
    # BoundingRectangle 返回 Rect.Empty(NaN)；Collapsed 面板的子控件不会进 UIA 树，
    # 因此「控件存在于树中且 IsEnabled」即代表对应子面板已展开。
    $e = FindById $arg
    if ($null -eq $e) { Write-Output 'NOTFOUND'; exit 0 }
    $sel = ''
    try {
      $sp = $e.GetCurrentPattern([System.Windows.Automation.SelectionPattern]::Pattern)
      $arr = $sp.Current.GetSelection()
      $sel = ($arr | ForEach-Object { $_.Current.Name }) -join '|'
    } catch {}
    Write-Output ('EN=' + $e.Current.IsEnabled + ' OFF=' + $e.Current.IsOffscreen +
      ' NAME=' + (B64 $e.Current.Name) + ' SEL=' + (B64 $sel))
  }
  'chip' {
    # 读取过滤条 TxtFilterChip 的可见性与文案（base64）：FilterBar 折叠时元素不在 UIA 树中
    $e = FindById 'TxtFilterChip'
    if ($null -eq $e) { Write-Output 'NOCHIP'; exit 0 }
    Write-Output ('VIS=' + (-not $e.Current.IsOffscreen) + ' NAME=' + (B64 $e.Current.Name))
  }
"""

_head, _ = sp.ACTION_SCRIPT.rsplit("}", 1)
ACTION_SCRIPT = _head + EXTRA_ACTIONS + "\n}\n"


def uia(action, arg="", pid=None, timeout=30):
    pid = pid or pids_of("PlugOrbit")
    if not pid:
        return "UIDEAD"
    env = dict(os.environ)
    env["HL_UIA_PID"] = str(pid)
    env["HL_UIA_ACTION"] = action
    env["HL_UIA_ARG"] = str(arg)
    try:
        r = subprocess.run(["powershell.exe", "-NoProfile", "-ExecutionPolicy", "Bypass",
                            "-Command", ACTION_SCRIPT], capture_output=True, text=True,
                           encoding="utf-8", errors="replace", env=env, timeout=timeout)
    except subprocess.TimeoutExpired:
        return "TIMEOUT"
    return (r.stdout or "").strip()


def info(ctrl):
    """可见性以「控件在 UIA 树中且可用」为准；IsOffscreen 在 WinUI 3 滚动容器内不可靠。"""
    r = uia("info2", ctrl)
    if r in ("NOTFOUND", "UIDEAD", "TIMEOUT", ""):
        return None
    en = r.split("EN=")[1].split(" ")[0] == "True"
    off = r.split("OFF=")[1].split(" ")[0] == "True"
    name = dec(r.split("NAME=")[1].split(" SEL=")[0])
    sel = dec(r.split("SEL=")[1])
    return {"enabled": en, "visible": en, "name": name, "sel": sel, "off": off}


# listitems 的异常输出（控件不在树里/进程已退/超时）不是 base64，直接 dec 会解出乱码，
# 断言只能看到乱码而看不到真实原因；这里整行过滤并在列表为空时把异常回显出来。
_NOT_ROW = ("NOTFOUND", "UIDEAD", "TIMEOUT", "NOWINDOW", "NOITEM:")
_NOT_ROW_PREFIX = ("ROWCOUNT:", "ERR:", "NOITEM:")


def rows_of(list_id):
    out = uia("listitems", list_id)
    bad = [l.strip() for l in out.splitlines() if l.strip() and
           (l.strip() in _NOT_ROW or l.strip().startswith(_NOT_ROW_PREFIX))]
    if bad:
        print("  [rows_of %s] %s" % (list_id, ", ".join(bad)), flush=True)
    return [dec(l) for l in out.splitlines()
            if l.strip() and l.strip() not in _NOT_ROW
            and not l.strip().startswith(_NOT_ROW_PREFIX)]


def has_ctrl(ctrl):
    """UIA 树中是否存在该 AutomationId（折叠视图里的控件不在树中）。"""
    return uia("has", ctrl) == "YES"


def wait_ctrl(ctrl, timeout=6.0):
    """轮询等待控件出现（页面刚导航/异步加载时 UIA 树有短暂空档）。"""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if has_ctrl(ctrl):
            return True
        time.sleep(0.3)
    return False


def chip_info():
    """过滤条文案与可见性；FilterBar 折叠时返回 (False, '')。"""
    r = uia("chip")
    if r in ("NOCHIP", "NOTFOUND", "UIDEAD", "TIMEOUT", ""):
        return False, ""
    vis = r.split("VIS=")[1].split(" ")[0] == "True"
    name = dec(r.split("NAME=")[1])
    return vis, name


# ---- IPC（带正确的 ctypes 参数类型，避免 64 位句柄 OverflowError）----
_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                           ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.WriteFile.restype = wintypes.BOOL
_k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                          ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.ReadFile.restype = wintypes.BOOL
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def ipc(mtype, payload=None):
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise SystemExit("IPC 打开失败: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "v12-%d" % int(time.time() * 1000),
                       "type": mtype, "payload": payload or {}}, ensure_ascii=False).encode("utf-8")
    frame = len(body).to_bytes(4, "little") + body
    written = wintypes.DWORD(0)
    _k32.WriteFile(h, frame, len(frame), ctypes.byref(written), None)
    head = ctypes.create_string_buffer(4)
    got = wintypes.DWORD(0)
    _k32.ReadFile(h, head, 4, ctypes.byref(got), None)
    n = struct.unpack("<I", head.raw)[0]
    buf = ctypes.create_string_buffer(n)
    got2 = wintypes.DWORD(0)
    _k32.ReadFile(h, buf, n, ctypes.byref(got2), None)
    _k32.CloseHandle(h)
    return json.loads(buf.raw[:n].decode("utf-8"))


def get_rule(name):
    for r in ipc("rule.get_list").get("payload", {}).get("rules", []):
        if r.get("name") == name:
            return r
    return None


def enabled_states():
    return {r.get("id"): r.get("enabled")
            for r in ipc("rule.get_list").get("payload", {}).get("rules", [])}


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    with open(os.path.join(ROOT, "config", "rules.default.json"), encoding="utf-8") as f:
        cfg = json.load(f)
    cfg["rules"] = []
    cfg["device_meta"] = []
    # 预置两条场景规则（B/C）：设备条件 + 一个 10ms 等待步骤 + 一条 run_command（`ver > nul`）。
    # 等待步骤本身不写日志，run_command 才能让 rule.test 在日志里留下 rule=v12_b 的记录供 G 段过滤。
    for rid, rname, enabled in (("v12_b", RULE_B, True), ("v12_c", RULE_C, False)):
        cfg["rules"].append({
            "id": rid, "name": rname, "description": "", "enabled": enabled, "priority": 0,
            "conditions": {"logic": "AND", "conditions": [{"device": DEV_FAKE, "state": "connected"}]},
            "applications": [], "services": [],
            "action_steps": [
                {"kind": "wait", "enabled": True, "delay_ms": 10},
                {"kind": "run_command", "enabled": True, "command_line": "ver > nul"},
            ],
        })
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    before_daemons = daemon_pids()
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "RulePage"
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    ok = True
    try:
        for _ in range(40):
            if pids_of("PlugOrbit") and (daemon_pids() - before_daemons):
                break
            time.sleep(0.5)
        time.sleep(5)
        pid = pids_of("PlugOrbit")
        if not pid:
            print("UI failed to start", flush=True)
            return 2
        print("  isolated UI pid=%s daemon=%s" % (pid, sorted(daemon_pids() - before_daemons)), flush=True)

        # ================================================================
        # A. 事件源条件（进程 / 前台窗口 / 定时）
        # ================================================================
        print("--- A. 新建规则 + 事件源条件三形态 ---", flush=True)
        print("  invoke BtnNew:", uia("invoke", "BtnNew", pid), flush=True)
        time.sleep(1.5)

        # A1 进程事件源：chatty.exe / 未运行
        print("  invoke BtnAddLeaf:", uia("invoke", "BtnAddLeaf", pid), flush=True)
        time.sleep(0.8)
        r = uia("combo_pick", "CmbMatchKind|" + b64("事件源（进程/窗口/定时）"), pid)
        ok &= check("switch match kind to source", r == "OK", r)
        time.sleep(0.4)
        # StackPanel 没有 AutomationPeer，不会进 UIA 树；用面板里的 TextBox 判面板可见性
        pv = info("TxtSourceProcess")
        ok &= check("process source panel visible", pv is not None and pv["visible"], repr(pv))
        # 空进程名保存应被拦截（Toast「请填写进程名或路径…」）：
        # 被拦截 = 仍在条件编辑视图（BtnCondSave 仍在树中）且条件树里没有新增行
        uia("invoke", "BtnCondSave", pid)
        time.sleep(0.8)
        # 注：编辑视图下条件列表折叠，ConditionTree 不在 UIA 树 → rows 必为空；判据是「仍在编辑视图」（有 BtnCondSave）
        ok &= check("empty process pattern rejected (still in edit view)",
                    has_ctrl("BtnCondSave") and len(rows_of("ConditionTree")) == 0,
                    "edit=%s rows=%r" % (has_ctrl("BtnCondSave"), rows_of("ConditionTree")))
        print("  set TxtSourceProcess=chatty.exe:", uia("text", "TxtSourceProcess=chatty.exe", pid), flush=True)
        time.sleep(0.3)
        r = uia("combo_pick", "CmbSourceProcessEvent|" + b64("未运行"), pid)
        ok &= check("pick process event 未运行", r == "OK", r)
        time.sleep(0.3)
        print("  invoke BtnCondSave (process):", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(0.9)
        r1 = rows_of("ConditionTree")
        ok &= check("process source leaf added (chatty.exe 未运行)",
                    len(r1) == 1 and "chatty.exe" in r1[0] and "未运行" in r1[0], repr(r1))

        # A2 前台窗口事件源：标题=记事本
        print("  invoke BtnAddLeaf (window):", uia("invoke", "BtnAddLeaf", pid), flush=True)
        time.sleep(0.8)
        uia("combo_pick", "CmbMatchKind|" + b64("事件源（进程/窗口/定时）"), pid)
        time.sleep(0.4)
        r = uia("combo_pick", "CmbSourceType|" + b64("前台窗口"), pid)
        ok &= check("pick source type 前台窗口", r == "OK", r)
        time.sleep(0.4)
        wv = info("TxtSourceWindowTitle")
        ok &= check("window source panel visible", wv is not None and wv["visible"], repr(wv))
        # 标题/类名都空 → 拒绝（仍在编辑视图）
        uia("invoke", "BtnCondSave", pid)
        time.sleep(0.9)
        r2n = rows_of("ConditionTree")
        ok &= check("empty window condition rejected",
                    has_ctrl("BtnCondSave") and len(r2n) == 0, "edit=%s rows=%r" % (has_ctrl("BtnCondSave"), r2n))
        print("  set TxtSourceWindowTitle=记事本:", uia("text", "TxtSourceWindowTitle=记事本", pid), flush=True)
        time.sleep(0.3)
        print("  invoke BtnCondSave (window):", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(0.9)
        r2 = rows_of("ConditionTree")
        ok &= check("window source leaf added (前台窗口 · 标题 含 记事本)",
                    len(r2) == 2 and "前台窗口" in r2[1] and "记事本" in r2[1], repr(r2))

        # A3 定时事件源：09:30 + 默认 7 天全勾 = 每天
        print("  invoke BtnAddLeaf (schedule):", uia("invoke", "BtnAddLeaf", pid), flush=True)
        time.sleep(0.8)
        uia("combo_pick", "CmbMatchKind|" + b64("事件源（进程/窗口/定时）"), pid)
        time.sleep(0.4)
        r = uia("combo_pick", "CmbSourceType|" + b64("定时"), pid)
        ok &= check("pick source type 定时", r == "OK", r)
        time.sleep(0.4)
        sv = info("TxtSourceTime")
        ok &= check("schedule source panel visible", sv is not None and sv["visible"], repr(sv))
        # 非法时间 → 拒绝
        uia("text", "TxtSourceTime=99:99", pid)
        time.sleep(0.2)
        uia("invoke", "BtnCondSave", pid)
        time.sleep(1.1)
        r2x = rows_of("ConditionTree")
        ok &= check("invalid schedule time rejected",
                    has_ctrl("BtnCondSave") and len(r2x) == 0,
                    "edit=%s rows=%r" % (has_ctrl("BtnCondSave"), r2x))
        print("  set TxtSourceTime=09:30:", uia("text", "TxtSourceTime=09:30", pid), flush=True)
        time.sleep(0.2)
        print("  invoke BtnCondSave (schedule):", uia("invoke", "BtnCondSave", pid), flush=True)
        time.sleep(0.9)
        r3 = rows_of("ConditionTree")
        ok &= check("schedule source leaf added (定时 09:30 · 每天)",
                    len(r3) == 3 and "定时 09:30" in r3[2] and "每天" in r3[2], repr(r3))

        # ================================================================
        # B. 动作链五类步骤
        # ================================================================
        print("--- B. 动作链：等待/启动程序/服务控制/执行命令/触发规则 ---", flush=True)
        # 先在程序页加一个程序（「启动程序」步骤与保存校验都需要）
        print("  editor_nav apps(1):", uia("editor_nav", 1, pid), flush=True)
        time.sleep(0.8)
        print("  invoke BtnAppAdd:", uia("invoke", "BtnAppAdd", pid), flush=True)
        time.sleep(0.8)
        uia("text", "TxtAppName=notepad", pid)
        time.sleep(0.2)
        uia("text", r"TxtAppPath=C:\Windows\System32\notepad.exe", pid)
        time.sleep(0.2)
        print("  invoke BtnAppSave:", uia("invoke", "BtnAppSave", pid), flush=True)
        time.sleep(1.0)
        print("  editor_nav actions(3):", uia("editor_nav", 3, pid), flush=True)
        time.sleep(0.9)

        # B0 等待毫秒越界被 Toast 拦截
        print("  invoke BtnActionAdd (wait, invalid 700000):", uia("invoke", "BtnActionAdd", pid), flush=True)
        time.sleep(0.8)
        uia("text", "TxtActionDelayMs=700000", pid)
        time.sleep(0.2)
        uia("invoke", "BtnActionSave", pid)
        time.sleep(0.9)
        a0 = rows_of("ActionList")
        ok &= check("wait ms > 600000 rejected (step not added, still editing)",
                    has_ctrl("BtnActionSave") and len(a0) == 0,
                    "edit=%s rows=%r" % (has_ctrl("BtnActionSave"), a0))
        # 修正为 500 毫秒
        uia("text", "TxtActionDelayMs=500", pid)
        time.sleep(0.2)
        print("  invoke BtnActionSave (wait 500):", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.9)
        a1 = rows_of("ActionList")
        ok &= check("wait step added (500ms)", len(a1) == 1 and "500" in a1[0], repr(a1))

        # B1 启动程序
        print("  invoke BtnActionAdd (run_app):", uia("invoke", "BtnActionAdd", pid), flush=True)
        time.sleep(0.8)
        r = uia("combo_pick", "CmbActionKind|" + b64("启动程序"), pid)
        ok &= check("pick action kind 启动程序", r == "OK", r)
        time.sleep(0.4)
        print("  invoke BtnActionSave (run_app):", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.9)
        a2 = rows_of("ActionList")
        ok &= check("run_app step added (notepad)", len(a2) == 2 and "notepad" in a2[1], repr(a2))

        # B2 服务控制
        print("  invoke BtnActionAdd (run_service):", uia("invoke", "BtnActionAdd", pid), flush=True)
        time.sleep(0.8)
        r = uia("combo_pick", "CmbActionKind|" + b64("服务控制"), pid)
        ok &= check("pick action kind 服务控制", r == "OK", r)
        time.sleep(0.4)
        print("  set CmbActionSvc=Spooler:", uia("text", "CmbActionSvc=Spooler", pid), flush=True)
        time.sleep(0.3)
        r = uia("combo_pick", "CmbActionSvcOp|" + b64("停止服务"), pid)
        ok &= check("pick service op 停止服务", r == "OK", r)
        time.sleep(0.3)
        print("  invoke BtnActionSave (run_service):", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.9)
        a3 = rows_of("ActionList")
        ok &= check("run_service step added (停止服务 Spooler)",
                    len(a3) == 3 and "停止服务" in a3[2] and "Spooler" in a3[2], repr(a3))

        # B3 执行命令
        print("  invoke BtnActionAdd (run_command):", uia("invoke", "BtnActionAdd", pid), flush=True)
        time.sleep(0.8)
        r = uia("combo_pick", "CmbActionKind|" + b64("执行命令"), pid)
        ok &= check("pick action kind 执行命令", r == "OK", r)
        time.sleep(0.4)
        print("  set TxtActionCommandLine=ver:", uia("text", "TxtActionCommandLine=ver", pid), flush=True)
        time.sleep(0.3)
        print("  invoke BtnActionSave (run_command):", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.9)
        a4 = rows_of("ActionList")
        ok &= check("run_command step added (ver)", len(a4) == 4 and "ver" in a4[3], repr(a4))

        # B4 上移/下移调序 + 多选工具条计数
        print("  checkrow ActionList|3|on:", uia("checkrow", "ActionList|3|on", pid), flush=True)
        time.sleep(0.5)
        sel_text = info("TxtActionSelCount")
        ok &= check("action selection bar shows selected count",
                    sel_text is not None and "1" in sel_text["name"], repr(sel_text))
        print("  invoke BtnActionUp:", uia("invoke", "BtnActionUp", pid), flush=True)
        time.sleep(0.8)
        a5 = rows_of("ActionList")
        ok &= check("move up: ver now before Spooler",
                    len(a5) == 4 and "ver" in a5[2] and "Spooler" in a5[3], repr(a5))
        print("  invoke BtnActionDown:", uia("invoke", "BtnActionDown", pid), flush=True)
        time.sleep(0.8)
        a6 = rows_of("ActionList")
        ok &= check("move down restores order (ver at 4th)",
                    len(a6) == 4 and "Spooler" in a6[2] and "ver" in a6[3], repr(a6))
        print("  checkrow ActionList|3|off:", uia("checkrow", "ActionList|3|off", pid), flush=True)
        time.sleep(0.4)

        # B5 触发规则：目标规则下拉（已有场景规则 v12_b）
        print("  invoke BtnActionAdd (trigger_rule):", uia("invoke", "BtnActionAdd", pid), flush=True)
        time.sleep(0.8)
        r = uia("combo_pick", "CmbActionKind|" + b64("触发规则"), pid)
        ok &= check("pick action kind 触发规则", r == "OK", r)
        time.sleep(1.2)
        r_tr = uia("combo_pick", "CmbActionRule|" + b64(RULE_B), pid)
        ok &= check("pick target rule for trigger_rule", r_tr == "OK", r_tr)
        time.sleep(0.4)
        if r_tr != "OK":
            # 目标规则下拉是 ComboBox（DisplayMemberPath=Name）：UIA 项可能为 ListItem 文本
            # 以选中态 info("CmbActionRule") 复核实际选中值
            tin = info("CmbActionRule")
            print("  info CmbActionRule:", repr(tin), flush=True)
        print("  invoke BtnActionSave (trigger_rule):", uia("invoke", "BtnActionSave", pid), flush=True)
        time.sleep(0.9)
        a7 = rows_of("ActionList")
        ok &= check("trigger_rule step added (5 steps)",
                    len(a7) == 5 and "v12_b" in a7[4] or (len(a7) == 5 and "触发规则" in a7[4]),
                    repr(a7))

        # ================================================================
        # C. 撤销 / 重做
        # ================================================================
        print("--- C. 撤销 / 重做 ---", flush=True)
        undo_info = info("BtnUndo")
        redo_info = info("BtnRedo")
        ok &= check("undo enabled after draft edits", undo_info is not None and undo_info["enabled"],
                    repr(undo_info))
        ok &= check("redo disabled before undo", redo_info is not None and not redo_info["enabled"],
                    repr(redo_info))
        # C1 撤销最后一次动作链提交（触发规则步骤）→ 4 步
        uia("invoke", "BtnUndo", pid)
        time.sleep(0.9)
        u8 = rows_of("ActionList")
        ok &= check("undo removes last action step (4 steps)", len(u8) == 4, repr(u8))
        # C2 重做恢复 5 步
        uia("invoke", "BtnRedo", pid)
        time.sleep(0.9)
        u9 = rows_of("ActionList")
        ok &= check("redo restores trigger_rule step (5 steps)", len(u9) == 5, repr(u9))
        # C3 条件页根组逻辑 AND→NOT→Undo→AND→Redo→NOT→Undo→AND
        print("  editor_nav conditions(0):", uia("editor_nav", 0, pid), flush=True)
        time.sleep(0.9)
        r = uia("combo_pick", "CmbRootLogic|" + b64("取反"), pid)
        ok &= check("change root logic to NOT", r == "OK", r)
        time.sleep(0.6)
        t_after = info("TxtInsertTarget")
        ok &= check("root logic changed to NOT (hint follows)",
                    t_after is not None and "取反" in t_after["name"], repr(t_after))
        uia("invoke", "BtnUndo", pid)
        time.sleep(0.9)
        root_now = info("CmbRootLogic")
        ok &= check("undo restores root logic to AND",
                    root_now is not None and root_now["sel"] == "全部满足", repr(root_now))
        uia("invoke", "BtnRedo", pid)
        time.sleep(0.8)
        root_redo = info("CmbRootLogic")
        ok &= check("redo re-applies NOT",
                    root_redo is not None and root_redo["sel"] == "取反", repr(root_redo))
        uia("invoke", "BtnUndo", pid)
        time.sleep(0.8)
        ok &= check("second undo returns to AND",
                    (info("CmbRootLogic") or {}).get("sel") == "全部满足")

        # ================================================================
        # D. 保存整条规则 → 检查 JSON
        # ================================================================
        print("--- D. 保存整条规则 → source / action_steps JSON ---", flush=True)
        print("  set TxtName:", uia("text", "TxtName=" + RULE_NAME, pid), flush=True)
        time.sleep(0.3)
        print("  invoke BtnSave:", uia("invoke", "BtnSave", pid), flush=True)
        time.sleep(2.2)

        rule = get_rule(RULE_NAME)
        ok &= check("saved rule found via IPC", rule is not None)
        if rule is not None:
            conds = rule.get("conditions", {}).get("conditions", [])
            print("  conds:", repr(conds), flush=True)
            ok &= check("3 source conditions saved", len(conds) == 3, repr(conds))
            if len(conds) == 3:
                s0, s1, s2 = conds[0], conds[1], conds[2]
                ok &= check("process source JSON fields",
                            s0.get("source", {}).get("type") == "process" and
                            s0.get("source", {}).get("process", {}).get("pattern") == "chatty.exe" and
                            s0.get("source", {}).get("process_event") == "not_running", repr(s0))
                ok &= check("window source JSON fields",
                            s1.get("source", {}).get("type") == "window" and
                            s1.get("source", {}).get("window_title", {}).get("pattern") == "记事本",
                            repr(s1))
                ok &= check("schedule source JSON fields",
                            s2.get("source", {}).get("type") == "schedule" and
                            s2.get("source", {}).get("schedule_minute") == 9 * 60 + 30 and
                            s2.get("source", {}).get("schedule_days_mask") == 0x7F, repr(s2))
            steps = rule.get("action_steps", [])
            print("  action_steps:", repr(steps), flush=True)
            kinds = [st.get("kind") for st in steps]
            ok &= check("5 action steps saved in order",
                        kinds == ["wait", "run_application", "run_service", "run_command",
                                  "trigger_rule"], repr(kinds))
            if len(steps) == 5:
                ok &= check("wait step delay_ms=500", steps[0].get("delay_ms") == 500, repr(steps[0]))
                ok &= check("run_application targets notepad app id",
                            steps[1].get("target_application_id") not in (None, ""), repr(steps[1]))
                ok &= check("run_service stops Spooler",
                            steps[2].get("target_service_name") == "Spooler" and
                            steps[2].get("service_start") is False, repr(steps[2]))
                ok &= check("run_command ver", steps[3].get("command_line") == "ver", repr(steps[3]))
                ok &= check("trigger_rule targets v12_b",
                            steps[4].get("target_rule_id") == "v12_b", repr(steps[4]))
            print("  rule id:", rule.get("id"), flush=True)

        # ================================================================
        # E. 单条规则导出 / 导入
        # ================================================================
        print("--- E. 规则导出 / 导入 roundtrip ---", flush=True)
        orig_id = (rule or {}).get("id", "")
        export_p = ipc("rule.export", {"id": orig_id})
        exported = export_p.get("payload", {}).get("rule")
        ok &= check("rule.export returns full rule JSON",
                    isinstance(exported, dict) and exported.get("name") == RULE_NAME,
                    repr(export_p.get("type")))
        import_p = ipc("rule.import", {"rule": exported})
        imp = import_p.get("payload", {})
        new_id = imp.get("id") or ""
        ok &= check("rule.import regenerates Id on conflict",
                    bool(new_id) and new_id != orig_id, repr(new_id))
        ok &= check("rule.import renames duplicate name with suffix (2)",
                    imp.get("name", "").endswith("(2)"), repr(imp.get("name")))
        imported = imp.get("rule", {})
        imp_conds = imported.get("conditions", {}).get("conditions", []) if isinstance(imported, dict) else []
        imp_steps = imported.get("action_steps", []) if isinstance(imported, dict) else []
        ok &= check("import preserves 3 source conditions + 5 action steps",
                    len(imp_conds) == 3 and len(imp_steps) == 5,
                    "conds=%d steps=%d" % (len(imp_conds), len(imp_steps)))
        names = [r.get("name") for r in ipc("rule.get_list").get("payload", {}).get("rules", [])]
        ok &= check("imported rule visible in rule.get_list", imp.get("name") in names, repr(names))

        # ================================================================
        # F. 场景（互斥启用一组规则）
        # ================================================================
        print("--- F. 场景 save / apply / delete + 规则页 UI ---", flush=True)
        save_p = ipc("scene.save", {"scene": {"name": SCENE_A, "rule_ids": ["v12_b"]}})
        scene_a = save_p.get("payload", {}).get("scene", {})
        scene_a_id = scene_a.get("id", "")
        ok &= check("scene.save returns scene id", bool(scene_a_id), repr(save_p))
        apply_p = ipc("scene.apply", {"id": scene_a_id})
        ok &= check("scene.apply ok", apply_p.get("payload", {}).get("ok") is True, repr(apply_p))
        states = enabled_states()
        ok &= check("scene.apply enables only v12_b, disables rest",
                    states.get("v12_b") is True and states.get("v12_c") is False and
                    all(not v for k, v in states.items() if k != "v12_b"), repr(states))
        save2 = ipc("scene.save", {"scene": {"name": SCENE_B, "rule_ids": ["v12_c"]}})
        scene_b_id = save2.get("payload", {}).get("scene", {}).get("id", "")
        ipc("scene.apply", {"id": scene_b_id})
        states2 = enabled_states()
        ok &= check("second scene switches state (v12_c on, v12_b off)",
                    states2.get("v12_c") is True and states2.get("v12_b") is False, repr(states2))
        del_p = ipc("scene.delete", {"id": scene_b_id})
        ok &= check("scene.delete ok", del_p.get("payload", {}).get("ok") is True, repr(del_p))
        sc_list = ipc("scene.get_list").get("payload", {}).get("scenes", [])
        ok &= check("deleted scene absent from scene.get_list",
                    all(s.get("id") != scene_b_id for s in sc_list),
                    repr([s.get("name") for s in sc_list]))
        # 规则页 UI：先切到概览再切回规则页，强制触发一次页面重新加载（Refresh + ReloadScenes），
        # 否则本就在规则页时 mainnav 选中项没变化、不会导航，CmbScene 仍是旧场景列表。
        print("  mainnav overview(0):", uia("mainnav", 0, pid), flush=True)
        time.sleep(0.8)
        print("  mainnav rules(2):", uia("mainnav", 2, pid), flush=True)
        time.sleep(1.4)
        ok &= wait_ctrl("CmbScene", 8.0)
        cmb = info("CmbScene")
        ok &= check("rules page scene combo present", cmb is not None and cmb["visible"], repr(cmb))
        # 下拉项文本是「{名称}（{条数}）」，SCENE_A 含 1 条规则 → 「UIA场景工作（1 条）」
        scene_pick = uia("combo_pick", "CmbScene|" + b64(SCENE_A + "（1 条）"), pid)
        if scene_pick != "OK":
            print("  info CmbScene after pick attempt:", repr(info("CmbScene")), flush=True)
        ok &= check("pick scene in CmbScene", scene_pick == "OK", scene_pick)
        print("  invoke BtnSceneApply:", uia("invoke", "BtnSceneApply", pid), flush=True)
        time.sleep(1.6)
        states3 = enabled_states()
        ok &= check("UI apply scene enables v12_b and disables v12_c",
                    states3.get("v12_b") is True and states3.get("v12_c") is False, repr(states3))

        # ================================================================
        # G. 日志面板增强
        # ================================================================
        print("--- G. 日志右键过滤 / 清除过滤 / 清空日志 ---", flush=True)
        # rule.test 触发一条带规则名的日志（v12_b：10ms 等待 + run_command ver；等待步骤不写日志，
        # run_command 会写「Action chain / Run command: ver > nul」且 rule 字段 = v12_b）。
        # 禁用态规则不会触发，先兜底按场景 SCENE_A 再应用一次确保 v12_b 启用。
        if enabled_states().get("v12_b") is not True:
            ipc("scene.apply", {"id": scene_a_id})
            time.sleep(0.5)
        ipc("rule.test", {"id": "v12_b"})
        time.sleep(2.2)
        logs_before = ipc("log.get", {"count": 200}).get("payload", {}).get("logs", [])
        own = [l for l in logs_before if l.get("rule") == "v12_b"]
        ok &= check("logs contain rule-tagged entries",
                    len(own) > 0, repr([(l.get("rule"), l.get("action"), l.get("result")) for l in logs_before[-3:]]))

        print("  mainnav logs(4):", uia("mainnav", 4, pid), flush=True)
        ok &= wait_ctrl("LogList", 8.0)
        time.sleep(1.0)
        # 搜索收敛到 v12_b 行，再右键第 0 行 →「按此规则过滤」
        print("  set TxtSearch=v12_b:", uia("text", "TxtSearch=v12_b", pid), flush=True)
        time.sleep(1.5)
        log_rows = rows_of("LogList")
        ok &= check("log list shows rule v12_b rows via search",
                    len(log_rows) > 0 and all("v12_b" in x for x in log_rows), repr(log_rows[:2]))
        if log_rows:
            rt = uia("righttap", "LogList|0", pid)
            ok &= check("right-click log row ok", rt.startswith("OK"), rt)
            time.sleep(0.6)
            mi = uia("menuitem", b64("按此规则过滤"), pid)
            ok &= check("menu item 按此规则过滤 clicked", mi == "OK", mi)
            time.sleep(1.5)
            vis, chip = chip_info()
            ok &= check("filter bar shows rule filter chip",
                        vis and "v12_b" in chip, "vis=%s chip=%s" % (vis, chip))
            # 清除过滤 → 过滤条消失
            print("  invoke BtnClearFilter:", uia("invoke", "BtnClearFilter", pid), flush=True)
            time.sleep(1.3)
            vis2, chip2 = chip_info()
            ok &= check("clear filter hides filter bar", not vis2, "vis=%s chip=%s" % (vis2, chip2))
        # 清空日志：确认框 PrimaryButton → log.get 为空
        print("  invoke BtnClear:", uia("invoke", "BtnClear", pid), flush=True)
        time.sleep(1.1)
        print("  invoke dlgbtn PrimaryButton:", uia("dlgbtn", "PrimaryButton", pid), flush=True)
        time.sleep(1.4)
        logs_after = ipc("log.get", {"count": 200}).get("payload", {}).get("logs", [])
        ok &= check("clear logs empties history", len(logs_after) == 0, "count=%d" % len(logs_after))
    finally:
        for d in (daemon_pids() - before_daemons):
            subprocess.run(["taskkill", "/F", "/PID", str(d)], capture_output=True)
        subprocess.run(["taskkill", "/F", "/PID", str(ui.pid)], capture_output=True)
        time.sleep(0.5)
        shutil.rmtree(PROFILE, ignore_errors=True)

    print("RESULT:", "PASS" if ok else "FAIL", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
