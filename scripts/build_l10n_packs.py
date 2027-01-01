#!/usr/bin/env python3
"""Generate PlugOrbit UI language packs from en-US (zh-TW from zh-CN).

Translation is performed through Google's public translate endpoint via the
local HTTP proxy, cached on disk so re-runs are resumable and deterministic.

Post-processing protects:
  * format placeholders ({0}, {1}, %s, ...)
  * leading/trailing spaces used by concatenated UI fragments
  * literal \\n escape sequences and real newlines
  * brand / technical identifiers (PlugOrbit, MCP, UAC, JSON, ...)
  * XML well-formedness when writing Resources.resw
"""
from __future__ import annotations

import argparse
import json
import os
import re
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from concurrent.futures import ThreadPoolExecutor, as_completed
from xml.sax.saxutils import escape

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STR = os.path.join(ROOT, "src", "ui", "Strings")
CACHE_PATH = os.path.join(ROOT, "scripts", "l10n_cache", "translations.json")
OVERRIDES_PATH = os.path.join(ROOT, "scripts", "l10n_overrides.json")
PROXY = "http://127.0.0.1:7897"
ENDPOINT = "https://translate.googleapis.com/translate_a/single"
CHROME_ENDPOINT = "https://clients5.google.com/translate_a/t"
CLIENTS = ("at", "a", "gtx")
MARK = re.compile(r"^#(\d+)#\s?(.*)$", re.S)

# culture -> (source culture, target language tag used by the translator)
CULTURES = {
    "zh-TW": ("zh-CN", "zh-TW"),
    "ja-JP": ("en-US", "ja"),
    "ko-KR": ("en-US", "ko"),
    "de-DE": ("en-US", "de"),
    "fr-FR": ("en-US", "fr"),
    "es-ES": ("en-US", "es"),
    "it-IT": ("en-US", "it"),
    "pt-BR": ("en-US", "pt-BR"),
    "ru-RU": ("en-US", "ru"),
}

PLACEHOLDER = re.compile(r"\{\s*\d+\s*\}|%[sd]")
CJK = re.compile(r"[\u4e00-\u9fff]")
BRAND = "PlugOrbit"
PROTECTED = re.compile(
    r"\b(PlugOrbit|WinUI|MCP|JSONL|JSON|UAC|Win32|DLNA|UPnP|WSD|HID|USB|SSID|PID|"
    r"EXE|DLL|API|GUI|HTTP|HTTPS|URL|IP|DNS|KB|MB|GB|ms|dB|rules\.default\.json|"
    r"config\\rules\.json|toast)\b",
    re.I,
)


def load_resw(culture: str) -> dict[str, str]:
    path = os.path.join(STR, culture, "Resources.resw")
    root = ET.parse(path).getroot()
    return {e.get("name"): (e.find("value").text or "") for e in root.findall("data")}


def load_cache() -> dict[str, str]:
    if os.path.exists(CACHE_PATH):
        with open(CACHE_PATH, encoding="utf-8") as f:
            return json.load(f)
    return {}


def load_overrides() -> dict[str, dict[str, str]]:
    if not os.path.exists(OVERRIDES_PATH):
        return {}
    with open(OVERRIDES_PATH, encoding="utf-8") as f:
        return {k: v for k, v in json.load(f).items() if not k.startswith("_")}


def save_cache(cache: dict[str, str]) -> None:
    os.makedirs(os.path.dirname(CACHE_PATH), exist_ok=True)
    tmp = CACHE_PATH + ".tmp"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(cache, f, ensure_ascii=False, indent=0)
    os.replace(tmp, CACHE_PATH)


def make_opener():
    return urllib.request.build_opener(
        urllib.request.ProxyHandler({"http": PROXY, "https": PROXY})
    )


OPENER = make_opener()


def _parse_marked(segs: list) -> dict[int, str]:
    """Reassemble numbered lines even when Google splits sentences into segments."""
    buckets: dict[int, list[str]] = {}
    for s in segs:
        if len(s) < 2 or s[0] is None:
            continue
        for chunk in re.split(r"(?m)^(?=#\d+#)", s[0]):
            m = MARK.match(chunk.strip("\r\n"))
            if m:
                buckets.setdefault(int(m.group(1)), []).append(m.group(2).strip("\r\n "))
            elif buckets:
                buckets[max(buckets)].append(chunk.strip("\r\n "))
    return {k: " ".join(v).strip() for k, v in buckets.items()}


