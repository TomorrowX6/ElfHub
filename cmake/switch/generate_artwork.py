#!/usr/bin/env python3
"""Package ElfHub's 44 bundled game covers and NRO icon for Nintendo Switch."""
import json
import re
import sys
from pathlib import Path

from PIL import Image


def normalize_key(name: str) -> str:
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


def parse_catalog_entries(android: Path):
    catalog_path = android / "java/io/github/elfhub/GameCatalog.kt"
    catalog = catalog_path.read_text(encoding="utf-8")
    list_anchor = catalog.find("val entries: List<ElfCatalogEntry> = listOf(")
    if list_anchor < 0:
        raise ValueError("Could not locate GameCatalog.entries in GameCatalog.kt")
    open_idx = catalog.find("(", list_anchor)
    list_body, _ = _extract_balanced_parens(catalog, open_idx)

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
        if "id" not in fields:
            continue
        game_id = _parse_kotlin_string(fields["id"])
        ai5_raw = fields.get("ai5GameId", "null").strip()
        ai5_game_id = "" if ai5_raw == "null" else _parse_kotlin_string(ai5_raw)
        cov_raw = fields.get("coverResName", "").strip()
        cover_res = _parse_kotlin_string(cov_raw) if cov_raw else f"cover_{game_id}"
        entries.append({
            "id": game_id,
            "titleZh": _parse_kotlin_string(fields["titleZh"]) if "titleZh" in fields else "",
            "titleJa": _parse_kotlin_string(fields["titleJa"]) if "titleJa" in fields else "",
            "titleEn": _parse_kotlin_string(fields["titleEn"]) if "titleEn" in fields else "",
            "coverResName": cover_res,
            "ai5GameId": ai5_game_id,
            "keywords": _parse_kotlin_string_list(fields.get("matchKeywords", "emptyList()")),
        })
    return entries


def artwork_index(android: Path, icons: dict):
    entries = parse_catalog_entries(android)
    aliases = {icon: {icon} for icon in icons}
    for entry in entries:
        cov = entry["coverResName"].removeprefix("cover_")
        if cov not in aliases:
            continue
        aliases[cov].add(entry["id"])
        if entry["ai5GameId"]:
            aliases[cov].add(entry["ai5GameId"])
        for title in (entry["titleZh"], entry["titleJa"], entry["titleEn"]):
            if title:
                aliases[cov].add(title)
        for kw in entry["keywords"]:
            if len(kw) >= 2:
                aliases[cov].add(kw)

    candidates = {}
    for icon, names in aliases.items():
        for name in names:
            key = normalize_key(name)
            if key:
                candidates.setdefault(key, set()).add(icon)

    # Keep unambiguous keys; ensure every canonical icon id maps directly to itself.
    resolved = {key: next(iter(values)) for key, values in candidates.items() if len(values) == 1}
    for icon in icons:
        resolved[normalize_key(icon)] = icon
    for key in resolved:
        key_bytes = len(key.encode("utf-8"))
        assert key_bytes < 256, f"Artwork alias exceeds 255 UTF-8 bytes ({key_bytes}): {key!r}"
    return resolved


def render(source: Path, destination: Path, size, padding: int):
    with Image.open(source) as image:
        image = image.convert("RGBA")
    lanczos = getattr(Image, "Resampling", Image).LANCZOS
    if padding > 0:
        image.thumbnail((size[0] - padding * 2, size[1] - padding * 2), lanczos)
        canvas = Image.new("RGB", size, (20, 24, 39))
        canvas.paste(image, ((size[0] - image.width) // 2, (size[1] - image.height) // 2), image)
    else:
        # Center-crop to fill target aspect ratio cleanly without dark bars.
        src_w, src_h = image.size
        dst_w, dst_h = size
        if src_w * dst_h > src_h * dst_w:
            crop_w = max(1, (src_h * dst_w + dst_h // 2) // dst_h)
            left = (src_w - crop_w) // 2
            cropped = image.crop((left, 0, left + crop_w, src_h))
        else:
            crop_h = max(1, (src_w * dst_h + dst_w // 2) // dst_w)
            top = (src_h - crop_h) // 2
            cropped = image.crop((0, top, src_w, top + crop_h))
        resized = cropped.resize(size, lanczos)
        canvas = Image.new("RGB", size, (25, 24, 33))
        canvas.paste(resized, (0, 0), resized)
    destination.parent.mkdir(parents=True, exist_ok=True)
    canvas.save(destination, format="JPEG", quality=86, optimize=True)


def find_app_icon(android: Path) -> Path:
    repo = android.parents[3]
    candidates = [
        repo / "docs/elfhub_icon_512.png",
        android / "res/mipmap-xxxhdpi/ic_launcher.png",
        android / "res/drawable/ic_launcher.png",
        android / "res/mipmap-xxhdpi/ic_launcher.png",
    ]
    for path in candidates:
        if path.is_file():
            return path
    raise FileNotFoundError("Could not find ElfHub launcher icon PNG")


def generate(android: Path, output: Path, romfs: Path):
    drawable_dir = android / "res/drawable-nodpi"
    icons = {}
    for pattern in ("cover_*.webp", "cover_*.png", "cover_*.jpg"):
        for path in sorted(drawable_dir.glob(pattern)):
            key = path.stem.removeprefix("cover_")
            icons[key] = path
    assert len(icons) >= 44, f"Expected >= 44 cover artworks, found {len(icons)}"
    assert all(re.fullmatch(r"[a-z0-9_]+", key) for key in icons)

    aliases = artwork_index(android, icons)
    artwork_dir = romfs / "artwork"
    artwork_dir.mkdir(parents=True, exist_ok=True)
    for key, source in sorted(icons.items()):
        render(source, artwork_dir / f"{key}.jpg", (200, 156), 0)

    output.mkdir(parents=True, exist_ok=True)
    sorted_aliases = sorted(aliases.items(), key=lambda kv: kv[0].encode("utf-8"))
    (output / "artwork_index.inc").write_text(
        "".join(f'    {{{json.dumps(key, ensure_ascii=False)}, "{icon}"}},\n'
                for key, icon in sorted_aliases),
        encoding="utf-8",
    )

    icon_src = find_app_icon(android)
    render(icon_src, output / "elfhub-icon.jpg", (256, 256), 0)


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("Usage: generate_artwork.py <android_main_dir> <output_dir> <romfs_dir>")
    generate(*map(Path, sys.argv[1:4]))
