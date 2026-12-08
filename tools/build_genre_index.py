#!/usr/bin/env python3
"""Генератор индекса жанров и языков PS4-каталога love-games1.net -> app/assets/genres.tsv."""

from __future__ import annotations

import argparse
import concurrent.futures
import html
import http.client
import json
import os
import re
import ssl
import sys
import threading
import time
import urllib.parse
from collections import Counter
from pathlib import Path

HOST = "love-games1.net"
SECTION_PATH = "/load/igry_dlja_konsolej/igry_dlja_playstation_4/42"
USER_AGENT = "Mozilla/5.0 (compatible; PandaPS4Hub-Indexer/2.0)"

GENRE_RUS = 1 << 0
GENRE_ACTION = 1 << 1
GENRE_ADVENTURE = 1 << 2
GENRE_RPG = 1 << 3
GENRE_SHOOTER = 1 << 4
GENRE_RACING = 1 << 5
GENRE_HORROR = 1 << 6
GENRE_FIGHTING = 1 << 7
GENRE_PLATFORM = 1 << 8
GENRE_STRATEGY = 1 << 9
GENRE_SPORTSIM = 1 << 10
GENRE_ARCADE = 1 << 11

GENRE_NAMES = [
    (GENRE_RUS, "На русском"),
    (GENRE_ACTION, "Экшен"),
    (GENRE_ADVENTURE, "Приключения"),
    (GENRE_RPG, "RPG"),
    (GENRE_SHOOTER, "Шутеры"),
    (GENRE_RACING, "Гонки"),
    (GENRE_HORROR, "Хоррор"),
    (GENRE_FIGHTING, "Файтинги"),
    (GENRE_PLATFORM, "Платформеры"),
    (GENRE_STRATEGY, "Стратегии"),
    (GENRE_SPORTSIM, "Спорт и сим."),
    (GENRE_ARCADE, "Аркады и инди"),
]

_tls_ctx = ssl.create_default_context()
_thread_local = threading.local()

ENTRY_RE = re.compile(
    r'<div id="entryID(\d+)">\s*<div id="news">(.*?)</div>\s*</div>(?=<div id="entryID|</div>\s*(?:<div|<span|$))',
    re.S,
)
TITL_RE = re.compile(
    r'<div class="titl">\s*<a\s+href="([^"]+)"[^>]*>(.*?)</div>',
    re.S | re.I,
)
SIZE_RE = re.compile(r'<div id="status_b">.*?Размер:\s*([^<\r\n]+)', re.S | re.I)
IMG_RE = re.compile(r'<div id="imag">.*?<img[^>]+src="([^"]+)"', re.S | re.I)
PAGES_RE = re.compile(r'<span class="pagesBlockuz1">(.*?)</div>', re.S | re.I)
CUSA_RE = re.compile(r'CUSA\d{5}')
TAG_RE = re.compile(r'<[^>]+>')

GENRE_FIELD_RE = re.compile(
    r'<b>\s*Жанр(?:\(ы\))?\s*:?\s*</b>\s*:?\s*([^<\r\n]+)',
    re.I,
)
LANG_FIELD_RE = re.compile(
    r'<b>\s*Язык(?:\s+(?:интерфейса|озвучки|текста))?\s*:?\s*</b>\s*:?\s*([^<\r\n]+)',
    re.I,
)