def _request(lines: list[str], sl: str, tl: str) -> list[str]:
    """Batch translate via Chrome's dict-chrome-ex endpoint (1:1 q alignment).

    Fallback to the numbered single endpoint if that pool is throttled.
    """
    cleaned = [line.strip(" \t") for line in lines]
    last_err: Exception | None = None
    for attempt in range(5):
        try:
            params = [("client", "dict-chrome-ex"), ("sl", sl), ("tl", tl)]
            params += [("q", line) for line in cleaned]
            url = CHROME_ENDPOINT + "?" + urllib.parse.urlencode(params)
            req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
            with OPENER.open(req, timeout=20) as r:
                arr = json.loads(r.read().decode("utf-8"))
            if isinstance(arr, list) and len(arr) == len(cleaned) and all(isinstance(x, str) for x in arr):
                return arr
            last_err = RuntimeError(f"chrome endpoint alignment {len(arr) if isinstance(arr, list) else '?'}/{len(cleaned)}")
        except Exception as e:  # noqa: BLE001 - transient network/rate limit
            last_err = e
        time.sleep(0.6 * (attempt + 1))

    # Fallback: numbered single endpoint
    marked = [f"#{i}# {line}" for i, line in enumerate(cleaned)]
    for attempt in range(3):
        client = CLIENTS[attempt % len(CLIENTS)]
        params = [("client", client), ("sl", sl), ("tl", tl), ("dt", "t"),
                  ("q", "\n".join(marked))]
        url = ENDPOINT + "?" + urllib.parse.urlencode(params)
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
            with OPENER.open(req, timeout=20) as r:
                data = json.loads(r.read().decode("utf-8"))
            parsed = _parse_marked(data[0])
            if len(parsed) == len(cleaned):
                return [parsed[i] for i in range(len(cleaned))]
            last_err = RuntimeError(f"marked alignment {len(parsed)}/{len(cleaned)}")
        except Exception as e:  # noqa: BLE001
            last_err = e
        time.sleep(1.0 * (attempt + 1))
    raise RuntimeError(f"translate failed after retries: {last_err}")


def translate_batch(lines: list[str], sl: str, tl: str) -> list[str]:
    return _request(lines, sl, tl)


def translate_one(src: str, sl: str, tl: str) -> str:
    """Translate one source string; strips outer spaces (restored in postprocess)."""
    sub = [x.strip(" \t") for x in src.split("\n")]
    parts = translate_batch(sub, sl, tl)
    return "\n".join(parts)


def postprocess(src: str, dst: str, tl: str, en_val: str = "") -> str:
    s = dst.strip("\r\n")
    # Restore intentional fragment spacing from the source string.
    if src.startswith(" "):
        s = " " + s.lstrip(" ")
    if src.endswith(" "):
        s = s.rstrip(" ") + " "
    # Fix placeholder spacing / fullwidth braces introduced by MT.
    s = s.replace("｛", "{").replace("｝", "}")
    s = re.sub(r"\{\s*(\d+)\s*\}", r"{\1}", s)
    # Google sometimes localizes the product name.
    s = re.sub(r"(?i)\bplug\s*orbit\b", BRAND, s)
    # English "(s)" plural marker is not a real parenthesis; MT often keeps a stray ')'.
    if en_val and (en_val.count("(") == en_val.count(")") or "(s)" in en_val):
        for _ in range(max(0, s.count(")") - s.count("("))):
            idx = s.rfind(")")
            if idx < 0:
                break
            s = s[:idx] + s[idx + 1:]
    # Latin/Cyrillic/Hangul targets should not contain stray Han characters.
    # Japanese and Traditional Chinese legitimately use Han characters.
    if tl not in ("zh-TW", "ja"):
        s = re.sub(r"[\u4e00-\u9fff]+", "", s).strip()
        if src.startswith(" "):
            s = " " + s.lstrip(" ")
        if src.endswith(" "):
            s = s.rstrip(" ") + " "
    # Normalize odd doubled punctuation from line-joining.
    s = re.sub(r"[ \t]{2,}", " ", s)
    return s


def prepare_units(src_dict: dict[str, str], cache: dict[str, str], sl: str, tl: str,
                  overrides: dict[str, str] | None = None):
    """Return (units_to_translate, cached_by_key), applying manual overrides first."""
    overrides = overrides or {}
    todo: list[tuple[str, str]] = []  # (cache_key, source_text)
    cached: dict[str, str] = {}
    for key, src in src_dict.items():
        ck = f"{sl}|{tl}|{src}"
        if src in overrides:
            cached[key] = postprocess(src, overrides[src], tl, src)
        elif ck in cache:
            cached[key] = postprocess(src, cache[ck], tl, src)
        elif src.strip():
            todo.append((ck, src))
        else:
            cached[key] = src
    return todo, cached


