<div align="center">
  <img src="docs/elfhub_icon_512.png" width="112" height="112" alt="ElfHub Icon" />
  <h1>ElfHub</h1>
  <p><strong>エルフ (elf) の名作 Windows タイトル全 44 作品に対応するクロスプラットフォーム・ネイティブランチャー</strong></p>
  <p>
    <a href="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml"><img src="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml/badge.svg" alt="Build" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases"><img src="https://img.shields.io/github/downloads/TomorrowX6/ElfHub/total" alt="GitHub Downloads" /></a>
    <img src="https://img.shields.io/badge/QQ%20%E4%BA%A4%E6%B5%81%E7%BE%A4-383917628-12B7F5.svg" alt="QQ 交流群: 383917628" />
    <br />
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Android%20%28arm64--v8a%29-3DDC84.svg" alt="Android arm64-v8a" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-iOS%2015%2B%20%28arm64%29-007AFF.svg" alt="iOS 15+" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012.svg" alt="Nintendo Switch Homebrew" /></a>
  </p>
  <p><a href="README.md"><strong>简体中文</strong></a> | <a href="README.en.md"><strong>English</strong></a> | <strong>日本語</strong></p>
</div>

---

**ElfHub** は、**Android・iOS / iPadOS・Nintendo Switch** でエルフ (elf) の **AI6WIN** および **AI5WIN / AIWIN** 作品をネイティブ実行・管理するオープンソースのデュアルエンジンランチャーです。C/SDL2 と FreeType2 により Wine・Winlator・x86 エミュレーションなしでネイティブ動作し、AliceHub スタイルの UI（日本語 / 简体中文 / English）を採用しています。**アプリ本体にゲームデータは含まれません**。正規に入手したゲームファイルを取り込んでご利用ください。

## 主な機能