GENRE_RULES = [
    (GENRE_ACTION, re.compile(r'\baction\b|экш[еэ]н|боевик|hack\s*and\s*slash|slasher|слэшер|brawler|stealth|стелс', re.I)),
    (GENRE_ADVENTURE, re.compile(r'\badventure\b|приключен|\bquest\b|квест|point[-\s]*and[-\s]*click|interactive\s+drama|интерактив', re.I)),
    (GENRE_RPG, re.compile(r'\brpg\b|\bjrpg\b|рпг|role[-\s]*playing|ролев', re.I)),
    (GENRE_SHOOTER, re.compile(r'\bshooter\b|\bfps\b|\btps\b|shoot[-\'\u2019]*em[-\s]*up|шутер', re.I)),
    (GENRE_RACING, re.compile(r'\bracing\b|\brally\b|гон[очк]|автосим|motorsport|driveclub', re.I)),
    (GENRE_HORROR, re.compile(r'\bhorror\b|хоррор|ужас', re.I)),
    (GENRE_FIGHTING, re.compile(r'\bfighting\b|файтинг|драки|beat\s*[\'\u2019]?em\s*up', re.I)),
    (GENRE_PLATFORM, re.compile(r'\bplatform(?:er)?\b|платформер|metroidvania|метроидван', re.I)),
    (GENRE_STRATEGY, re.compile(r'\bstrateg(?:y|ies)\b|\brts\b|\btbs\b|\btactical\b|\btactics\b|turn[-\s]*based|management|стратег|такти[кч]|tower\s*defense', re.I)),
    (GENRE_SPORTSIM, re.compile(r'\bsports?\b|\bsim(?:ulator|ulation)?\b|спорт|симулятор|football|soccer|basketball|hockey|tennis|golf|boxing|baseball|wrestling|\bufc\b|\bwwe\b|\bfifa\b|\bpes\b|\bnba\b|\bnhl\b|\bmadden\b', re.I)),
    (GENRE_ARCADE, re.compile(r'\barcade\b|\bindie\b|\bpuzzle\b|\bcasual\b|\brhythm\b|\bmusic\b|\blogic\b|\bcard\b|\bboard\b|\bpinball\b|\broguelike\b|\broguelite\b|\bsandbox\b|visual\s*novel|аркад|инди|головолом|казуал|ритм|музыкал|логич|настольн|песочниц|визуальн', re.I)),
]


def clean_text(raw: str) -> str:
    txt = html.unescape(TAG_RE.sub("", raw))
    return re.sub(r"[\t\r\n]+", " ", txt).strip()


def fetch(path: str, retries: int = 4) -> str:
    if path.startswith("http"):
        parsed = urllib.parse.urlparse(path)
        host = parsed.netloc
        req_path = parsed.path + (("?" + parsed.query) if parsed.query else "")
    else:
        host = HOST
        req_path = path if path.startswith("/") else "/" + path

    last_err: Exception | None = None
    redirects = 0
    for attempt in range(retries):
        conn: http.client.HTTPSConnection | None = getattr(_thread_local, "conn", None)
        if conn is None or getattr(_thread_local, "host", None) != host:
            if conn is not None:
                try:
                    conn.close()
                except Exception:
                    pass
            conn = http.client.HTTPSConnection(host, timeout=20, context=_tls_ctx)
            _thread_local.conn = conn
            _thread_local.host = host
        try:
            conn.request("GET", req_path, headers={"User-Agent": USER_AGENT, "Connection": "keep-alive"})
            resp = conn.getresponse()
            body = resp.read()
            if resp.status == 200:
                return body.decode("utf-8", errors="replace")
            if resp.status in (301, 302, 307, 308) and redirects < 3:
                loc = resp.getheader("Location")
                if loc:
                    redirects += 1
                    parsed = urllib.parse.urlparse(urllib.parse.urljoin(f"https://{host}{req_path}", loc))
                    host = parsed.netloc or host
                    req_path = parsed.path + (("?" + parsed.query) if parsed.query else "")
                    continue
            if resp.status in (429, 500, 502, 503, 504):
                time.sleep(1.0 + attempt * 1.5)
                continue
            raise RuntimeError(f"HTTP {resp.status} for {req_path}")
        except Exception as exc:
            last_err = exc
            try:
                conn.close()
            except Exception:
                pass
            _thread_local.conn = None
            time.sleep(0.7 + attempt * 1.2)
    raise RuntimeError(f"Failed to fetch {req_path}: {last_err}")


def parse_total_pages(html_text: str) -> int:
    m = PAGES_RE.search(html_text)
    if not m:
        return 1
    nums = [int(x) for x in re.findall(r'>\s*(\d{1,5})\s*<', m.group(1))]
    return max(nums) if nums else 1


