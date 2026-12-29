#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""daemon 空闲资源占用实测探针（第 6 轮 A：CPU/内存优化的判据）。

做法：
  1. 用隔离配置档案（HL_CONFIG_DIR）启动 daemon，避免污染真实配置；
     HL_IPC_PIPE 用唯一值，避免与本机真机 daemon 或残留实例互斥冲突。
  2. 等待 N 秒让各监听模块完成初始扫描与首轮轮询（丢弃启动开销）。
  3. 采样窗口内的 CPU 时间 / 工作集 / 私有内存 / 句柄 / 线程。
  4. 输出 CPU 折算值，供优化前后对照。

用法：
  python scripts/probe-daemon-idle.py [--daemon <exe>] [--seconds 30] [--warmup 6]
"""
import argparse
import ctypes
import ctypes.wintypes as wintypes
import os
import shutil
import subprocess
import sys
import tempfile
import time

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)

PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
TH32CS_SNAPTHREAD = 0x00000004


class FILETIME(ctypes.Structure):
    _fields_ = [("dwLowDateTime", wintypes.DWORD),
                ("dwHighDateTime", wintypes.DWORD)]

    @property
    def value(self):
        return (self.dwHighDateTime << 32) | self.dwLowDateTime


class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD),
                ("PageFaultCount", wintypes.DWORD),
                ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t)]


class THREADENTRY32(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD),
                ("cntUsage", wintypes.DWORD),
                ("th32ThreadID", wintypes.DWORD),
                ("th32OwnerProcessID", wintypes.DWORD),
                ("tpBasePri", ctypes.c_long),
                ("tpDeltaPri", ctypes.c_long),
                ("dwFlags", wintypes.DWORD)]


class ProcReader:
    """通过 OpenProcess 拿真实句柄读指标（伪句柄不支持 GetProcessTimes）。"""

    def __init__(self, pid):
        self.pid = pid
        self.h = kernel32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
        if not self.h:
            raise ctypes.WinError(ctypes.get_last_error())

    def close(self):
        if self.h:
            kernel32.CloseHandle(self.h)
            self.h = None

    def cpu_time(self):
        """(总 CPU 秒, 内核秒, 用户秒)。"""
        creation, exit_t, kernel, user = FILETIME(), FILETIME(), FILETIME(), FILETIME()
        if not kernel32.GetProcessTimes(wintypes.HANDLE(self.h),
                                        ctypes.byref(creation), ctypes.byref(exit_t),
                                        ctypes.byref(kernel), ctypes.byref(user)):
            return None
        hz = 10000000.0
        return (kernel.value / hz + user.value / hz, kernel.value / hz, user.value / hz)

    def memory(self):
        c = PROCESS_MEMORY_COUNTERS()
        c.cb = ctypes.sizeof(c)
        if not psapi.GetProcessMemoryInfo(wintypes.HANDLE(self.h), ctypes.byref(c), c.cb):
            return None
        return c

    def handles(self):
        n = wintypes.DWORD()
        if not kernel32.GetProcessHandleCount(wintypes.HANDLE(self.h), ctypes.byref(n)):
            return -1
        return n.value

    def threads(self):
        CreateToolhelp32Snapshot = kernel32.CreateToolhelp32Snapshot
        CreateToolhelp32Snapshot.restype = wintypes.HANDLE
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0)
        te = THREADENTRY32()
        te.dwSize = ctypes.sizeof(te)
        count = 0
        if kernel32.Thread32First(snap, ctypes.byref(te)):
            while True:
                if te.th32OwnerProcessID == self.pid:
                    count += 1
                if not kernel32.Thread32Next(snap, ctypes.byref(te)):
                    break
        kernel32.CloseHandle(snap)
        return count


def mingw_runtime_dirs(repo_root):
    """MinGW 构建产物依赖 libc++.dll / libunwind.dll，需在 PATH 中可见。"""
    out = []
    base = os.path.join(repo_root, "artifacts", "toolchain", "llvm-mingw")
    if os.path.isdir(base):
        for d in os.listdir(base):
            p = os.path.join(base, d, "bin")
            if os.path.isdir(p):
                out.append(p)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--daemon", default=None, help="daemon exe 路径")
    ap.add_argument("--seconds", type=float, default=30.0)
    ap.add_argument("--warmup", type=float, default=6.0)
    ap.add_argument("--label", default="")
    ap.add_argument("--config-dir", default=None,
                    help="daemon 配置目录（默认用临时空目录 = 空配置场景）")
    args = ap.parse_args()

    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    exe = args.daemon
    if not exe:
        for cand in ("build-mingw/bin/PlugOrbit.Daemon.exe",
                     "build-vs/bin/Release/PlugOrbit.Daemon.exe",
                     "release/PlugOrbit.Daemon.exe"):
            p = os.path.join(repo_root, cand)
            if os.path.exists(p):
                exe = p
                break
    if not exe or not os.path.exists(exe):
        print("FAIL: daemon exe not found")
        return 2
    exe = os.path.abspath(exe)

    cfgdir = tempfile.mkdtemp(prefix="hl_idle_")
    # 指定了配置目录时，把该目录里的 rules.json 复制进隔离目录（不污染源目录）
    if args.config_dir:
        src = os.path.join(args.config_dir, "rules.json")
        if not os.path.exists(src):
            print(f"FAIL: no rules.json in {args.config_dir}")
            return 2
        shutil.copy2(src, os.path.join(cfgdir, "rules.json"))
        print(f"config src: {src}")
    env = dict(os.environ)
    env["HL_CONFIG_DIR"] = cfgdir
    env["HL_IPC_PIPE"] = "PlugOrbitIdleProbe%d" % int(time.time() * 1000)
    rt = mingw_runtime_dirs(repo_root)
    if rt:
        env["PATH"] = os.pathsep.join(rt + [env.get("PATH", "")])

    proc = subprocess.Popen([exe], env=env,
                            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    pid = proc.pid
    print(f"daemon   : {exe}")
    print(f"pid      : {pid}")
    print(f"config   : {cfgdir} (isolated)")
    print(f"warmup   : {args.warmup:.1f}s   measure: {args.seconds:.1f}s")
    if args.label:
        print(f"label    : {args.label}")
    print()

    time.sleep(args.warmup)
    if proc.poll() is not None:
        print(f"FAIL: daemon exited early (code {proc.returncode})")
        shutil.rmtree(cfgdir, ignore_errors=True)
        return 2

    reader = ProcReader(pid)
    t1 = reader.cpu_time()
    m1 = reader.memory()
    h1 = reader.handles()
    n1 = reader.threads()
    w1 = time.time()

    time.sleep(args.seconds)

    t2 = reader.cpu_time()
    m2 = reader.memory()
    h2 = reader.handles()
    n2 = reader.threads()
    w2 = time.time()
    reader.close()

    wall = w2 - w1
    cpu = (t2[0] - t1[0]) if (t1 and t2) else 0.0
    kern = (t2[1] - t1[1]) if (t1 and t2) else 0.0
    user = (t2[2] - t1[2]) if (t1 and t2) else 0.0

    print("=== idle sample ===")
    print(f"wall              : {wall:.2f} s")
    print(f"cpu total         : {cpu:.4f} s   ({cpu / wall * 100:.3f}% of one core)")
    print(f"  kernel          : {kern:.4f} s")
    print(f"  user            : {user:.4f} s")
    print(f"cpu per 10 s      : {cpu / wall * 10:.4f} s")
    print(f"cpu per 60 s      : {cpu / wall * 60:.4f} s")
    if m1 and m2:
        print(f"working set       : {m2.WorkingSetSize / 1048576:.2f} MB "
              f"(peak {m2.PeakWorkingSetSize / 1048576:.2f} MB)")
        print(f"private (pagefile): {m2.PagefileUsage / 1048576:.2f} MB")
    print(f"handles           : {h1} -> {h2}")
    print(f"threads           : {n1} -> {n2}")

    proc.terminate()
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        proc.kill()
    shutil.rmtree(cfgdir, ignore_errors=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