- **2 つのネイティブ SDL2 エンジン（全 44 作品のカタログ内蔵）**
  - **AI6WIN ネイティブエンジン (`engine/`)**：[AI6WIN 14 作品](docs/elf_engine_audit.md#21-ai6win-titles-14-games)（『媚肉の香り』および外伝、『ボクの彼女はガテン系』『麻呂の患者はガテン系 1–3』『人間デブリ』『河原崎家の一族 2』『光と影の伝説』等）を収録。`.arc` 書庫とルーズファイル上書き、`xermaoarchive.bin` オーバーレイ、`.rmt` / `.akb` デコード、CP936 / CP932 / UTF-8 自動判定、DirectX MSZIP `.x` + `.3dm` による 3D 洋館ソフトラスタライザ＆ミニマップ、VSD MPEG-1 (`pl_mpeg`) 動画再生、Windows PC 互換セーブ（`FLAG000..101`、`SaveData001..101.dat`、`Thm001..101`、`onemes.dat`）に対応しています。
  - **AI5WIN / AIWIN ネイティブエンジン (`ai5_engine/`)**：`nunuhara/ai5-sdl2` + `libai5` をベースに移植し、30 作品（*YU-NO*、『同級生 1/2』『下級生 1/2』『遺作』『臭作』『鬼作』『愛姉妹』『河原崎家の一族』『野々村病院の人々』『花と蛇』等）を収録。外部共有ライブラリ依存なしで CP932 / CP936 / UTF-8 自動判定、FreeType2 縁取りフォント、WAV / Ogg / MP3 音声ミキシングを実現しています。
- **多形式インポート・カスタム保存先・オンライン導入**
  - `libarchive` と ISO9660 パーサを内蔵し、**ローカルフォルダ、ZIP / RAR / 7z / TAR アーカイブ、ISO / MDF / BIN+CUE ディスクイメージ**に対応。Shift-JIS / GBK の文字化けファイル名を自動修復し、エンジンやパッチを自動判別します。
  - **カスタム保存先＆外部ディレクトリ（Android）**：アプリ専用領域・共有ストレージ・任意の公開フォルダへの切替、および外部フォルダ / SD カードのコピーなし関連付けに対応。iOS では「ファイル」アプリ / Finder ファイル共有、Switch では SD カードからの直接取り込みが可能です。
  - **オンライン導入（任意）**：全プラットフォームで初期状態は無効（利用規約に同意後に設定で有効化）。HTTP Range レジューム、ETag / SHA-256 検証に加え、iOS 版はバックグラウンドダウンロード保護に対応しています。
- **クロスプラットフォーム・セーブ管理＆WebDAV クラウド同期**
  - 作品ごとに PC 互換セーブを分離管理し、ローカルスナップショット作成・復元・確認付きバックアップ削除に対応。
  - **クロスプラットフォーム ZIP 互換**：Android・iOS・Nintendo Switch の全プラットフォームで共通形式のセーブ ZIP をエクスポート / インポートでき、端末間の移行が簡単です。
  - **WebDAV クラウド同期**：Android / iOS / Switch すべてで起動前ダウンロード・終了後アップロードの自動同期および手動同期に対応。
- **4 系統オーディオミキサー＆ゲーム内 AI リアルタイム翻訳**
  - **ゲーム内オーディオミキサー**：全プラットフォームのクイックメニューから **マスター / BGM / 効果音 (SE) / ボイス** の 4 系統を独立調整（0%–100%）およびミュート切替可能。設定は永続化され、次回起動時に自動適用されます。
  - **AI リアルタイム翻訳（Android）**：ローカルキャッシュ付きフローティング翻訳オーバーレイを内蔵し、OpenAI / DeepSeek / Claude / Gemini / Ollama 等の OpenAI 互換 API に対応。
- **非破壊 MOD・パッチ管理と快適な操作性**
  - 適用前に `.elfhub_backup/` へ自動バックアップし、翻訳パッチや MOD を安全に適用・復元可能。
  - 仮想ゲームパッドエディタ（**ABXY (Xbox) / BAYX (任天堂)** 配列切替対応）、Bluetooth / USB / Joy-Con / Pro コントローラー割り当てと振動、表示切替可能な**フローティング・クリーン撮影ボタン**（iOS は写真ライブラリへの保存も選択可）、**プレイ中の画面常時点灯**、お気に入りフィルタ（すべて / お気に入り / 導入済み）、カスタムフォント、ライト / ダーク＆複数アクセントパレットを搭載。Switch 版では **VSync（自動 / オン / オフ）** と **目標 FPS（自動 / 30 / 60）** の設定も利用できます。
- **ミラー対応アップデート＆整合性検証**
  - GitHub Releases とセルフホストミラー `elf.000.moe` の二重ソースで更新を確認し、`SHA256SUMS.txt` によるダイジェスト検証と Markdown リリースノート表示に対応。Android はアプリ内更新＆F-Droid 源、iOS は SideStore / AltStore ディープリンク＆検証済み IPA 共有、Switch はロールバック保護付きの 3-NRO アトミック自己更新に対応しています。

## ダウンロード・公式リポジトリ

[最新リリース](https://github.com/TomorrowX6/ElfHub/releases/latest)から入手できます（開発版ビルドは [Actions → Build ElfHub](https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml)）：

| プラットフォーム | 動作環境 | パッケージ | ミラー / リポジトリ |
| :--- | :--- | :--- | :--- |
| **Android** | Android 8.0+ · `arm64-v8a` | `ElfHub-*-arm64-v8a.apk` | F-Droid：`https://elf.000.moe/store/files/fdroid/repo` |
| **iOS / iPadOS** | iOS 15.0+ · `arm64` | `ElfHub-*-ios-unsigned.ipa`（未署名） | SideStore / AltStore：`https://elf.000.moe/store/files/altstore/source.json` |
| **Nintendo Switch** | Atmosphere / hbmenu（タイトル乗っ取り・フルメモリモード） | `ElfHub-*-switch.zip`（3 NRO） | Switch ミラー：`https://elf.000.moe/store/files/switch/latest.json` |

## インストール・使い方ガイド

> **オンライン導入**は全プラットフォームで初期無効です。「設定」で規約に同意してから有効化してください。各プラットフォームの手順を展開して確認できます：

<details>
<summary><strong>Android インストール・使い方ガイド</strong></summary>

1. **インストール**：[最新リリース](https://github.com/TomorrowX6/ElfHub/releases/latest)から `ElfHub-*-arm64-v8a.apk` を導入するか、F-Droid に `https://elf.000.moe/store/files/fdroid/repo` を追加して自動更新します。
2. **保存先のカスタマイズ（任意）**：「設定 → 保存先」で共有ストレージや任意の公開フォルダを指定できるほか、「外部ディレクトリを関連付け」で既存フォルダや SD カードから直接読み込めます。
3. **導入とプレイ**：ホームの **`+`** からフォルダ・ZIP/RAR/7z/ISO/MDF を取り込みます。プレイ中のフローティングメニューからスキップ / オート、1x–4x 倍速、4 系統オーディオミキサー、AI リアルタイム翻訳、フローティング撮影ボタン、仮想パッド（**ABXY / BAYX** 切替）、画面常時点灯を利用できます。
4. **セーブと同期**：「セーブ管理」でローカルバックアップやクロスプラットフォーム ZIP 入出力が行えるほか、設定から WebDAV クラウド同期を構成できます。

</details>

<details>
<summary><strong>iOS / iPadOS インストール・使い方ガイド</strong></summary>

1. **サイドロード導入（いずれかを選択）**：
   - **SideStore / AltStore（推奨）**：ソース `https://elf.000.moe/store/files/altstore/source.json` を追加します（アプリ内アップデート画面から「SideStore / AltStore で更新」ボタンで直接開くことも可能です）。
   - **手動署名**：`ElfHub-*-ios-unsigned.ipa` をダウンロードし、TrollStore・Sideloadly または個人証明書で署名・導入します（個人 Apple ID の場合は「設定 → 一般 → VPN とデバイス管理」で証明書を信頼し、iOS 16+ ではデベロッパモードを有効にしてください）。
2. **ゲームの導入**：ElfHub の **`+`** からフォルダ・圧縮書庫・ISO/MDF を取り込むか、「ファイル」アプリ / Finder で `この iPhone/iPad 内 → ElfHub → Games` へ配置します。
3. **ゲーム内メニューと操作**：上部のフローティング `•••` ボタンからスキップ・オート・倍速・4 系統オーディオミキサー・画面常時点灯・フローティング撮影ボタン（写真アプリ保存対応）・仮想パッド（**ABXY / BAYX** 切替）・Bluetooth / MFi コントローラー振動を利用できます。オンライン導入時はバックグラウンド継続保護が有効になります。
4. **セーブ移行**：セーブは `Documents/Saves` に保存され、クロスプラットフォーム ZIP 入出力および WebDAV 同期に対応しています。

</details>

<details>
<summary><strong>Nintendo Switch (Homebrew) インストール・使い方ガイド</strong></summary>

1. **NRO の配置**：`ElfHub-*-switch.zip` をダウンロードし、**`ElfHub.nro`・`ai5win.nro`・`ai6win.nro` の 3 ファイルすべて**を SD カードの `/switch/` へ展開します。
2. **フルメモリモードで起動**：Switch ホーム画面で **R ボタンを押しながら任意のインストール済みソフトを起動**し、Title Takeover（フルメモリ）の hbmenu から **ElfHub** を起動してください（アルバムの Applet モードはメモリ不足のため非推奨です）。
3. **導入とライブラリ管理**：
   - 設定のインポーターから SD カード上のフォルダ・書庫・ISO を取り込むか、`/switch/elfhub/<ai5win|ai6win>/games/<ゲーム名>/` に配置します。
   - ライブラリ画面で **`-` / `ZR`** で **すべて / お気に入り / 導入済み** フィルタ切替、**`ZL`**（または詳細画面）でお気に入り登録、**`X`** で検索、**`Y`** で設定（**VSync**・**目標 FPS 30/60**・WebDAV・コントローラー設定・3-NRO 自己更新）を開けます。
   - 詳細画面の「セーブ管理」からローカルバックアップ・復元・確認付き削除、および Android / iOS と互換性のある **セーブ ZIP 入出力**（`/switch/elfhub/exports/`）を利用できます。
4. **ゲーム内メニュー**：プレイ中に **`L + R`**（Joy-Con 1 本横持ち時は **`SL + SR`**）でメニューを開き、スクリーンショット・スキップ / オート・倍速・**オーディオミキサー（5% 刻み＆各バスミュート）**・ElfHub への安全な復帰を行えます。

</details>

## ディレクトリ構成

| パス | 説明 |
| :--- | :--- |
| `engine/` | AI6WIN C11 SDL2 ネイティブエンジン（`libai6_engine`）およびホストテスト |
| `ai5_engine/` | AI5WIN / AIWIN 移植エンジン（`ai5-sdl2` + `libai5`、クロスプラットフォーム音声ミキサーフック内蔵） |
| `archive_jni/` | Android 向け `libarchive` JNI 展開モジュール |
| `project/` | Android Gradle プロジェクト（`io.github.elfhub`：WebDAV・AI 翻訳・カスタム保存先・アップデータ） |
| `ios/` | iOS 15+ SwiftUI + Objective-C アプリ（XcodeGen `project.yml`・分離静的エンジン・ホストテスト） |
| `cmake/switch/` | Nintendo Switch マルチ NRO ビルド（`ElfHub.nro`・`ai5win.nro`・`ai6win.nro`）およびホスト検証スイート |
| `scripts/` | セルフホストミラー生成＆Cloudflare R2 公開スクリプト（`elf.000.moe`） |
| `docs/elf_engine_audit.md` | 全 44 作品のエンジン分類・解像度・判別仕様まとめ |
| `CMakeLists.txt` & `build-shared-libs.sh` | Android `arm64-v8a` ネイティブ依存ライブラリ交差ビルドスクリプト |

## ソースからビルド

### Android (`arm64-v8a`)

```bash
# 1. Android arm64-v8a ネイティブライブラリを一括ビルド（SDL2 / FreeType2 / Vorbis / libarchive）
chmod +x build-shared-libs.sh
./build-shared-libs.sh

# 2. APK をビルド
cd project
./gradlew assembleDebug assembleRelease
```

### iOS (`arm64`, macOS + Xcode 15+)

```bash
# iOS シミュレータ向けビルド (Debug)
./ios/build-app.sh sim

# 未署名 Release IPA をビルド -> ios/build/ElfHub.ipa
./ios/build-app.sh ipa

# オフライン検証テストを実行
python3 ios/Tests/check_marketing_version.py
python3 ios/Tests/test_lifecycle_patch.py
```

### Nintendo Switch (devkitA64 または Docker)

```bash
# ホスト単体テスト・厳格 C11 ゼロ警告チェック・リンク検証を実行
bash cmake/switch/test-switch-hub.sh

# ElfHub.nro + ai5win.nro + ai6win.nro をビルド＆パッケージ化 -> build/switch/ElfHub-Switch.zip
bash cmake/switch/build.sh
```

---

> **免責事項**：本リポジトリには著作権で保護されたゲームデータ・音声・CG・シナリオ等は一切含まれていません。ご自身で正規に入手された PC 版ゲームのデータをご利用ください。
