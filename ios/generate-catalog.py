#!/usr/bin/env python3
"""Generate ElfHub iOS catalog, PNG cover art, AppIcon asset catalog, and OSS licenses."""

from __future__ import annotations

import argparse
import json
import re
import shutil
import subprocess
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

try:
    from PIL import Image
except ImportError:
    Image = None

LICENSES_METADATA = [
    {"displayName": "ElfHub", "fileName": "elfhub", "url": "https://github.com/TomorrowX6/ElfHub"},
    {"displayName": "ai5-sdl2", "fileName": "ai5-sdl2", "url": "https://github.com/nunuhara/ai5-sdl2"},
    {"displayName": "AliceHub UI", "fileName": "alicehub", "url": "https://github.com/TomorrowX6/AliceHub"},
    {"displayName": "SDL2", "fileName": "SDL", "url": "https://www.libsdl.org/"},
    {"displayName": "FreeType", "fileName": "freetype", "url": "https://freetype.org/"},
    {"displayName": "libogg", "fileName": "libogg", "url": "https://xiph.org/ogg/"},
    {"displayName": "libvorbis", "fileName": "libvorbis", "url": "https://xiph.org/vorbis/"},
    {"displayName": "libarchive", "fileName": "libarchive", "url": "https://www.libarchive.org/"},
    {"displayName": "XZ Utils (liblzma)", "fileName": "xz", "url": "https://tukaani.org/xz/"},
    {"displayName": "miniz & stb", "fileName": "miniz_stb", "url": "Public Domain / MIT"},
]

STRING_LITERAL_RE = re.compile(r'"((?:[^"\\]|\\.)*)"')


def _extract_balanced_parens(text: str, open_idx: int) -> tuple[str, int]:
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


def _split_top_level_args(body: str) -> list[str]:
    parts: list[str] = []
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


def _parse_kotlin_string_list(expr: str) -> list[str]:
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


def _parse_accent_hex(expr: str) -> str:
    m = re.search(r"0x([0-9a-fA-F]{6,8})", expr)
    if not m:
        return "#3F51B5"
    raw = m.group(1)
    if len(raw) == 8:
        raw = raw[2:]
    return f"#{raw.upper()}"


def parse_default_online_games(online_installer_src: str) -> dict[str, int]:
    anchor = online_installer_src.find("val DEFAULT_ONLINE_GAMES")
    if anchor < 0:
        return {}
    open_idx = online_installer_src.find("(", anchor)
    body, _ = _extract_balanced_parens(online_installer_src, open_idx)
    sizes: dict[str, int] = {}
    for m in re.finditer(r'"([a-z0-9_]+)"\s+to\s+([0-9_]+)L?', body):
        sizes[m.group(1)] = int(m.group(2).replace("_", ""))
    return sizes


