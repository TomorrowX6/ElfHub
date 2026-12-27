# ElfHub 43-Game Catalog & Engine Audit

## 1. Executive Summary

All **43 supported Elf (エルフ)** AI5WIN/AI6WIN Windows entries from `gal.games` (`organization=72`) have been classified, cover-archived, and compiled into `io.github.elfhub.GameCatalog` (`GameCatalog.kt`). (`av_king` / *AVキング*, gal.games id 2514, is excluded because it was developed by Nude Maker on a custom `avking.exe`/`avking.map` engine rather than AI5WIN/AI6WIN.)

| Metric | Result |
|---|---|
| Total Catalog Entries | **43** (44 `gal.games` Elf Windows entries minus non-AI5/AI6 `av_king`) |
| AI6WIN Catalog Entries | **13** (`width×height`: 3× `640×480`, 1× `800×500`, 6× `800×600`, 3× `1024×768`) |
| AI5WIN / AIWIN Catalog Entries | **30** (`width×height`: 5× `640×400`, 23× `640×480`, 2× `800×600`) |
| Mapped `nunuhara/ai5-sdl2` / `libai5` IDs | **15** base IDs (+ 3 edition variants via `detectAi5GameId`) |
| WebP Covers Downloaded | **43 / 43** (`drawable-nodpi/cover_<slug>.webp`) |
| Total Cover Footprint | **809.0 KB (0.790 MB)** (target `< 2.5 MB`; avg 18.4 KB, max 30.4 KB) |
| App Icon Candidate | `ic_launcher_candidate.png` (512×512 PNG, adaptive-safe `élf HUB` emblem) |
| Kotlin Compilation Check | Passed `K2JVMCompiler -Werror` with **0 errors, 0 warnings** + 11 unit test suites |

---

## 2. Engine Classification Breakdown

Engine groups follow the current `GameCatalog.kt` entries, not the original release year. In particular, the Windows 10 reissue of *Words Worth* is in the AI6WIN group, while the classic PC edition is in the AI5WIN group.

### 2.1 AI6WIN Titles (13 Games)

| # | Slug (`id`) | gal.games ID | Year | Chinese Title | Japanese Original Title | Res |
|---:|---|---:|---:|---|---|---|
| 1 | `biniku` | 11577 | 2008 | 媚肉之香 | 媚肉の香り～ネトリネトラレヤリヤラレ～ | 800×600 |
| 2 | `biniku_gaiden` | 14201 | 2008 | 媚肉之香 番外篇：律子之叹，由纪之香 | 媚肉の香り 番外編「律子の溜息・由紀の香り」 | 800×600 |
| 3 | `gatenkei` | 13040 | 2011 | 民工女友 | ボクの彼女はガテン系/彼女がした事、僕がされた事/巨乳妻完全捕獲計画/ボクの妻がアイツに寝取られました。 | 800×600 |
| 4 | `maro1` | 4904 | 2013 | 麻吕的患者是蓝领 | 麻呂の患者はガテン系 | 1024×768 |
| 5 | `maro2` | 5018 | 2013 | 麻吕的患者是蓝领2 | 麻呂の患者はガテン系2 | 1024×768 |
| 6 | `maro3` | 5356 | 2015 | 麻吕的患者是蓝领3 完结篇 | 麻呂の患者はガテン系3 完結編 | 1024×768 |
| 7 | `ningen_debris` | 12072 | 2010 | 人间残渣 | 人間デブリ～コンナジブンニダレガシタ？～ | 800×600 |
| 8 | `kawarazakike2` | 14582 | 2003 | 河原崎家一族2 完全版 | 河原崎家の一族 2 完全版 | 640×480 |
| 9 | `otto_no_mae` | 7496 | 2006 | 在丈夫面前被侵犯… | 夫の前で犯されて・・・ | 800×600 |
| 10 | `raimuiro_jankitan` | 7421 | 2003 | らいむいろ雀奇譚 ～明治日本、乙女先ヅモス。～ | らいむいろ雀奇譚 ～明治日本、乙女先ヅモス。～ | 640×480 |
| 11 | `elf_wonderland` | 4352 | 2011 | エルフ イン ワンダーランド | エルフ イン ワンダーランド | 800×500 |
| 12 | `elf_wonderland2` | 4673 | 2012 | エルフ イン ワンダーランド２ | エルフ イン ワンダーランド２ | 800×600 |
| 13 | `words_worth` | 7802 | 1993 | 光与影的传说 | WORDS・WORTH | 640×480 |

The catalog group is not a compatibility guarantee. The online `raimuiro_jankitan` package uses the Lime Mahjong runtime. AI6WIN can read its obfuscated 40-byte archive indexes, but cannot interpret its scripts or render its RNG images. AI5WIN auto-detection is based on filenames such as `script.arc`; switching to AI6WIN does not make this package playable.

### 2.2 AI5WIN / AIWIN Titles (30 Games)

