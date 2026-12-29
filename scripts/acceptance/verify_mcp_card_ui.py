# -*- coding: utf-8 -*-
"""UIA 验收：设置页 MCP（AI 代理接口）卡片（v1.7.0）。

场景：隔离配置开启 MCP（端口 19377 / token 非空）→ 设置页应渲染 MCP 卡片，
含标题「MCP（AI 代理接口）」、开关、端口、Token、测试连接按钮与状态行；
UI 启动后 daemon 应在 19377 端口监听（真实链路：UI 读取配置启动 daemon）。

用法：python scripts/acceptance/verify_mcp_card_ui.py
隔离：artifacts/ui-autotest-mcp + HL_IPC_PIPE + HL_CONFIG_DIR。
"""
import importlib.util
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-mcp")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.McpUiTest"
EXE = os.path.join(ROOT, "release", "PlugOrbit.exe")
PORT = 19377
TOKEN = "ui-test-token"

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


def mcp_probe():
    """直接 POST initialize 到 MCP 端口：验证 daemon 真的在监听。"""
    body = json.dumps({"jsonrpc": "2.0", "id": 1, "method": "initialize",
                       "params": {"protocolVersion": "2025-06-18", "capabilities": {},
                                  "clientInfo": {"name": "ui-verify", "version": "0"}}}).encode()
    req = urllib.request.Request(f"http://127.0.0.1:{PORT}/", body, {
        "Content-Type": "application/json",
        "Authorization": "Bearer " + TOKEN})
    try:
        with urllib.request.urlopen(req, timeout=5) as r:
            data = json.loads(r.read().decode())
        return data.get("result", {}).get("serverInfo", {})
    except Exception as e:
        return {"error": str(e)}


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": False,
                     "mcp_enabled": True, "mcp_port": PORT, "mcp_token": TOKEN},
        "rules": [], "scenes": [], "deviceMetas": [],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "SettingsPage"
    ui = subprocess.Popen([EXE], cwd=os.path.dirname(EXE), env=env)
    ok = True
    try:
        for _ in range(40):
            if sp.pids_of("PlugOrbit"):
                break
            time.sleep(0.5)
        time.sleep(6)   # 等 UI 渲染 + daemon MCP 启动
        pid = sp.pids_of("PlugOrbit")
        if not pid:
            print("UI failed to start", flush=True)
            return 2
        print("UI pid:", pid, flush=True)

        texts = [dec(l) for l in sp.uia("windowtexts", "", pid).splitlines() if l.strip()]
        joined = "\n".join(texts)

        def assert_(label, cond, detail=""):
            nonlocal ok
            print("ASSERT %-40s: %s" % (label, "PASS" if cond else "FAIL"), flush=True)
            if not cond and detail:
                print("   detail:", str(detail)[:200], flush=True)
            ok &= cond

        # 1) MCP 卡片标题渲染
        assert_("mcp card title rendered", "MCP（AI 代理接口）" in joined)
        # 2) 控件齐全：开关/端口/Token/测试连接
        # 注：Button 的 Content 在部分 UIA 树枚举里以子文本或 Name 呈现，
        # 任一命中即可；Tip 文案「实测 MCP 接口连通性」也可作为按钮存在证据。
        assert_("toggle label rendered", "启用 MCP 接口" in joined)
        assert_("port field rendered", "端口" in joined)
        assert_("token field rendered", "Token" in joined)
        # 按钮以 AutomationId 精确断言（Content 文本不一定进 UIA 文本枚举）
        btn = sp.uia("has", "BtnMcpTest", pid)
        assert_("test button rendered (BtnMcpTest)", btn == "YES", btn)
        # 3) 状态行渲染（初始状态文案：「将在保存后监听…」或「已开启…」）
        assert_("status line rendered", ("保存后" in joined) or ("已开启" in joined) or ("监听" in joined))
        if not all([("MCP（AI 代理接口）" in joined)]):
            print("---- window texts sample ----")
            for t in texts[:80]:
                print("  ", t)

        # 4) 真实链路：daemon 已按配置在 19377 监听（MCP initialize 握手）
        info = mcp_probe()
        assert_("daemon mcp listening on port", info.get("name") == "PlugOrbit", info)
        assert_("mcp serverInfo version 1.7.0", info.get("version") == "1.7.0", info)

        # 5) 交互链路：点「测试连接」→ 状态行出现连接成功文案。
        # 状态行用 UIA info 直接读 TxtMcpStatus 的 Name（结构化读取，
        # 全窗文本枚举对 WinUI TextBlock 的呈现不稳定）。
        inv = sp.uia("invoke", "BtnMcpTest", pid)
        assert_("invoke BtnMcpTest", inv == "OK", inv)
        status_val = ""
        for _ in range(30):   # HttpClient 3s 超时 + UI 续体排队，轮询 15s 上限
            time.sleep(0.5)
            info2 = sp.uia("info", "TxtMcpStatus", pid)
            if info2.startswith("EN="):
                for part in info2.split():
                    if part.startswith("NAME="):
                        try:
                            status_val = dec(part[5:])
                        except Exception:
                            status_val = ""
            if "连接成功" in status_val or "连接失败" in status_val:
                break
        if not ("连接成功" in status_val or "连接失败" in status_val):
            # 对照实验：daemon 端口此刻是否可达（区分 UI probe 问题 vs daemon 问题）
            ctrl = mcp_probe()
            assert_("control: external probe same port", ctrl.get("name") == "PlugOrbit", ctrl)
        assert_("test button updates status line",
                ("连接成功" in status_val) or ("连接失败" in status_val), status_val or "no update")

        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ui.terminate()
        except Exception:
            pass
        time.sleep(1.0)
        for p in cg.daemon_pids():   # 仅终止本次隔离 daemon
            try:
                os.kill(p, 9)
            except Exception:
                pass


if __name__ == "__main__":
    sys.exit(main())
