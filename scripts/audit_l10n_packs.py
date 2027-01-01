#!/usr/bin/env python3
"""Quality audit for generated PlugOrbit UI language packs.

Reports per-culture:
  * placeholder integrity vs en-US
  * unexpected CJK / Simplified-only characters
  * identical-to-English ratio (detects failed or skipped translations)
  * XML/control character anomalies and empty values
"""
from __future__ import annotations

import os
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STR = os.path.join(ROOT, "src", "ui", "Strings")
CULTURES = ["zh-CN", "zh-TW", "en-US", "ja-JP", "ko-KR",
            "de-DE", "fr-FR", "es-ES", "it-IT", "pt-BR", "ru-RU"]
CJK = re.compile(r"[\u4e00-\u9fff]")
PH = re.compile(r"\{\d+\}")
INTERP = re.compile(r"\{[A-Za-z_]")
SIMPLIFIED_ONLY = set("规设设备则选项启连断开关语组条个为与这进时实应选删编辑复现间题别动给续输显隐试调让")
CONTROL = re.compile(r"[\x00-\x08\x0b\x0c\x0e-\x1f]")


def load(c: str) -> dict[str, str]:
    return {e.get("name"): (e.find("value").text or "")
            for e in ET.parse(os.path.join(STR, c, "Resources.resw")).getroot().findall("data")}


def main() -> int:
    en = load("en-US")
    failed = False
    print(f"{'culture':8} {'keys':>5} {'ph':>4} {'cjk':>5} {'same-en':>8} {'empty':>5} {'ctrl':>4}")
    for c in CULTURES:
        path = os.path.join(STR, c, "Resources.resw")
        if not os.path.exists(path):
            print(f"{c:8} MISSING")
            failed = True
            continue
        d = load(c)
        ph = sum(1 for k, v in d.items() if k in en and not INTERP.search(k)
                 and PH.search(en[k])
                 and sorted(set(PH.findall(v))) != sorted(set(PH.findall(en[k]))))
        cjk = sum(1 for v in d.values() if CJK.search(v)) if c not in ("zh-CN", "zh-TW", "ja-JP") else 0
        simp = sum(1 for v in d.get("zh-TW", {}).values() if any(ch in SIMPLIFIED_ONLY for ch in v)) if c == "zh-TW" else 0
        same = sum(1 for k, v in d.items() if v == en.get(k) and v.strip()) if c not in ("en-US",) else 0
        empty = sum(1 for k, v in d.items() if not v.strip() and en.get(k, "").strip())
        ctrl = sum(1 for v in d.values() if CONTROL.search(v))
        pct = 100.0 * same / max(1, len(d))
        print(f"{c:8} {len(d):5} {ph:4} {cjk + simp:5} {pct:7.1f}% {empty:5} {ctrl:4}")
        if ph or cjk or simp or empty or ctrl:
            failed = True
        # A high identical-to-English ratio in a non-English pack means translation did not run.
        if c not in ("en-US",) and pct > 35.0:
            print(f"  [WARN] {c}: {pct:.1f}% values identical to en-US")
            failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