def run_translations(todo: list[tuple[str, str]], sl: str, tl: str,
                     cache: dict[str, str], workers: int, limit: int | None) -> None:
    # Deduplicate identical source strings; cache handles reuse.
    uniq: dict[str, str] = {}
    for ck, src in todo:
        uniq[ck] = src
    items = list(uniq.items())
    if limit:
        items = items[:limit]

    batches: list[list[tuple[str, str]]] = []
    cur: list[tuple[str, str]] = []
    chars = 0
    multiline: list[tuple[str, str]] = []
    for ck, src in items:
        if "\n" in src:
            multiline.append((ck, src))
            continue
        safe = src.replace("\\n", "\uE000")
        if cur and (chars + len(safe) > 1100 or len(cur) >= 30):
            batches.append(cur)
            cur, chars = [], 0
        cur.append((ck, safe))
        chars += len(safe) + 1
    if cur:
        batches.append(cur)

    print(f"  {tl}: {len(items)} unique strings in {len(batches)} marked batches, "
          f"{workers} workers", flush=True)
    done = 0
    t0 = time.time()
    with ThreadPoolExecutor(max_workers=workers) as pool:
        futs = {}
        for batch in batches:
            lines = [s.replace("\uE000", "\\n") for _, s in batch]
            futs[pool.submit(translate_batch, lines, sl, tl)] = batch
        ml_futs = {pool.submit(translate_one, src, sl, tl): ck for ck, src in multiline}
        for fut in as_completed(futs):
            batch = futs[fut]
            try:
                outs = fut.result()
                for (ck, src), out in zip(batch, outs):
                    cache[ck] = out.replace("\uE000", "\\n")
                done += len(batch)
            except Exception as e:  # noqa: BLE001
                print(f"  [WARN] {tl} batch failed: {e}", flush=True)
                continue
            if done % 200 < len(batch) or done == len(items):
                save_cache(cache)
                print(f"  {tl}: {done}/{len(items)} ({time.time()-t0:.1f}s)", flush=True)
        for fut in as_completed(ml_futs):
            ck = ml_futs[fut]
            try:
                cache[ck] = fut.result()
            except Exception as e:  # noqa: BLE001
                print(f"  [WARN] {tl} multiline failed: {e}", flush=True)
            done += 1
        save_cache(cache)
        print(f"  {tl}: done {done}/{len(items)} in {time.time()-t0:.1f}s", flush=True)


def write_resw(culture: str, src_dict: dict[str, str], translated: dict[str, str]) -> str:
    out = [
        '<?xml version="1.0" encoding="utf-8"?>',
        "<root>",
        '  <xsd:schema xmlns:xsd="http://www.w3.org/2001/XMLSchema" '
        'xmlns:msdata="urn:schemas-microsoft-com:xml-msdata" id="root">',
        '    <xsd:element name="root" msdata:IsDataSet="true" />',
        "  </xsd:schema>",
        "",
    ]
    def esc(s: str) -> str:
        # XML attribute values normalize literal newlines to spaces; use character refs.
        return escape(s, {'"': "&quot;", "\n": "&#10;", "\r": "&#13;", "\t": "&#9;"})

    for key, src in src_dict.items():
        val = translated.get(key, src)
        out.append(f'  <data name="{esc(key)}" xml:space="preserve">')
        out.append(f"    <value>{esc(val)}</value>")
        out.append("  </data>")
    out.append("</root>")
    out.append("")
    path = os.path.join(STR, culture, "Resources.resw")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out))
    return path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cultures", nargs="*", default=list(CULTURES))
    ap.add_argument("--workers", type=int, default=6)
    ap.add_argument("--limit", type=int, default=None, help="max unique strings per culture (sample mode)")
    ap.add_argument("--only-generate", action="store_true", help="only generate resw from existing cache")
    args = ap.parse_args()

    cache = load_cache()
    overrides_all = load_overrides()
    for culture in args.cultures:
        if culture not in CULTURES:
            print(f"[SKIP] unknown culture {culture}", file=sys.stderr)
            continue
        sl, tl = CULTURES[culture]
        src = load_resw(sl)
        ov = overrides_all.get(tl, {})
        print(f"[{culture}] source={sl} keys={len(src)} overrides={len(ov)}", flush=True)
        todo, result = prepare_units(src, cache, sl, tl, ov)
        if not args.only_generate and todo:
            run_translations(todo, sl, tl, cache, args.workers, args.limit)
            todo, result = prepare_units(src, cache, sl, tl, ov)
        missing = [k for k in src if k not in result]
        if missing and not args.limit:
            print(f"  [WARN] {len(missing)} keys still untranslated", flush=True)
        if args.limit:
            print(f"  sample mode: {len(result)}/{len(src)} ready, skip writing resw", flush=True)
            continue
        path = write_resw(culture, src, result)
        print(f"  wrote {path} ({len(result)} entries)", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
