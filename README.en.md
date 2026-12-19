<div align="center">
  <img src="docs/elfhub_icon_512.png" width="112" height="112" alt="ElfHub Icon" />
  <h1>ElfHub</h1>
  <p><strong>Cross-platform dual-engine native launcher for all 44 classic elf (エルフ) Windows titles</strong></p>
  <p>
    <a href="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml"><img src="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml/badge.svg" alt="Build" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases"><img src="https://img.shields.io/github/downloads/TomorrowX6/ElfHub/total" alt="GitHub Downloads" /></a>
    <img src="https://img.shields.io/badge/QQ%20Group-383917628-12B7F5.svg" alt="QQ Group: 383917628" />
    <br />
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Android%20%28arm64--v8a%29-3DDC84.svg" alt="Android arm64-v8a" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-iOS%2015%2B%20%28arm64%29-007AFF.svg" alt="iOS 15+" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012.svg" alt="Nintendo Switch Homebrew" /></a>
  </p>
  <p><a href="README.md"><strong>简体中文</strong></a> | <strong>English</strong> | <a href="README.ja.md"><strong>日本語</strong></a></p>
</div>

---

**ElfHub** is an open-source cross-platform launcher and game manager for running elf (エルフ) **AI6WIN** and **AI5WIN / AIWIN** visual novels natively on **Android, iOS / iPadOS, and Nintendo Switch**. Built on native C/SDL2 and FreeType2, it runs games natively without Wine, Winlator, or x86 translation, featuring an AliceHub-inspired interface localized in English, Simplified Chinese, and Japanese. **No game files are included** — please import legally obtained game copies.

## Key Features