def parse_list_page(html_text: str) -> list[dict]:
    items: list[dict] = []
    # Split reliably by entryID divs instead of fragile lookahead regex.
    parts = re.split(r'<div id="entryID(\d+)">', html_text)
    for i in range(1, len(parts) - 1, 2):
        entry_id = int(parts[i])
        block = parts[i + 1]
        tm = TITL_RE.search(block)
        if not tm:
            continue
        slug = tm.group(1).strip()
        if "gde_eshhe_zagruzit" in slug:
            continue
        if "igry_dlja_playstation_4/" not in slug:
            continue
        if slug.startswith("https://") or slug.startswith("http://"):
            slug = urllib.parse.urlparse(slug).path
        title = clean_text(tm.group(2))
        if not slug or not title:
            continue

        sm = SIZE_RE.search(block)
        size_text = clean_text(sm.group(1)) if sm else ""
        im = IMG_RE.search(block)
        cover_rel = im.group(1).strip() if im else ""
        cm = CUSA_RE.search(title)
        cusa = cm.group(0) if cm else ""

        items.append(
            {
                "id": entry_id,
                "slug": slug,
                "title": title,
                "size_text": size_text,
                "cover_rel": cover_rel,
                "cusa": cusa,
            }
        )
    return items


def classify_detail(detail_html: str, title: str) -> tuple[int, list[str]]:
    mask = 0
    genres_raw: list[str] = []
    for gm in GENRE_FIELD_RE.finditer(detail_html):
        val = clean_text(gm.group(1))
        for tok in re.split(r'[,/;]+', val):
            t = tok.strip()
            if t:
                genres_raw.append(t)
        for bit, pat in GENRE_RULES:
            if pat.search(val):
                mask |= bit

    has_rus = False
    for lm in LANG_FIELD_RE.finditer(detail_html):
        lval = clean_text(lm.group(1))
        if re.search(r'рус|russian|\brus\b', lval, re.I):
            has_rus = True
            break
    if not has_rus and re.search(r'[\[(]\s*rus\s*[\])]|русск', title, re.I):
        has_rus = True
    if has_rus:
        mask |= GENRE_RUS

    return mask, genres_raw


def load_cache(cache_path: Path, tsv_path: Path) -> dict[str, dict]:
    cache: dict[str, dict] = {}
    if tsv_path.exists():
        for line in tsv_path.read_text(encoding="utf-8", errors="replace").splitlines():
            if not line or line.startswith("#"):
                continue
            cols = line.split("\t")
            if len(cols) == 7:
                cache[cols[5]] = {
                    "mask": int(cols[0], 16),
                    "raw_genres": [],
                }
    if cache_path.exists():
        try:
            data = json.loads(cache_path.read_text(encoding="utf-8"))
            if isinstance(data, dict):
                cache.update(data)
        except Exception:
            pass
    return cache


def save_cache(cache_path: Path, cache: dict[str, dict]) -> None:
    tmp = cache_path.with_suffix(".tmp")
    tmp.write_text(json.dumps(cache, ensure_ascii=False), encoding="utf-8")
    tmp.replace(cache_path)


