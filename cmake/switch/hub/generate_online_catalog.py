#!/usr/bin/env python3
"""Generate Switch catalog & online index from ElfHub's GameCatalog.kt & OnlineInstaller.kt."""
import json
import re
import sys
from pathlib import Path


def normalize_alias(name: str) -> str:
    lowered = name.translate(str.maketrans(
        "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "abcdefghijklmnopqrstuvwxyz"))
    return re.sub(r"[^a-z0-9\x80-\U0010ffff]", "", lowered)


def parse_default_online_sizes(installer_text: str) -> dict:
    m = re.search(r"val DEFAULT_ONLINE_GAMES:\s*Map<String,\s*Long>\s*=\s*mapOf\((.*?)\n    \)",
                  installer_text, re.S)
    sizes = {}
    if m:
        for slug, raw_sz in re.findall(r'"([a-z0-9_-]+)"\s+to\s+([0-9_]+)L', m.group(1)):
            sizes[slug] = int(raw_sz.replace("_", ""))
    return sizes


def parse_catalog(catalog_text: str) -> list:
    block = catalog_text.split("val entries: List<ElfCatalogEntry> = listOf(", 1)[1]
    block = block.split("\n    )", 1)[0]
    entries = []
    for body in re.findall(r"ElfCatalogEntry\((.*?)\n        \)", block, re.S):
        id_m = re.search(r'\bid\s*=\s*"([^"]+)"', body)
        zh_m = re.search(r'\btitleZh\s*=\s*"([^"]*)"', body)
        ja_m = re.search(r'\btitleJa\s*=\s*"([^"]*)"', body)
        en_m = re.search(r'\btitleEn\s*=\s*"([^"]*)"', body)
        yr_m = re.search(r'\byear\s*=\s*(\d+)', body)
        eng_m = re.search(r'\bengine\s*=\s*ElfEngine\.(\w+)', body)
        ai5_m = re.search(r'\bai5GameId\s*=\s*"([^"]*)"', body)
        w_m = re.search(r'\bwidth\s*=\s*(\d+)', body)
        h_m = re.search(r'\bheight\s*=\s*(\d+)', body)
        if not id_m or not eng_m:
            continue
        kw_block = re.search(r"matchKeywords\s*=\s*listOf\((.*?)\)", body, re.S)
        keywords = re.findall(r'"([^"]+)"', kw_block.group(1)) if kw_block else []
        title_zh = zh_m.group(1) if zh_m else id_m.group(1)
        title_ja = ja_m.group(1) if ja_m else title_zh
        title_en = en_m.group(1) if (en_m and en_m.group(1)) else ""
        if not title_en:
            # Derive clean fallback English title from id
            title_en = id_m.group(1).replace("_", " ").title()
        entries.append({
            "id": id_m.group(1),
            "engine": eng_m.group(1),
            "year": int(yr_m.group(1)) if yr_m else 0,
            "ai5_game_id": ai5_m.group(1) if ai5_m else "",
            "width": int(w_m.group(1)) if w_m else 800,
            "height": int(h_m.group(1)) if h_m else 600,
            "title_zh": title_zh,
            "title_ja": title_ja,
            "title_en": title_en,
            "keywords": keywords,
        })
    return entries


def generate(root: Path) -> str:
    kotlin = root / "project/app/src/main/java/io/github/elfhub"
    catalog_text = (kotlin / "GameCatalog.kt").read_text(encoding="utf-8")
    installer_text = (kotlin / "OnlineInstaller.kt").read_text(encoding="utf-8")

    entries = parse_catalog(catalog_text)
    online_sizes = parse_default_online_sizes(installer_text)
    assert len(entries) == 44, f"Expected 44 Elf catalog entries, got {len(entries)}"
    assert len({e["id"] for e in entries}) == len(entries), "Duplicate catalog IDs"

    q = lambda s: json.dumps(s, ensure_ascii=False)

    catalog_rows = []
    online_rows = []
    alias_candidates = {}

    for e in entries:
        eng_enum = "HUB_AI6WIN" if e["engine"] == "AI6WIN" else "HUB_AI5WIN"
        size_bytes = online_sizes.get(e["id"], 0)
        has_online = 1 if size_bytes > 0 else 0
        catalog_rows.append(
            f'    {{{q(e["id"])}, {eng_enum}, {e["year"]}, {q(e["ai5_game_id"])}, '
            f'{e["width"]}, {e["height"]}, {q(e["title_zh"])}, {q(e["title_ja"])}, '
            f'{q(e["title_en"])}, {has_online}, UINT64_C({size_bytes})}},'
        )
        if has_online:
            online_rows.append(
                f'    {{{q(e["id"])}, {eng_enum}, {e["year"]}, '
                f'{q(e["title_zh"])}, {q(e["title_ja"])}, {q(e["title_en"])}, '
                f'UINT64_C({size_bytes})}},'
            )

        names = {e["id"], e["title_zh"], e["title_ja"], e["title_en"]}
        if e["ai5_game_id"]:
            names.add(e["ai5_game_id"])
        names.update(e["keywords"])
        for name in names:
            norm = normalize_alias(name)
            if len(norm) >= 2:
                alias_candidates.setdefault(norm, set()).add(e["id"])

    resolved_aliases = {k: next(iter(v)) for k, v in alias_candidates.items() if len(v) == 1}
    for e in entries:
        resolved_aliases[normalize_alias(e["id"])] = e["id"]
    unique_aliases = sorted(resolved_aliases.items(), key=lambda kv: kv[0].encode("utf-8"))
    alias_rows = [f"    {{{q(k)}, {q(slug)}}}," for k, slug in unique_aliases]

    return (
        "/* Auto-generated from GameCatalog.kt & OnlineInstaller.kt by generate_online_catalog.py */\n"
        "#ifndef ELFHUB_ONLINE_ALIASES_ONLY\n"
        "#ifndef ELFHUB_CATALOG_ONLY\n"
        "static const OnlineGame online_games[] = {\n"
        + "\n".join(online_rows)
        + "\n};\n"
        "#endif\n"
        "#endif\n"
        "#ifdef ELFHUB_CATALOG_TABLE\n"
        "static const ElfCatalogItem elf_catalog_items[] = {\n"
        + "\n".join(catalog_rows)
        + "\n};\n"
        "#endif\n"
        "#ifdef ELFHUB_ONLINE_ALIASES\n"
        "typedef struct { const char *alias; const char *slug; } OnlineSlugAlias;\n"
        "static const OnlineSlugAlias online_slug_aliases[] = {\n"
        + "\n".join(alias_rows)
        + "\n};\n"
        "#endif\n"
    )


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit("Usage: generate_online_catalog.py <repo_root> <output_inc>")
    out_path = Path(sys.argv[2])
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(generate(Path(sys.argv[1])), encoding="utf-8")