- **Dual Native SDL2 Engines (44-Game Built-in Catalog)**
  - **AI6WIN Native Engine (`engine/`)**: Covers [14 AI6WIN titles](docs/elf_engine_audit.md#21-ai6win-titles-14-games) (*Biniku no Kaori* & fan discs, *Boku no Kanojo wa Gatenkei*, *Maro no Kanja wa Gatenkei 1–3*, *Ningen Debri*, *Kawarazaki-ke no Ichizoku 2*, *Hikari to Kage no Densetsu*, etc.) with `.arc` archive & loose-file overrides, `xermaoarchive.bin` translation overlay, `.rmt` / `.akb` image decoding, CP936 / CP932 / UTF-8 auto-detection, built-in DirectX MSZIP `.x` + `.3dm` 3D mansion software rasterizer & minimap HUD, VSD MPEG-1 (`pl_mpeg`) movie playback, and Windows PC-compatible saves (`FLAG000..101`, `SaveData001..101.dat`, `Thm001..101`, `onemes.dat`).
  - **AI5WIN / AIWIN Native Engine (`ai5_engine/`)**: Based on `nunuhara/ai5-sdl2` + `libai5`, covering 30 classic titles (*YU-NO*, *Doukyuusei 1/2*, *Kakyuusei 1/2*, *Isaku*, *Shuusaku*, *Kisaku*, *Ai Shimai*, *Kawarazaki-ke no Ichizoku*, *Nonomura Byouin no Hitobito*, *Hana to Hebi*, etc.) with zero external shared-library dependencies, automatic CP932 / CP936 / UTF-8 encoding detection, FreeType2 outlined fonts, and WAV / Ogg / MP3 audio mixing.
- **Multi-Format Import, Custom Storage & Optional Online Install**
  - Powered by native `libarchive` and an ISO9660 parser supporting **local folders, ZIP / RAR / 7z / TAR archives, and ISO / MDF / BIN+CUE disc images**, automatically repairing Shift-JIS / GBK mojibake filenames and detecting engine, title, and translation patches.
  - **Custom Storage & External Folders (Android)**: Switch between app-private storage, shared storage, or a user-selected public folder, or link external folders / SD card directories directly without copying; iOS supports the Files app & Finder File Sharing; Switch imports directly from SD card.
  - **Optional Online Install** (disabled by default across all platforms until terms are accepted): Supports resumable HTTP Range transfers, strong ETag validation, SHA-256 verification, and iOS background download protection.
- **Cross-Platform Save Manager & WebDAV Cloud Sync**
  - Per-game isolated PC-compatible saves with local snapshot backups, one-click restore, and confirmation-guarded backup deletion.
  - **Interchangeable Save ZIPs**: Android, iOS, and Nintendo Switch all export and import identical standard Save ZIP archives for effortless cross-device transfers.
  - **WebDAV Cloud Sync**: Supported across Android, iOS, and Switch with automatic pre-launch pull / post-exit push and manual sync.
- **4-Bus Audio Mixer & Live AI Translation**
  - **Runtime Audio Mixer**: In-game menus on Android, iOS, and Switch provide independent **Master / BGM / SE / Voice** volume sliders (`0%–100%`) and per-bus Mute toggles, persisted across sessions and applied automatically on launch.
  - **In-Game AI Translation (Android)**: Floating translator overlay with local translation cache compatible with OpenAI, DeepSeek, Claude, Gemini, Ollama, and other OpenAI-compatible endpoints.
- **Non-Destructive MODs / Patches & Controls**
  - Automatic `.elfhub_backup/` snapshots before patching allow clean one-click rollback of translation patches and MODs.
  - Visual virtual gamepad editor with **ABXY (Xbox) / BAYX (Nintendo)** layout toggle, Bluetooth / USB / Joy-Con / Pro Controller mapping with haptics, toggleable **floating clean screenshot button** (optional Photos saving on iOS), **Keep Screen On** during gameplay, Favorites filtering (`All` / `Favorites` / `Installed`), custom fonts, and Light / Dark / multi-palette themes; Switch also offers **VSync (Auto / On / Off)** and **Target FPS (Auto / 30 / 60)** settings.
- **Mirror-Backed Updates & Integrity Verification**
  - Dual-source update checks via GitHub Releases and `elf.000.moe` mirrors with `SHA256SUMS.txt` digest lookup and Markdown release notes: Android in-app updater & F-Droid repo, iOS SideStore / AltStore deep links & verified IPA download/share, and Switch atomic 3-NRO self-update with rollback.

## Downloads & Repositories

Download the latest packages from [GitHub Releases](https://github.com/TomorrowX6/ElfHub/releases/latest) (development builds are available under [Actions → Build ElfHub](https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml)):

| Platform | Requirements | Package | Mirror / Repository |
| :--- | :--- | :--- | :--- |
| **Android** | Android 8.0+ · `arm64-v8a` | `ElfHub-*-arm64-v8a.apk` | F-Droid: `https://elf.000.moe/store/files/fdroid/repo` |
| **iOS / iPadOS** | iOS 15.0+ · `arm64` | `ElfHub-*-ios-unsigned.ipa` (unsigned) | SideStore / AltStore: `https://elf.000.moe/store/files/altstore/source.json` |
| **Nintendo Switch** | Atmosphere / hbmenu (Title Takeover / Full RAM) | `ElfHub-*-switch.zip` (3 NROs) | Switch Mirror: `https://elf.000.moe/store/files/switch/latest.json` |

## Installation & Usage Guides

> **Online Install** is disabled by default on all platforms and can be enabled in **Settings** after reviewing the terms. Expand your platform below for instructions:

<details>
<summary><strong>Android Installation &amp; Usage Guide</strong></summary>

1. **Install**: Download `ElfHub-*-arm64-v8a.apk` from the [latest release](https://github.com/TomorrowX6/ElfHub/releases/latest), or add `https://elf.000.moe/store/files/fdroid/repo` in F-Droid for automatic updates.
2. **Custom Storage (optional)**: In **Settings → Storage**, switch to shared storage or pick a custom public directory, or use **Link external directory** to load games directly from local folders / SD cards.
3. **Import & Play**: Tap **`+`** to import folders, ZIP/RAR/7z/ISO/MDF archives or disc images. Open the floating in-game menu for Skip/Auto, 1x–4x speed, the 4-bus audio mixer, live AI translation, clean floating screenshot button, customizable virtual gamepad (**ABXY / BAYX** toggle), and Keep Screen On.
4. **Saves & Cloud Sync**: Use **Save Manager** for local backups and cross-platform Save ZIP export/import, or configure **WebDAV Sync** in Settings.

</details>

<details>
<summary><strong>iOS / iPadOS Installation &amp; Usage Guide</strong></summary>

1. **Sideload (choose one)**:
   - **SideStore / AltStore (recommended)**: Add `https://elf.000.moe/store/files/altstore/source.json` (or tap **Update in SideStore / AltStore** directly from the in-app update sheet).
   - **Manual Signing**: Download `ElfHub-*-ios-unsigned.ipa` and install via TrollStore, Sideloadly, or your own certificate (trust the certificate in **Settings → General → VPN & Device Management**, and enable **Developer Mode** on iOS 16+).
2. **Import Games**: Tap **`+`** inside ElfHub to pick a folder, archive, or ISO/MDF image, or copy folders into `On My iPhone/iPad → ElfHub → Games` using the Files app or macOS Finder.
3. **In-Game Tools & Controls**: Drag the floating `•••` button to open the quick menu with Skip, Auto, 1x–4x speed, the 4-bus audio mixer, Keep Screen On, toggleable clean floating screenshot button (with optional Photos saving), virtual gamepad (**ABXY / BAYX** layout toggle), and Bluetooth / MFi controller haptics. Active online downloads are protected with iOS background task keep-alive.
4. **Save Transfers**: Saves live in `Documents/Saves` with cross-platform Save ZIP export/import and WebDAV cloud sync.

</details>

<details>
<summary><strong>Nintendo Switch (Homebrew) Installation &amp; Usage Guide</strong></summary>

1. **Install the NROs**: Download `ElfHub-*-switch.zip` and extract **all 3 files** (`ElfHub.nro`, `ai5win.nro`, `ai6win.nro`) into `/switch/` on your SD card.
2. **Launch in Full RAM Mode**: Hold **R** while launching any installed title from the Switch HOME Menu to enter Title Takeover (Full RAM) hbmenu rather than Applet/Album mode, then open **ElfHub**.
3. **Import & Organize**:
   - Open **Settings** to import folders, archives, or ISOs from the SD card, or place game directories under `/switch/elfhub/<ai5win|ai6win>/games/<GameName>/`.
   - Press **`-` / `ZR`** on the library screen to cycle **All / Favorites / Installed** filters, **`ZL`** (or the Details screen) to favorite a title, **`X`** to search, and **`Y`** for Settings (**VSync**, **Target FPS 30/60**, WebDAV sync, controller profiles, and atomic 3-NRO self-update).
   - Use **Save Manager** for local backups, confirmation-guarded backup deletion, and **cross-platform Save ZIP export/import** under `/switch/elfhub/exports/`.
4. **In-Game Menu**: Press **`L + R`** (**`SL + SR`** on a single sideways Joy-Con) to open the runtime menu with Screenshots, Skip/Auto, Speed, the **4-bus Audio Mixer (5% steps + per-bus Mute)**, and clean return to ElfHub.

</details>

## Directory Layout

| Path | Description |
| :--- | :--- |
| `engine/` | AI6WIN C11 SDL2 native engine (`libai6_engine`) and host test utilities |
| `ai5_engine/` | AI5WIN / AIWIN engine port (`ai5-sdl2` + `libai5`) with cross-platform audio mixer hooks |
| `archive_jni/` | Android `libarchive` JNI archive extraction module |
| `project/` | Android Gradle project (`io.github.elfhub` — WebDAV, AI translation, custom storage, updater) |
| `ios/` | Native iOS 15+ SwiftUI + Objective-C app (`project.yml`, isolated static engines, host tests) |
| `cmake/switch/` | Nintendo Switch multi-NRO build (`ElfHub.nro`, `ai5win.nro`, `ai6win.nro`) and host test suite |
| `scripts/` | Self-hosted mirror generator & Cloudflare R2 publisher (`elf.000.moe`) |
| `docs/elf_engine_audit.md` | Engine classification, resolution, and signature audit for all 44 elf titles |
| `CMakeLists.txt` & `build-shared-libs.sh` | Android `arm64-v8a` native dependency cross-compilation scripts |

## Building from Source

### Android (`arm64-v8a`)

```bash
# 1. Cross-compile all Android arm64-v8a native libraries (builds SDL2/FreeType2/Vorbis/libarchive)
chmod +x build-shared-libs.sh
./build-shared-libs.sh

# 2. Build APKs
cd project
./gradlew assembleDebug assembleRelease
```

### iOS (`arm64`, macOS + Xcode 15+)

```bash
# Build iOS Simulator app (Debug)
./ios/build-app.sh sim

# Build unsigned Release IPA -> ios/build/ElfHub.ipa
./ios/build-app.sh ipa

# Run offline verification checks
python3 ios/Tests/check_marketing_version.py
python3 ios/Tests/test_lifecycle_patch.py
```

### Nintendo Switch (devkitA64 or Docker)

```bash
# Run all Switch host unit tests, strict C11 zero-warning checks, and link verification
bash cmake/switch/test-switch-hub.sh

# Build & package ElfHub.nro + ai5win.nro + ai6win.nro -> build/switch/ElfHub-Switch.zip
bash cmake/switch/build.sh
```

---

> **Disclaimer**: This repository does not include any copyrighted game data, voices, artwork, or scripts. Please import legally obtained PC copies of the games.