| # | Slug (`id`) | gal.games ID | Year | Chinese Title | `ai5GameId` (`libai5`) | `ai5-sdl2` VM | Res |
|---:|---|---:|---:|---|---|---|---|
| 15 | `kakyuusei2` | 13172 | 2004 | 下级生2 | `kakyuusei2` | Cai5 | 640×480 |
| 16 | `hanatohebi` | 8055 | 2005 | 花与蛇 | `hanatohebi` | Cai5 | 640×480 |
| 17 | `raimuiro_ryuukitan_x` | 7427 | 2004 | らいむいろ流奇譚Ⅹ ～恋、教ヘテクダサイ。～ | `raimuiro_ryuukitan_x` | Cai5 | 640×480 |
| 18 | `yuno` | 16638 | 1996 | 在世界尽头咏唱恋曲的少女YU-NO | `yuno` (`yuno-eng`) | Playable | 640×400 |
| 19 | `doukyuusei` | 13174 | 1999 | 同级生 (Windows原版 / Remake)* | `doukyuusei` | Playable | 640×480 |
| 20 | `doukyuusei2` | 16639 | 1995 | 同级生2 | `doukyuusei2` (`-dl`) | Playable | 640×400 |
| 21 | `kakyuusei` | 16641 | 1996 | 下级生 | `kakyuusei` | Playable | 640×400 |
| 22 | `isaku` | 14202 | 1995 | 遗作 | `isaku` | Playable | 640×480 |
| 23 | `shuusaku` | 11505 | 1998 | 臭作 | `shuusaku` | Playable (AIWIN) | 640×480 |
| 24 | `kisaku` | 14686 | 2001 | 鬼作 | `kisaku` (`-anim`) | `libai5` (AIWIN) | 640×480 |
| 25 | `aishimai` | 16679 | 1994 | 爱姐妹～二人的果实～ | `aishimai` | Playable | 640×480 |
| 26 | `kawarazakike` | 17081 | 1993 | 河原崎家的一族 | `kawarazakike` | `libai5` (AIWIN) | 640×480 |
| 27 | `nonomura` | 10550 | 1994 | 野野村病院的人们 | `nonomura` | `libai5` | 640×480 |
| 28 | `beyond` | 17048 | 1996 | ビ・ ヨンド ～黒大将に見られてる～ | `beyond` | Debug build | 640×480 |
| 29 | `shangrlia` | 10008 | 1991 | エルフ大人の缶詰 (SHANGRLIA) | `shangrlia` | Debug build | 640×400 |
| 30 | `koihime` | 16760 | 1995 | 恋姬 | `koihime` | `libai5` | 640×480 |
| 31 | `yukinojou` | 11194 | 2001 | 明日的雪之丞 | `yukinojou` | `libai5` | 640×480 |
| 32 | `yukinojou2` | 1437 | 2002 | 胜 明日的雪之丞2 | `null` | — | 640×480 |
| 33 | `datsuijan` | 661 | 2000 | エルフオールスターズ脱衣雀 | `allstars` | `libai5` | 640×480 |
| 34 | `datsuijan2` | 888 | 2001 | エルフオールスターズ脱衣雀2 | `null` | — | 640×480 |
| 35 | `datsuijan3` | 2558 | 2006 | エルフオールスターズ脱衣雀3 | `datsuijan3` | Cai5 | 800×600 |
| 36 | `words_worth_classic` | 16839 | 1993 | Words Worth (经典原版)** | `words_worth` | `libai5` | 640×480 |
| 37 | `dragon_knight4` | 13948 | 1994 | 龙骑士4 | `null` | — | 800×600 |
| 38 | `refrain_blue` | 7804 | 1999 | 蓝色乐章 | `null` | — | 640×480 |
| 39 | `hyakki` | 1276 | 2002 | 百鬼 ～被淫默的废墟～ | `null` | — | 640×480 |
| 40 | `raimuiro_senkitan` | 8689 | 2002 | らいむいろ戦奇譚 ～明治日本、乙女防人ス。～ | `null` | — | 640×480 |
| 41 | `elle` | 7329 | 1991 | ELLE | `null` | — | 640×400 |
| 42 | `tousaku` | 13173 | 1995 | 盗作 | `null` | — | 640×480 |
| 43 | `doushuusei` | 16640 | 1999 | 同臭生 | `null` | — | 640×480 |
| 44 | `hagesaku` | 9831 | 2001 | 秃作 | `null` | — | 640×480 |

> \* `doukyuusei` (id=13174): The 2021 *Remake* uses modern Unity/AdvHD, while its bundled *同级生1 Original* & 1999 Windows editions run natively on **AI5WIN** (`ai5GameId = "doukyuusei"`).  
> \*\* `words_worth_classic` (id=16839) and `words_worth` (id=7802) are both distinct entries in the 44-game `gal.games` organization=72 dataset (1999 Win95 CD vs 2017 Win10 DL reissue); both are preserved for exact 44-game parity.

