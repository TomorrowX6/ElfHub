<div align="center">
  <img src="docs/elfhub_icon_512.png" width="112" height="112" alt="ElfHub Icon" />
  <h1>ElfHub</h1>
  <p><strong>跨平台原生双引擎启动器 — 畅玩 elf (エルフ) 全部 44 款经典 Windows 作品</strong></p>
  <p>
    <a href="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml"><img src="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml/badge.svg" alt="Build" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases"><img src="https://img.shields.io/github/downloads/TomorrowX6/ElfHub/total" alt="GitHub Downloads" /></a>
    <img src="https://img.shields.io/badge/QQ%20%E4%BA%A4%E6%B5%81%E7%BE%A4-383917628-12B7F5.svg" alt="QQ 交流群: 383917628" />
    <br />
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Android%20%28arm64--v8a%29-3DDC84.svg" alt="Android arm64-v8a" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-iOS%2015%2B%20%28arm64%29-007AFF.svg" alt="iOS 15+" /></a>
    <a href="https://github.com/TomorrowX6/ElfHub/releases/latest"><img src="https://img.shields.io/badge/Platform-Nintendo%20Switch-E60012.svg" alt="Nintendo Switch Homebrew" /></a>
  </p>
  <p><strong>简体中文</strong> | <a href="README.en.md"><strong>English</strong></a> | <a href="README.ja.md"><strong>日本語</strong></a></p>
</div>

---

**ElfHub** 是在 **Android、iOS / iPadOS 与 Nintendo Switch** 上原生运行 elf (エルフ) **AI6WIN** 与 **AI5WIN / AIWIN** 作品的开源跨平台启动器。基于原生 C/SDL2 与 FreeType2 执行，无需 Wine、Winlator 或 x86 转译，并采用统一的 AliceHub 风格多语言界面（简体中文 / 日本語 / English）。**应用不包含任何游戏本体**，请自行导入您合法取得的游戏文件。

## 核心特性

