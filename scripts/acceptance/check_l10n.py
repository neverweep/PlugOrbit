#!/usr/bin/env python3
"""Strict localization resource checker.

Verifies:
  1. zh-CN and en-US Resources.resw have identical key sets.
  2. en-US values contain no CJK.
  3. Every CJK UI string literal / XAML attribute value in src/ui is present as a key
     in both resw files (so the UI can never fall back to Chinese source text).
"""
from __future__ import annotations

import glob
import os
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STR = os.path.join(ROOT, "src", "ui", "Strings")
CJK = re.compile(r"[\u4e00-\u9fff]")
# Files whose CJK literals are demo/user data rather than UI copy
DATA_FILES = {"Services/DemoLauncherService.cs", "Models/Models.cs"}


def load_resw(culture: str) -> dict[str, str]:
    path = os.path.join(STR, culture, "Resources.resw")
    root = ET.parse(path).getroot()
    return {e.get("name"): (e.find("value").text or "") for e in root.findall("data")}


def collect_source_keys() -> list[tuple[str, int, str]]:
    out: list[tuple[str, int, str]] = []
    for path in sorted(glob.glob(os.path.join(ROOT, "src", "ui", "**", "*"), recursive=True)):
        if not path.endswith((".cs", ".xaml")):
            continue
        rel = os.path.relpath(path, os.path.join(ROOT, "src", "ui")).replace("\\", "/")
        if rel in DATA_FILES:
            continue
        for i, line in enumerate(open(path, encoding="utf-8"), 1):
            s = line.strip()
            if s.startswith("//") or s.startswith("<!--"):
                continue
            if path.endswith(".xaml"):
                for attr, val in re.findall(r'([A-Za-z0-9_:.]+)="([^"]*)"', line):
                    if CJK.search(val):
                        key = val.split("|", 1)[0] if attr == "loc:Localize.Tip" else val
                        out.append((rel, i, key))
            else:
                for val in re.findall(r'"((?:[^"\\]|\\.)*)"', line):
                    if CJK.search(val):
                        out.append((rel, i, val))
    return out


def main() -> int:
    zh = load_resw("zh-CN")
    en = load_resw("en-US")
    errors: list[str] = []
    if set(zh) != set(en):
        errors.append(f"key sets differ: zh-only={sorted(set(zh)-set(en))[:10]}, en-only={sorted(set(en)-set(zh))[:10]}")
    bad_en = [k for k, v in en.items() if CJK.search(v)]
    if bad_en:
        errors.append(f"en-US values contain CJK: {bad_en[:10]}")
    frags = sorted(((k, v) for k, v in en.items() if CJK.search(k)), key=lambda kv: -len(kv[0]))
    missing: list[tuple[str, int, str]] = []
    for rel, line, key in collect_source_keys():
        if key in zh and key in en:
            continue
        # C# interpolation syntax fragments (e.g. "已{(enabled ? ") are not text.
        if "{(" in key or ")}" in key:
            continue
        # Interpolated/format strings are translated via fragment entries in en-US resw.
        if "{" in key or "}" in key:
            s = key
            for k, v in frags:
                if k in s:
                    s = s.replace(k, v)
            if not CJK.search(s):
                continue
        missing.append((rel, line, key))
    if missing:
        uniq = sorted({k for _, _, k in missing})
        errors.append(f"{len(missing)} source CJK strings not covered ({len(uniq)} unique): {uniq[:20]}")
    if errors:
        for e in errors:
            print("[FAIL]", e)
        return 1
    print(f"[OK] zh-CN/en-US symmetric, {len(zh)} keys, en-US CJK-free, all source strings covered")
    return 0


if __name__ == "__main__":
    sys.exit(main())