def parse_catalog(catalog_src: str, default_online_sizes: dict[str, int]) -> list[dict]:
    list_anchor = catalog_src.find("val entries: List<ElfCatalogEntry> = listOf(")
    if list_anchor < 0:
        raise ValueError("Could not locate GameCatalog.entries in GameCatalog.kt")
    open_idx = catalog_src.find("(", list_anchor)
    list_body, _ = _extract_balanced_parens(catalog_src, open_idx)

    entries: list[dict] = []
    pos = 0
    marker = "ElfCatalogEntry("
    while True:
        hit = list_body.find(marker, pos)
        if hit < 0:
            break
        block, pos = _extract_balanced_parens(list_body, hit + len(marker) - 1)
        fields: dict[str, str] = {}
        for arg in _split_top_level_args(block):
            eq = arg.find("=")
            if eq < 0:
                continue
            key = arg[:eq].strip()
            val = arg[eq + 1 :].strip()
            fields[key] = val

        game_id = _parse_kotlin_string(fields["id"])
        engine_raw = fields["engine"].strip()
        if engine_raw == "ElfEngine.AI6WIN":
            engine = "ai6win"
        elif engine_raw == "ElfEngine.AI5WIN":
            engine = "ai5win"
        else:
            raise ValueError(f"Unknown engine {engine_raw!r} for {game_id}")

        ai5_raw = fields.get("ai5GameId", "null").strip()
        ai5_game_id = None if ai5_raw == "null" else _parse_kotlin_string(ai5_raw)

        supports_3d_raw = fields.get("supports3dMap", "").strip()
        if supports_3d_raw in ("true", "false"):
            supports_3d = supports_3d_raw == "true"
        else:
            supports_3d = game_id in ("biniku", "biniku_gaiden")

        title_zh = _parse_kotlin_string(fields["titleZh"])
        title_ja = _parse_kotlin_string(fields["titleJa"])
        title_en = _parse_kotlin_string(fields["titleEn"]) if "titleEn" in fields else ""

        entry = {
            "id": game_id,
            "galGamesId": int(fields.get("galGamesId", "0")),
            "titleZh": title_zh,
            "titleJa": title_ja,
            "titleEn": title_en,
            "year": int(fields["year"]),
            "engine": engine,
            "ai5GameId": ai5_game_id,
            "width": int(fields.get("width", "800")),
            "height": int(fields.get("height", "600")),
            "coverResName": _parse_kotlin_string(fields.get("coverResName", '""')),
            "coverFile": f"covers/{game_id}.png",
            "summaryZh": _parse_kotlin_string(fields.get("summaryZh", '""')),
            "tags": _parse_kotlin_string_list(fields.get("tags", "emptyList()")),
            "matchKeywords": _parse_kotlin_string_list(fields.get("matchKeywords", "emptyList()")),
            "accentHex": _parse_accent_hex(fields.get("accentColor", "0xFF3F51B5")),
            "supports3dMap": supports_3d,
            "defaultOnlineBytes": default_online_sizes.get(game_id),
        }
        entries.append(entry)

    if len(entries) != 44:
        raise ValueError(f"Expected 44 ElfHub catalog entries, parsed {len(entries)}")
    if len({e["id"] for e in entries}) != len(entries):
        raise ValueError("Duplicate game IDs detected in GameCatalog.kt")
    return entries