- **双原生 SDL2 引擎（完整收录 44 款 elf 作品目录）**
  - **AI6WIN 原生引擎 (`engine/`)**：收录 [14 款 AI6WIN 作品](docs/elf_engine_audit.md#21-ai6win-titles-14-games)（《媚肉之香》及番外篇、《民工女友》《麻吕的患者是蓝领 1–3》《人间残渣》《河原崎家一族 2》《光与影的传说》等），支持 `.arc` 归档与松散覆盖、`xermaoarchive.bin` 汉化覆盖层、`.rmt` / `.akb` 图像、CP936 / CP932 / UTF-8 自动检测、DirectX MSZIP `.x` + `.3dm` 3D 洋馆软光栅漫游与小地图、VSD MPEG-1 (`pl_mpeg`) 视频播放及 Windows PC 兼容存档（`FLAG000..101`、`SaveData001..101.dat`、`Thm001..101`、`onemes.dat`）。
  - **AI5WIN / AIWIN 原生引擎 (`ai5_engine/`)**：基于 `nunuhara/ai5-sdl2` + `libai5` 深度移植，收录 30 款经典作品（*YU-NO*、《同级生 1/2》《下级生 1/2》《遗作》《臭作》《鬼作》《爱姐妹》《河原崎家的一族》《野野村病院的人们》《花与蛇》等），零外部动态库依赖，支持 CP932 / CP936 / UTF-8 自动探测、FreeType2 描边字体与 WAV / Ogg / MP3 混音。
- **多格式导入、自定义存储与在线安装**
  - 内置 `libarchive` 与 ISO9660 解析器，支持 **本地文件夹、ZIP / RAR / 7z / TAR 压缩包及 ISO / MDF / BIN+CUE 光盘镜像**，自动修复 Shift-JIS / GBK 乱码文件名并识别引擎、标题与汉化补丁。
  - **自定义存储与外置目录（Android）**：支持切换至共享存储与自定义公共目录，支持直接关联外置文件夹 / SD 卡免拷贝运行；iOS 支持「文件」App / Finder 文件共享；Switch 支持直接浏览 SD 卡导入。
  - **可选在线安装**（全端默认关闭，需阅读免责声明后手动开启）：支持断点续传、ETag 校验、SHA-256 完整性校验，iOS 端提供后台下载保活保护。
- **跨平台存档管理与 WebDAV 云同步**
  - 按游戏独立隔离 PC 兼容格式存档，支持本地快照备份、一键恢复与删除二次确认。
  - **跨平台存档 ZIP 互通**：Android、iOS 与 Nintendo Switch 均支持标准 ZIP 存档导出与导入，三端可直接无缝转移存档。
  - **WebDAV 云同步**：全端（Android / iOS / Switch）支持 WebDAV 自动同步（启动前拉取、退出后上传）与手动同步。
- **四轨独立音频混音器 & 局内 AI 实时翻译**
  - **独立音频混音器**：全端游戏内快捷菜单均提供 **主音量 (Master) / 背景音乐 (BGM) / 音效 (SE) / 语音 (Voice)** 四轨独立滑块（0%–100%）与单轨静音开关，设置跨会话持久化并在启动游戏时自动生效。
  - **局内 AI 实时翻译（Android）**：内置悬浮翻译层与本地翻译缓存，兼容 OpenAI / DeepSeek / Claude / Gemini / Ollama 等 OpenAI-compatible 接口。
- **无损 MOD / 汉化补丁与操控体验**
  - 覆盖前自动备份至 `.elfhub_backup/`，支持本地/在线汉化补丁一键安装与无损还原。
  - 可视化虚拟按键编辑器，支持 **ABXY (Xbox) / BAYX (任天堂)** 虚拟按键布局切换、蓝牙 / USB / Joy-Con / Pro 手柄映射与震动反馈、可开关的**一键纯净悬浮截图按钮**（iOS 支持同时保存至系统相册）、**游戏时屏幕常亮**、收藏筛选（全部 / 收藏 / 已安装）、自定义字体与浅色 / 深色 / 多强调色板主题；Switch 端支持 **VSync（自动 / 开 / 关）** 与 **目标帧率（自动 / 30 / 60 FPS）** 设置。
- **多源在线更新与完整校验**
  - 支持 GitHub Releases 与自建镜像站 `elf.000.moe` 双源自动检测更新，支持 `SHA256SUMS.txt` 校验、Markdown 更新日志排版，Android 支持应用内下载更新与 F-Droid 源，iOS 支持 SideStore / AltStore 深度链接与 IPA 校验下载，Switch 支持 3 个 NRO 原子自更新与回滚保护。

## 下载与软件源

前往 [最新 Release](https://github.com/TomorrowX6/ElfHub/releases/latest) 获取安装包（开发构建见 [Actions → Build ElfHub](https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml)）：

| 平台 | 系统要求 | 安装包 | 在线更新镜像 / 软件源 |
| :--- | :--- | :--- | :--- |
| **Android** | Android 8.0+ · `arm64-v8a` | `ElfHub-*-arm64-v8a.apk` | F-Droid 源：`https://elf.000.moe/store/files/fdroid/repo` |
| **iOS / iPadOS** | iOS 15.0+ · `arm64` | `ElfHub-*-ios-unsigned.ipa`（未签名） | SideStore / AltStore 源：`https://elf.000.moe/store/files/altstore/source.json` |
| **Nintendo Switch** | Atmosphere / hbmenu（Title Takeover 完整内存模式） | `ElfHub-*-switch.zip`（3 个 NRO） | Switch 镜像：`https://elf.000.moe/store/files/switch/latest.json` |

## 安装与使用指南

> **在线下载**在全平台默认关闭，可在「设置」中阅读并同意使用条款后启用。点击下方展开对应平台的详细说明：

<details>
<summary><strong>Android 安装与使用指南</strong></summary>

1. **安装应用**：从 [最新 Release](https://github.com/TomorrowX6/ElfHub/releases/latest) 下载 `ElfHub-*-arm64-v8a.apk` 安装，或在 F-Droid 中添加仓库 `https://elf.000.moe/store/files/fdroid/repo` 自动获取更新。
2. **自定义存储（可选）**：在「设置 → 存储位置」中可切换至共享存储并选择自定义公共目录，或使用「关联外部目录」直接加载手机/SD 卡中已有的游戏文件夹。
3. **导入与游玩**：点击主页 **`+`** 导入本地文件夹、ZIP/RAR/7z/ISO/MDF 压缩包或镜像；游戏内点击悬浮菜单可调节倍速、快进/自动、四轨音频混音器、AI 实时翻译、悬浮纯净截图、虚拟手柄（支持 ABXY / BAYX 切换）及保持屏幕常亮。
4. **存档与同步**：在游戏详情页「存档管理」中可创建本地备份、导出/导入跨平台存档 ZIP，或在设置中配置 WebDAV 实现多端自动云同步。

</details>

<details>
<summary><strong>iOS / iPadOS 安装与使用指南</strong></summary>

1. **侧载安装（任选一种）**：
   - **SideStore / AltStore（推荐）**：添加软件源 `https://elf.000.moe/store/files/altstore/source.json`（也可在应用更新弹窗中点击「在 SideStore / AltStore 中更新」一键拉取）。
   - **手动签名**：下载 `ElfHub-*-ios-unsigned.ipa`，使用 TrollStore、Sideloadly 或个人证书签名安装（个人 Apple ID 需在「设置 → 通用 → VPN 与设备管理」中信任证书，iOS 16+ 需开启开发者模式）。
2. **导入游戏**：在 ElfHub 内点击 **`+`** 选择本地文件夹或压缩包/镜像，或通过系统「文件」App / Finder 将游戏放入 `我的 iPhone/iPad → ElfHub → Games`。
3. **局内工具与操控**：拖动顶部悬浮 `•••` 按钮打开游戏菜单，支持快进、自动、倍速、四轨独立音频混音器、保持屏幕常亮、悬浮一键纯净截图按钮（可选同步保存到系统相册）、虚拟按键（支持 **ABXY / BAYX** 切换）与蓝牙 / MFi 手柄震动；在线下载时内置后台保活保护。
4. **存档互通**：存档位于 `Documents/Saves`，支持跨平台 ZIP 导出/导入与 WebDAV 云同步。

</details>

<details>
<summary><strong>Nintendo Switch (Homebrew) 安装与使用指南</strong></summary>

1. **安装 NRO**：下载 `ElfHub-*-switch.zip`，将压缩包内的 **`ElfHub.nro`、`ai5win.nro`、`ai6win.nro`** 全部解压至 SD 卡 `/switch/` 目录。
2. **完整内存模式启动**：在 Switch 主界面**按住 R 键启动任意已安装的游戏**进入 Title Takeover 完整内存模式（避免使用相册 Applet 模式导致内存不足），再运行 **ElfHub**。
3. **导入与管理游戏**：
   - 在设置中使用内置导入器浏览 SD 卡导入文件夹、压缩包或 ISO 镜像，或直接将游戏拷贝至 `/switch/elfhub/<ai5win|ai6win>/games/<游戏名>/`。
   - 主页按 **`-` / `ZR`** 切换 **全部 / 收藏 / 已安装** 筛选，按 **`ZL`**（或在详情页）收藏游戏；按 **`X`** 搜索，按 **`Y`** 进入设置（支持 **VSync**、**目标帧率 30/60 FPS**、WebDAV、手柄配置与一键 3-NRO 自更新）。
   - 在详情页「存档管理」中支持本地备份/恢复、带二次确认的备份删除，以及与 Android / iOS 互通的 **存档 ZIP 导出与导入**（位于 `/switch/elfhub/exports/`）。
4. **游戏内快捷菜单**：游玩时同时按 **`L + R`**（单边 Joy-Con 按 **`SL + SR`**）呼出快捷菜单，支持截图、快进/自动、倍速、**音频混音器（Master / BGM / SE / Voice 5% 步进与单轨静音）** 及安全返回 ElfHub。

</details>

## 目录结构

| 路径 | 说明 |
| :--- | :--- |
| `engine/` | AI6WIN C11 SDL2 原生引擎（`libai6_engine`）与主机测试工具 |
| `ai5_engine/` | AI5WIN / AIWIN 移植版引擎（基于 `ai5-sdl2` + `libai5`，含跨平台音频混音钩子） |
| `archive_jni/` | Android `libarchive` JNI 压缩包解压模块 |
| `project/` | Android Gradle 工程（`io.github.elfhub`，含 WebDAV、AI 翻译、自定义存储与更新器） |
| `ios/` | iOS 15+ SwiftUI + Objective-C 原生工程（XcodeGen `project.yml`、隔离引擎静态库与宿主机测试） |
| `cmake/switch/` | Nintendo Switch 多 NRO 工程（`ElfHub.nro` + `ai5win.nro` + `ai6win.nro` 与宿主机测试套件） |
| `scripts/` | 自建软件源镜像构建与 R2 发布脚本（`elf.000.moe`） |
| `docs/elf_engine_audit.md` | 44 款 elf 作品引擎分类、分辨率与特征检测审计报告 |
| `CMakeLists.txt` & `build-shared-libs.sh` | Android `arm64-v8a` 全依赖交叉编译脚本 |

## 从源码构建

### Android (`arm64-v8a`)

```bash
# 1. 交叉编译全部 Android arm64-v8a 原生库（首次自动编译 SDL2/FreeType2/Vorbis/libarchive）
chmod +x build-shared-libs.sh
./build-shared-libs.sh

# 2. 构建 APK
cd project
./gradlew assembleDebug assembleRelease
```

### iOS (`arm64`, macOS + Xcode 15+)

```bash
# 构建 iOS 模拟器版本 (Debug)
./ios/build-app.sh sim

# 构建未签名 Release IPA -> ios/build/ElfHub.ipa
./ios/build-app.sh ipa

# 运行离线校验测试
python3 ios/Tests/check_marketing_version.py
python3 ios/Tests/test_lifecycle_patch.py
```

### Nintendo Switch (devkitA64 或 Docker)

```bash
# 运行全部 Switch 宿主机单元测试、C11 零警告编译检查与链接校验
bash cmake/switch/test-switch-hub.sh

# 构建并打包 ElfHub.nro + ai5win.nro + ai6win.nro -> build/switch/ElfHub-Switch.zip
bash cmake/switch/build.sh
```

---

> **免责声明**：本仓库不包含任何受版权保护的游戏本体、语音、CG 或剧本资源；请在应用内导入您合法拥有的正版 PC 游戏目录、压缩包或镜像。