---

## 3. Cover & Metadata Quality Audits

- **44/44 WebP covers verified visually via contact sheet**: Every file in `drawable-nodpi/` is valid WebP, max 240px wide, between `8.3 KB` (`cover_elf_wonderland.webp`) and `30.4 KB` (`cover_datsuijan3.webp`), totaling **809.0 KB (0.790 MB)**.
- **Cover fix (`cover_yuno.webp`)**: `gal.games` id=16638 served the 2018 April Fools *Dies irae × YU-NO* parody poster; replaced with the authentic 1996 Elf *YU-NO* PC-98 box cover from VNDB (`v1377`, 240×344, 15.9 KB).
- **Biniku cover & icon**: `cover_biniku.webp` (240×342, 9.9 KB) is clean with the original `elf` corner logo; additionally generated an adaptive-safe 512×512 PNG launcher icon candidate (`ic_launcher_candidate.png`, 125.1 KB) featuring the crimson/gold `élf HUB` emblem.
- **Metadata cleanup**: Replaced mismatched/empty `gal.games` scraped summaries for `盗作` (had Yorushika music album text), `蓝色乐章` (had moumoon album text), `同臭生` (blank), `秃作` (blank), and `野野村病院的人们` (duplicated title), and curated 3–6 clean Chinese tags per title.

---

## 4. Directory, Engine & Chinese Patch Detection Signatures

### 4.1 `GameCatalog.detectEngine(gameDir)`
1. **AI6WIN exact filenames**: `AI6WIN.exe`, `AI6WIN_CN.exe`, `AI6WIN_CHS.exe`, `AI6Win.ini`, `AI6Win_CN.ini`, `AI6.exe`, `xermaoarchive.bin`, `layer.arc`, or `ai6win*` prefix.
2. **AI5WIN exact filenames**: `AI5WIN.exe`, `AI5ENG.exe`, `AI5WIN.ini`, `AI5ENG.ini`, `AI5SDL2.ini`, `syuusaku.ini`, `aiwin.ini`, `BG.ARC`, `BGM.ARC`, `PRIV.ARC`, `EVENT.ARC`, `EVERY.ARC`, `PIC.ARC`, `SEQ.ARC`, `SYSSE.ARC`.
3. **Binary `mes.arc` header inspection** (matches `ElfHub/engine/ai6_arc.c`): Checks 4-byte LE entry count + 272-byte AI6WIN records (obfuscated filename `raw[k] - (len - k + 1)` + BE32 `packed`/`size`/`offset`), distinguishing AI6WIN `mes.arc` from AI5WIN `MES.ARC` even when executables/INIs are renamed or missing.
4. **Secondary heuristics**: `music.arc` + `effect.arc` → AI6WIN; loose `START.MES` / `.gpx` / `.gp8` / `.gcc` → AI5WIN; 1-level subfolder auto-resolution; catalog fallback.

### 4.2 `GameCatalog.matchDirectory(gameDir)` & `detectAi5GameId(gameDir)`
1. Parses `TITLE=` / `GameTitle=` / `WindowTitle=` across `*.ini` using UTF-8, Shift-JIS (CP932), and GBK (CP936), matching all 13 exact `ai5-sdl2` `TITLE=` strings (`main.c`) first.
2. Exact structural signatures: `syuusaku.ini` → `shuusaku`, `AI5ENG.INI` → `yuno` (`yuno-eng`), `EVENT.ARC` + `EVERY.ARC` + `AI5WIN.ini` → `kakyuusei`.
3. Normalized scored keyword matching (full-width → ASCII, Roman numerals `Ⅹ/Ⅱ/Ⅲ/Ⅳ` normalized, word-boundary guard for short ASCII tokens like `elle`, engine-consistency bonus `+45/-25`, digit/length preference so sequels & gaidens always beat base titles).

### 4.3 `GameCatalog.hasChinesePatch(gameDir)`
Detects:
- Exact CN overlays/configs: `xermaoarchive.bin`, `AI6Win_CN.ini`, `AI6WIN_CN.exe`, `AI6Win_CHS.ini`, `AI5WIN_CN.ini`, `mes_cn.arc`, `mes_chs.arc`, `data_cn.arc`, `layer_cn.arc`, `chs.tbl`, `gbk.tbl`, `chs.dll`, `cn.dll`, `simhei.ttf`, `simsun.ttc`, `msyh.ttf`, `uif_config.json`.
- Asset/config suffix & token markers (`_cn`, `_chs`, `_cht`, `汉化`, `漢化`, `中文`, `简中`, `繁中`) restricted to executable/asset/font extensions (ignoring plain `.txt`/`.md` readmes to avoid false positives).
- Explicit GBK/CP936 INI declarations (`CodePage=936`, `Encoding=GBK`, `SimHei`/`黑体`/`宋体`/`微软雅黑`).
