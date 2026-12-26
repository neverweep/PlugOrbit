# -*- coding: utf-8 -*-
"""四项增强的隔离启动与验收驱动。

先检查用户真机 daemon 是否占用全局单实例互斥；若在运行则直接退出并提示用户
先退出托盘（绝不擅自结束用户进程）。确认空闲后以独立 HL_CONFIG_DIR + HL_IPC_PIPE
启动新 daemon 与 UI，运行 verify-enhancements.py，最后只清理本次启动的进程。

用法：python scripts/run-enhancements-verify.py
"""
import ctypes
import importlib.util
import json
import os
import shutil
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "ui-autotest-enhancements")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.Autotest"


def daemon_mutex_held():
    """检查隔离管道对应的单实例互斥；HL_IPC_PIPE 与互斥名同步隔离，
    因此真机 daemon 在跑也不影响本验收，只有上一次隔离 daemon 未清理才会命中。"""
    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.OpenMutexW.argtypes = [wintypes.DWORD, wintypes.BOOL, wintypes.LPCWSTR]
    k32.OpenMutexW.restype = wintypes.HANDLE
    h = k32.OpenMutexW(0x00100000, False, "PlugOrbit.Daemon.Mutex." + PIPE)  # SYNCHRONIZE
    if h:
        k32.CloseHandle(h)
        return True
    return False


def prepare_profile():
    if os.path.isdir(PROFILE):
        shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    default_src = os.path.join(ROOT, "config", "rules.default.json")
    if os.path.isfile(default_src):
        shutil.copyfile(default_src, os.path.join(CONFIG_DIR, "rules.default.json"))
    # 放一条初始规则，验证 config.preview 的 removed/changed 计数
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump({
            "version": 2,
            "settings": {"log_max_file_size_kb": 1024, "log_level": 2, "enable_logging": True},
            "rules": [{"id": "baseline", "name": "基线规则", "enabled": True,
                       "conditions": {"logic": "AND", "conditions": []}, "applications": []}],
            "device_meta": [],
        }, f, ensure_ascii=False)


def env_for_isolation():
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    env["HL_UI_PAGE"] = "SettingsPage"
    return env


def wait_pipe(timeout=25):
    # 让动态加载的验收模块也看到隔离管道名，否则会误连默认管道
    os.environ["HL_IPC_PIPE"] = PIPE
    os.environ["HL_CONFIG_DIR"] = CONFIG_DIR
    spec = importlib.util.spec_from_file_location(
        "hl_enh_verify", os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                      "verify-enhancements.py"))
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            if mod.ipc("system.ping").get("type") == "system.pong":
                return True
        except SystemExit:
            pass
        except Exception:
            pass
        time.sleep(0.4)
    return False


def kill_pid(pid):
    if not pid:
        return
    subprocess.run(["taskkill", "/F", "/PID", str(pid)],
                   capture_output=True, text=True, errors="replace")


def main():
    if daemon_mutex_held():
        print("检测到上一次隔离 daemon 尚未退出（隔离互斥仍被占用）。")
        print("为避免影响你的真机 daemon，本脚本不会按镜像名杀进程；请先关闭残留的隔离验收进程。")
        return 2
    prepare_profile()
    env = env_for_isolation()
    daemon_exe = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")
    if not os.path.isfile(daemon_exe):
        daemon_exe = os.path.join(ROOT, "release", "PlugOrbit.Daemon.exe")
    ui_exe = os.path.join(ROOT, "release", "PlugOrbit.exe")
    daemon = subprocess.Popen([daemon_exe], cwd=os.path.dirname(daemon_exe), env=env)
    ui = None
    try:
        if not wait_pipe():
            print("隔离 daemon 管道未就绪")
            return 1
        print("隔离 daemon 就绪:", daemon_exe, "pid=", daemon.pid, flush=True)
        ui = subprocess.Popen([ui_exe], cwd=os.path.dirname(ui_exe), env=env)
        time.sleep(4.0)
        code = subprocess.call([sys.executable, os.path.join(
            os.path.dirname(os.path.abspath(__file__)), "verify-enhancements.py")], env=env)
        return code
    finally:
        kill_pid(ui.pid if ui else None)
        kill_pid(daemon.pid)
        time.sleep(0.5)


if __name__ == "__main__":
    sys.exit(main())
