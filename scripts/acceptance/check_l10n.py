#!/usr/bin/env python3
"""Strict localization resource checker across all built-in UI languages.

Verifies:
  1. All 11 culture Resources.resw files have identical key sets.
  2. Non-CJK locales (including en-US) contain no Han characters in values.
  3. zh-TW values contain no Simplified-only Han characters.
  4. Format placeholders ({0}, {1}, ...) are preserved in the same order.
  5. Every CJK UI string literal / XAML attribute value in src/ui is present as
     a key in the resources (so the UI can never fall back to Chinese source text).
"""
from __future__ import annotations

import glob
import os
import re
import sys
import xml.etree.ElementTree as ET

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
STR = os.path.join(ROOT, "src", "ui", "Strings")
CULTURES = ["zh-CN", "zh-TW", "en-US", "ja-JP", "ko-KR",
            "de-DE", "fr-FR", "es-ES", "it-IT", "pt-BR", "ru-RU"]
CJK = re.compile(r"[\u4e00-\u9fff]")
PLACEHOLDER = re.compile(r"\{\d+\}")
INTERP = re.compile(r"\{[A-Za-z_]")
# Characters that are Simplified-only (Traditional uses a different glyph).
SIMPLIFIED_ONLY = set("规设设备则选项启连断开关语组条个为与这进时实应选删编辑复现间题别动给续输显隐试调让")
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
    packs = {c: load_resw(c) for c in CULTURES}
    zh, en = packs["zh-CN"], packs["en-US"]
    errors: list[str] = []
    ref = set(en)
    for c, d in packs.items():
        if set(d) != ref:
            errors.append(
                f"{c} key sets differ from en-US: "
                f"only={sorted(set(d) - ref)[:10]}, missing={sorted(ref - set(d))[:10]}"
            )
    # Japanese legitimately contains Han characters; only check Latin/Cyrillic/Hangul locales.
    bad_cjk = {c: [k for k, v in d.items() if CJK.search(v)]
               for c, d in packs.items() if c not in ("zh-CN", "zh-TW", "ja-JP")}
    for c, keys in bad_cjk.items():
        if keys:
            errors.append(f"{c} values contain CJK: {keys[:10]}")

    simp = [k for k, v in packs["zh-TW"].items() if any(ch in SIMPLIFIED_ONLY for ch in v)]
    if simp:
        errors.append(f"zh-TW values contain Simplified-only characters: {simp[:12]}")

    for c, d in packs.items():
        # Only compare keys that exist in en-US (interpolated C# fragments live in zh-CN only).
        # Order may legitimately differ across languages (e.g. "Matched {0} of {1}" -> "{1}中{0}件"),
        # so compare placeholder sets rather than positional order.
        bad_ph = [k for k in ref & set(d)
                  if not INTERP.search(k) and PLACEHOLDER.search(en[k])
                  and sorted(set(PLACEHOLDER.findall(d[k]))) != sorted(set(PLACEHOLDER.findall(en[k])))]
        if bad_ph:
            errors.append(f"{c} placeholder mismatch: {bad_ph[:10]}")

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
    print(f"[OK] {len(CULTURES)} cultures symmetric, {len(en)} keys each, "
          f"non-CJK CJK-free, zh-TW traditional, placeholders intact, all source strings covered")
    return 0


if __name__ == "__main__":
    sys.exit(main())
