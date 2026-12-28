#!/usr/bin/env python3
"""把 release 构建产物幂等同步到真机运行目录（默认 D:\\Program Files\\PlugOrbit）。

背景：release\\ 是仓库构建输出，但用户实际双击运行的是安装目录里的 exe。
历史上 build-ui.bat 只同步 release\\，导致「编译成功、Build OK」而运行目录
仍是旧版 dll/pri（条件组等修复迟迟不生效）。本脚本在每次 UI 构建后自动补齐这一步。

安全约束：
  - 只复制不同内容的文件（size + sha256 双重判定），不删除任何目标文件；
  - 跳过 config/、logs/ 与 *.log，绝不覆盖用户配置、规则与运行日志；
  - 遇到文件锁或权限错误立即报错退出，绝不静默跳过。
"""
from __future__ import annotations

import argparse
import hashlib
import os
import shutil
import sys

DEFAULT_INSTALL_DIR = r"D:\Program Files\PlugOrbit"


def sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def should_skip(rel: str) -> bool:
    parts = rel.replace("\\", "/").lower().split("/")
    # artifacts（开发/验收截图）不是运行时资源，以前会被一并同步进安装目录
    return parts[0] in ("config", "logs", "artifacts") or rel.lower().endswith(".log")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--from", dest="src", required=True, help="构建输出目录（release）")
    ap.add_argument("--to", dest="dst", default=os.environ.get("HL_INSTALL_DIR", DEFAULT_INSTALL_DIR),
                    help="真机运行目录")
    ap.add_argument("--dry-run", action="store_true", help="只列出将复制的文件")
    args = ap.parse_args()

    src = os.path.abspath(args.src)
    dst = os.path.abspath(args.dst)
    if not os.path.isdir(src):
        print(f"[sync-runtime] 源目录不存在：{src}", file=sys.stderr)
        return 1
    if not os.path.isdir(dst):
        print(f"[sync-runtime] 运行目录不存在，跳过：{dst}", file=sys.stderr)
        return 0

    changed: list[str] = []
    errors: list[str] = []
    for root, _dirs, files in os.walk(src):
        for name in files:
            src_file = os.path.join(root, name)
            rel = os.path.relpath(src_file, src)
            if should_skip(rel):
                continue
            dst_file = os.path.join(dst, rel)
            if os.path.isfile(dst_file) and os.path.getsize(dst_file) == os.path.getsize(src_file):
                try:
                    if sha256(dst_file) == sha256(src_file):
                        continue
                except OSError as exc:
                    errors.append(f"读取目标失败 {rel}: {exc}")
                    continue
            changed.append(rel)
            if args.dry_run:
                continue
            os.makedirs(os.path.dirname(dst_file), exist_ok=True)
            try:
                shutil.copy2(src_file, dst_file)
            except OSError as exc:
                errors.append(f"复制失败 {rel}: {exc}")

    if errors:
        print(f"[sync-runtime] {len(errors)} file(s) locked/failed; "
              f"{len(changed) - len(errors)} file(s) updated.", file=sys.stderr)
        for line in errors:
            print("[sync-runtime] " + line, file=sys.stderr)
        print("[sync-runtime] Exit the running PlugOrbit UI and tray daemon, then rerun:",
              file=sys.stderr)
        print(f'  python scripts/sync-runtime.py --from "{src}" --to "{dst}"', file=sys.stderr)
        return 1

    print(f"[sync-runtime] {src} -> {dst}：更新 {len(changed)} 个文件")
    for rel in changed:
        print("  + " + rel)
    return 0


if __name__ == "__main__":
    sys.exit(main())
