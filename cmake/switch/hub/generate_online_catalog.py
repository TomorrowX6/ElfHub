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


def _extract_balanced_parens(text: str, open_idx: int):
    assert text[open_idx] == "("
    depth = 0
    in_str = False
    esc = False
    for idx in range(open_idx, len(text)):
        ch = text[idx]
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch == "(":
                depth += 1
            elif ch == ")":
                depth -= 1
                if depth == 0:
                    return text[open_idx + 1 : idx], idx + 1
    raise ValueError("Unbalanced parentheses in Kotlin source")


def _split_top_level_args(body: str):
    parts = []
    start = 0
    depth = 0
    in_str = False
    esc = False
    for idx, ch in enumerate(body):
        if in_str:
            if esc:
                esc = False
            elif ch == "\\":
                esc = True
            elif ch == '"':
                in_str = False
        else:
            if ch == '"':
                in_str = True
            elif ch in "([{":
                depth += 1
            elif ch in ")]}":
                depth -= 1
            elif ch == "," and depth == 0:
                piece = body[start:idx].strip()
                if piece:
                    parts.append(piece)
                start = idx + 1
    tail = body[start:].strip()
    if tail:
        parts.append(tail)
    return parts


def _parse_kotlin_string(expr: str) -> str:
    expr = expr.strip()
    if not (expr.startswith('"') and expr.endswith('"')):
        raise ValueError(f"Expected Kotlin string literal, got: {expr!r}")
    return json.loads(expr)


def _parse_kotlin_string_list(expr: str):
    expr = expr.strip()
    if expr == "emptyList()":
        return []
    m = re.match(r"^listOf\s*\((.*)\)$", expr, re.S)
    if not m:
        raise ValueError(f"Expected listOf(...) expression, got: {expr!r}")
    inner = m.group(1).strip()
    if not inner:
        return []
    return [_parse_kotlin_string(item) for item in _split_top_level_args(inner)]


def parse_default_online_sizes(installer_text: str) -> dict:
    anchor = installer_text.find("val DEFAULT_ONLINE_GAMES")
    if anchor < 0:
        return {}
    open_idx = installer_text.find("(", anchor)
    if open_idx < 0:
        return {}
    body, _ = _extract_balanced_parens(installer_text, open_idx)
    sizes = {}
    for slug, raw_sz in re.findall(r'"([a-z0-9_-]+)"\s+to\s+([0-9_]+)L?', body):
        sizes[slug] = int(raw_sz.replace("_", ""))
    return sizes


def parse_catalog(catalog_text: str) -> list:
    list_anchor = catalog_text.find("val entries: List<ElfCatalogEntry> = listOf(")
    if list_anchor < 0:
        raise ValueError("Could not locate GameCatalog.entries in GameCatalog.kt")
    open_idx = catalog_text.find("(", list_anchor)
    list_body, _ = _extract_balanced_parens(catalog_text, open_idx)

    entries = []
    pos = 0
    marker = "ElfCatalogEntry("
    while True:
        hit = list_body.find(marker, pos)
        if hit < 0:
            break
        block, pos = _extract_balanced_parens(list_body, hit + len(marker) - 1)
        fields = {}
        for arg in _split_top_level_args(block):
            eq = arg.find("=")
            if eq < 0:
                continue
            fields[arg[:eq].strip()] = arg[eq + 1 :].strip()
        if "id" not in fields or "engine" not in fields:
            continue
        game_id = _parse_kotlin_string(fields["id"])
        eng_raw = fields["engine"].strip()
        if eng_raw == "ElfEngine.AI6WIN":
            engine = "AI6WIN"
        elif eng_raw == "ElfEngine.AI5WIN":
            engine = "AI5WIN"
        else:
            raise ValueError(f"Unknown engine {eng_raw!r} for {game_id}")
        ai5_raw = fields.get("ai5GameId", "null").strip()
        ai5_game_id = "" if ai5_raw == "null" else _parse_kotlin_string(ai5_raw)
        title_zh = _parse_kotlin_string(fields["titleZh"]) if "titleZh" in fields else game_id
        title_ja = _parse_kotlin_string(fields["titleJa"]) if "titleJa" in fields else title_zh
        title_en = _parse_kotlin_string(fields["titleEn"]) if "titleEn" in fields else ""
        if not title_en:
            title_en = game_id.replace("_", " ").title()
        entries.append({
            "id": game_id,
            "engine": engine,
            "year": int(fields.get("year", "0")),
            "ai5_game_id": ai5_game_id,
            "width": int(fields.get("width", "800")),
            "height": int(fields.get("height", "600")),
            "title_zh": title_zh,
            "title_ja": title_ja,
            "title_en": title_en,
            "keywords": _parse_kotlin_string_list(fields.get("matchKeywords", "emptyList()")),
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
    for key in resolved_aliases:
        key_bytes = len(key.encode("utf-8"))
        assert key_bytes < 256, f"Catalog alias exceeds 255 UTF-8 bytes ({key_bytes}): {key!r}"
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