def convert_webp_to_png(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if Image is not None:
        with Image.open(src) as img:
            img.convert("RGBA").save(dst, format="PNG", optimize=True)
        return

    if shutil.which("sips"):
        subprocess.run(
            ["sips", "-s", "format", "png", str(src), "--out", str(dst)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        return

    if shutil.which("dwebp"):
        subprocess.run(
            ["dwebp", str(src), "-o", str(dst)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
        return

    if shutil.which("ffmpeg"):
        subprocess.run(
            ["ffmpeg", "-y", "-loglevel", "error", "-i", str(src), str(dst)],
            check=True,
        )
        return

    for tool in ("magick", "convert"):
        if shutil.which(tool):
            subprocess.run([tool, str(src), str(dst)], check=True)
            return

    raise RuntimeError(
        f"Cannot convert {src.name} to PNG: install Pillow, sips, dwebp, ffmpeg, or ImageMagick"
    )


def generate_app_icon(src_png: Path, appicon_dir: Path) -> None:
    xcassets = appicon_dir / "Assets.xcassets"
    iconset = xcassets / "AppIcon.appiconset"
    iconset.mkdir(parents=True, exist_ok=True)

    (xcassets / "Contents.json").write_text(
        json.dumps({"info": {"author": "xcode", "version": 1}}, indent=2) + "\n",
        encoding="utf-8",
    )

    out_png = iconset / "AppIcon.png"
    if Image is not None:
        with Image.open(src_png) as img:
            rgba = img.convert("RGBA")
            # Composite onto solid dark-indigo canvas so iOS AppIcon has no alpha channel.
            bg = Image.new("RGBA", rgba.size, (38, 49, 108, 255))
            flattened = Image.alpha_composite(bg, rgba).convert("RGB")
            resized = flattened.resize((1024, 1024), Image.Resampling.LANCZOS)
            resized.save(out_png, format="PNG", optimize=True)
    elif shutil.which("sips"):
        shutil.copyfile(src_png, out_png)
        subprocess.run(
            ["sips", "-z", "1024", "1024", "-s", "format", "png", str(out_png), "--out", str(out_png)],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
        )
    else:
        shutil.copyfile(src_png, out_png)

    contents = {
        "images": [
            {
                "filename": "AppIcon.png",
                "idiom": "universal",
                "platform": "ios",
                "size": "1024x1024",
            }
        ],
        "info": {"author": "xcode", "version": 1},
    }
    (iconset / "Contents.json").write_text(
        json.dumps(contents, indent=2) + "\n", encoding="utf-8"
    )


def collect_online_terms(res_dir: Path) -> dict[str, dict[str, str]]:
    terms: dict[str, dict[str, str]] = {}
    for lang, folder in (("en", "values"), ("ja", "values-ja"), ("zh-Hans", "values-zh")):
        xml_path = res_dir / folder / "strings.xml"
        if not xml_path.is_file():
            continue
        tree = ET.parse(xml_path)
        entry: dict[str, str] = {}
        for key in ("title", "msg", "agree"):
            node = tree.find(f".//string[@name='online_disclaimer_{key}']")
            if node is not None and node.text:
                text = node.text.replace("\\n", "\n").replace("\\'", "'").replace('\\"', '"')
                entry[key] = text
        if len(entry) == 3:
            terms[lang] = entry
    return terms


def collect_licenses(assets_licenses_dir: Path, out_licenses_dir: Path) -> None:
    out_licenses_dir.mkdir(parents=True, exist_ok=True)
    manifest = []
    for item in LICENSES_METADATA:
        src = assets_licenses_dir / item["fileName"]
        if not src.is_file():
            raise FileNotFoundError(f"Missing license file: {src}")
        shutil.copyfile(src, out_licenses_dir / item["fileName"])
        manifest.append(item)
    (out_licenses_dir / "manifest.json").write_text(
        json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )


def main() -> int:
    ios_dir = Path(__file__).resolve().parent
    repo_root = ios_dir.parent
    android_main = repo_root / "project/app/src/main"

    parser = argparse.ArgumentParser(description="Generate ElfHub iOS catalog, icons, and licenses")
    parser.add_argument("--catalog-dir", type=Path, default=ios_dir / "build/Catalog")
    parser.add_argument("--appicon-dir", type=Path, default=ios_dir / "build/AppIcon")
    parser.add_argument("--licenses-dir", type=Path, default=ios_dir / "build/licenses")
    args = parser.parse_args()

    catalog_kt = android_main / "java/io/github/elfhub/GameCatalog.kt"
    online_kt = android_main / "java/io/github/elfhub/OnlineInstaller.kt"
    drawable_nodpi = android_main / "res/drawable-nodpi"
    launcher_icon = android_main / "res/mipmap-xxxhdpi/ic_launcher.png"
    assets_licenses = android_main / "assets/licenses"

    default_sizes = parse_default_online_games(online_kt.read_text(encoding="utf-8"))
    entries = parse_catalog(catalog_kt.read_text(encoding="utf-8"), default_sizes)

    args.catalog_dir.mkdir(parents=True, exist_ok=True)
    covers_dir = args.catalog_dir / "covers"
    covers_dir.mkdir(parents=True, exist_ok=True)

    for entry in entries:
        src_webp = drawable_nodpi / f"{entry['coverResName']}.webp"
        if not src_webp.is_file():
            raise FileNotFoundError(f"Missing cover artwork for {entry['id']}: {src_webp}")
        convert_webp_to_png(src_webp, covers_dir / f"{entry['id']}.png")

    (args.catalog_dir / "catalog.json").write_text(
        json.dumps(entries, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    terms = collect_online_terms(android_main / "res")
    (args.catalog_dir / "online-terms.json").write_text(
        json.dumps(terms, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
    )

    if not launcher_icon.is_file():
        raise FileNotFoundError(f"Missing launcher icon: {launcher_icon}")
    generate_app_icon(launcher_icon, args.appicon_dir)
    collect_licenses(assets_licenses, args.licenses_dir)

    print(
        f"Generated {len(entries)} catalog entries, {len(entries)} PNG covers, "
        f"AppIcon.appiconset, online-terms ({len(terms)} locales), and {len(LICENSES_METADATA)} OSS licenses."
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