def main() -> int:
    parser = argparse.ArgumentParser(description="Build bundled PS4 genre index app/assets/genres.tsv")
    parser.add_argument("--out", default="app/assets/genres.tsv")
    parser.add_argument("--cache", default="/tmp/lg_genre_cache.json")
    parser.add_argument("--workers", type=int, default=8)
    parser.add_argument("--max-pages", type=int, default=0, help="Limit pages for quick test (0 = all)")
    parser.add_argument("--refresh-details", action="store_true", help="Ignore cached details")
    args = parser.parse_args()

    out_path = Path(args.out)
    cache_path = Path(args.cache)

    print(f"[1/3] Загружаю первую страницу каталога {SECTION_PATH}-1 ...", flush=True)
    p1_html = fetch(f"{SECTION_PATH}-1")
    total_pages = parse_total_pages(p1_html)
    if args.max_pages > 0:
        total_pages = min(total_pages, args.max_pages)
    print(f"Всего страниц к обходу: {total_pages}", flush=True)

    page_items: dict[int, list[dict]] = {1: parse_list_page(p1_html)}

    def fetch_page(p: int) -> tuple[int, list[dict]]:
        return p, parse_list_page(fetch(f"{SECTION_PATH}-{p}"))

    with concurrent.futures.ThreadPoolExecutor(max_workers=min(args.workers, 6)) as pool:
        futs = [pool.submit(fetch_page, p) for p in range(2, total_pages + 1)]
        done = 1
        for fut in concurrent.futures.as_completed(futs):
            p, its = fut.result()
            page_items[p] = its
            done += 1
            if done % 25 == 0 or done == total_pages:
                print(f"  страниц списка: {done}/{total_pages}", flush=True)

    ordered: list[dict] = []
    seen_slugs: set[str] = set()
    for p in range(1, total_pages + 1):
        for it in page_items.get(p, []):
            if it["slug"] not in seen_slugs:
                seen_slugs.add(it["slug"])
                ordered.append(it)

    print(f"[2/3] Найдено уникальных игр PS4: {len(ordered)}", flush=True)

    cache = {} if args.refresh_details else load_cache(cache_path, out_path)
    todo = [it for it in ordered if it["slug"] not in cache]
    print(f"  в кэше: {len(ordered) - len(todo)}, нужно догрузить страниц игр: {len(todo)}", flush=True)

    if todo:
        lock = threading.Lock()
        done_cnt = 0
        fail_cnt = 0

        def fetch_detail(it: dict) -> None:
            nonlocal done_cnt, fail_cnt
            slug = it["slug"]
            try:
                d_html = fetch(slug, retries=3)
                mask, raw_genres = classify_detail(d_html, it["title"])
                with lock:
                    cache[slug] = {"mask": mask, "raw_genres": raw_genres}
            except Exception as exc:
                with lock:
                    fail_cnt += 1
                    print(f"  ! ошибка для {slug}: {exc}", file=sys.stderr, flush=True)
            finally:
                with lock:
                    done_cnt += 1
                    if done_cnt % 100 == 0 or done_cnt == len(todo):
                        print(f"  деталей: {done_cnt}/{len(todo)} (ошибок: {fail_cnt})", flush=True)
                        save_cache(cache_path, cache)

        with concurrent.futures.ThreadPoolExecutor(max_workers=args.workers) as pool:
            futs = [pool.submit(fetch_detail, it) for it in todo]
            for fut in concurrent.futures.as_completed(futs):
                fut.result()
        save_cache(cache_path, cache)

    print(f"[3/3] Записываю {out_path} ...", flush=True)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    lines = ["# mask_hex\tid\tcusa\tsize\tcover_rel\tslug\ttitle"]
    genre_counts = Counter()
    unmapped_tokens = Counter()

    for it in ordered:
        entry = cache.get(it["slug"], {"mask": 0, "raw_genres": []})
        mask = int(entry.get("mask", 0))
        for raw_g in entry.get("raw_genres", []):
            if not any(pat.search(raw_g) for _, pat in GENRE_RULES):
                unmapped_tokens[raw_g] += 1
        for bit, name in GENRE_NAMES:
            if mask & bit:
                genre_counts[name] += 1

        line = "\t".join(
            [
                f"{mask:x}",
                str(it["id"]),
                it["cusa"],
                it["size_text"],
                it["cover_rel"],
                it["slug"],
                it["title"],
            ]
        )
        lines.append(line)

    out_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"Готово: {len(ordered)} игр -> {out_path} ({out_path.stat().st_size} байт)", flush=True)
    print("Статистика по категориям:")
    for _, name in GENRE_NAMES:
        print(f"  {name:16s}: {genre_counts[name]}")
    if unmapped_tokens:
        print("Нераспознанные токены жанров (топ-15):")
        for tok, cnt in unmapped_tokens.most_common(15):
            print(f"  {tok}: {cnt}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
