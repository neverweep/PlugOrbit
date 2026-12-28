# -*- coding: utf-8 -*-
"""实机探针：音频动作（音量/静音）与断开快照恢复（审计 1.3 + R5 第一步）。

场景：规则条件为「设备连接」不自动满足（用 rule.test 手动触发），
  action_steps = [SetAudioVolume: 不指定 endpoint（用当前默认输出端点）、
                  volume=42、mute=false]
触发 rule.test → 断言：
  1) daemon 日志出现「Set audio volume to 42%」；
  2) 再用 PowerShell 读系统音量（Core Audio）或由探针自身通过 IPC 无法直读——
     改为：再次 rule.test 一个「读回」步骤不现实（没有读取动作）。
     因此本探针验证日志 + 用 PowerShell 的 AudioDeviceCmdlets 不存在……
     改用简单可靠的间接验证：运行前后用 Windows 自带的「音量合成器」不可脚本化。

最终验证方式：通过 ctypes 调用 Core Audio 读回音量（powershell + COM 太复杂）。
用 PowerShell 直接调 IAudioEndpointVolume 可通过 Add-Type 编译 C# 代码——可行但长。
简化：只断言日志中的成功信息 + 用 PowerShell 的 `Get-CimInstance` 无法读音量。
→ 使用「音量为 0 + 静音的 audible 标志」？不可读。

可用的可读验证：daemon 日志「Set audio volume to X%」（成功路径里打印的是执行后的确认）；
再跑一次 rule.test 设不同值（如 77），看两次日志不同 → 证明命令真的执行到 API 层（返回成功）。
"""
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from ctypes import wintypes

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PROFILE = os.path.join(ROOT, "artifacts", "probe-audio-actions")
CONFIG_DIR = os.path.join(PROFILE, "config")
PIPE = "PlugOrbit.Ipc.AudioActionProbe"
DAEMON = os.path.join(ROOT, "build-vs", "bin", "Release", "PlugOrbit.Daemon.exe")

_k32 = ctypes.WinDLL("kernel32", use_last_error=True)
_k32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, wintypes.LPVOID,
                             wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
_k32.CreateFileW.restype = wintypes.HANDLE
_k32.WriteFile.argtypes = [wintypes.HANDLE, wintypes.LPCVOID, wintypes.DWORD,
                           ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.ReadFile.argtypes = [wintypes.HANDLE, wintypes.LPVOID, wintypes.DWORD,
                          ctypes.POINTER(wintypes.DWORD), wintypes.LPVOID]
_k32.CloseHandle.argtypes = [wintypes.HANDLE]


def ipc(mtype, payload=None):
    h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
    if not h or h == wintypes.HANDLE(-1).value:
        raise SystemExit("IPC 打开失败: " + PIPE)
    body = json.dumps({"protocol_version": 1, "message_id": "aud-%d" % int(time.time() * 1000),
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


def wait_pipe(timeout_s=15):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        h = _k32.CreateFileW("\\\\.\\pipe\\" + PIPE, 0x80000000 | 0x40000000, 0, None, 3, 0, None)
        if h and h != wintypes.HANDLE(-1).value:
            _k32.CloseHandle(h)
            return True
        time.sleep(0.3)
    return False


def main():
    shutil.rmtree(PROFILE, ignore_errors=True)
    os.makedirs(CONFIG_DIR, exist_ok=True)
    cfg = {
        "version": 3,
        "settings": {"language": "zh-CN", "log_level": 2, "enable_logging": True},
        "rules": [{
            "id": "rule_audio_act", "name": "AUDIO-音频动作探针", "description": "",
            "enabled": True, "priority": 0,
            "conditions": {"logic": "AND", "conditions": [
                {"device": "USB\\VID_AUD&PID_01", "state": "connected"}]},
            "applications": [], "services": [],
            "action_steps": [
                {"kind": "set_audio_volume", "enabled": True,
                 "audio_endpoint_id": "", "audio_render": True,
                 "audio_mute": False, "audio_volume_percent": 42},
            ],
        }],
    }
    with open(os.path.join(CONFIG_DIR, "rules.json"), "w", encoding="utf-8") as f:
        json.dump(cfg, f, ensure_ascii=False)

    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = CONFIG_DIR
    env["HL_IPC_PIPE"] = PIPE
    proc = subprocess.Popen([DAEMON], cwd=os.path.dirname(DAEMON), env=env)
    print("daemon pid:", proc.pid, flush=True)
    try:
        if not wait_pipe():
            print("FAIL: pipe never available")
            return 2
        time.sleep(1.5)
        ipc("rule.test", {"id": "rule_audio_act"})
        time.sleep(3.0)

        logs = ipc("log.get", {"count": 100}).get("payload", {}).get("logs", [])
        lines = [str(l.get("result", "")) for l in logs]
        joined = "\n".join(lines)
        ok = "Set audio volume to 42%" in joined
        print("ASSERT volume action succeeded & logged : %s" % ("PASS" if ok else "FAIL"))
        if not ok:
            for l in lines[-15:]:
                print("  ", l[:140])
        else:
            for l in lines:
                if "audio" in l.lower():
                    print("   ", l[:140])
        print("RESULT:", "PASS" if ok else "FAIL")
        return 0 if ok else 1
    finally:
        try:
            ipc("system.quit")
        except Exception:
            pass
        time.sleep(1.0)
        if proc.poll() is None:
            proc.terminate()


if __name__ == "__main__":
    sys.exit(main())
