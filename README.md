<p align="center">
  <img src="docs/elfhub_icon_512.png" width="128" height="128" alt="ElfHub Icon" />
</p>

<h1 align="center">ElfHub</h1>

<p align="center">
  <b>跨平台原生双引擎启动器 — 畅玩 elf (エルフ) 全部 44 款经典 Windows 作品</b><br/>
  AI6WIN + AI5WIN / AIWIN 原生引擎 · AliceHub 风格界面 · Android / iOS / Nintendo Switch
</p>

<p align="center">
  <a href="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml"><img src="https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml/badge.svg" alt="Build" /></a>
  <a href="https://github.com/TomorrowX6/ElfHub/releases"><img src="https://img.shields.io/badge/Platform-Android%20%7C%20iOS%20%7C%20Switch-3DDC84.svg" alt="Android | iOS | Switch" /></a>
  <img src="https://img.shields.io/badge/QQ%20%E4%BA%A4%E6%B5%81%E7%BE%A4-383917628-12B7F5.svg" alt="QQ 交流群: 383917628" />
</p>

---

## 下载

前往 [最新 Release](https://github.com/TomorrowX6/ElfHub/releases/latest) 获取安装包（开发构建见 [Actions → Build ElfHub](https://github.com/TomorrowX6/ElfHub/actions/workflows/build.yml)）。[v1.1.26](https://github.com/TomorrowX6/ElfHub/releases/tag/v1.1.26) 安装包如下：

| 平台 | 系统要求 | 安装包 |
| :--- | :--- | :--- |
| **Android** | Android 8.0+ · `arm64-v8a` | [ElfHub-v1.1.26-arm64-v8a.apk](https://github.com/TomorrowX6/ElfHub/releases/download/v1.1.26/ElfHub-v1.1.26-arm64-v8a.apk) |
| **iOS** | iOS 15.0+ · `arm64`（未签名 IPA） | [ElfHub-v1.1.26-ios-unsigned.ipa](https://github.com/TomorrowX6/ElfHub/releases/download/v1.1.26/ElfHub-v1.1.26-ios-unsigned.ipa) |
| **Nintendo Switch** | Atmosphere / hbmenu（解压至 SD 卡根目录） | [ElfHub-v1.1.26-switch.zip](https://github.com/TomorrowX6/ElfHub/releases/download/v1.1.26/ElfHub-v1.1.26-switch.zip) |

## 核心特性

- **双原生 SDL2 引擎 (`arm64-v8a`)**
  - **AI6WIN 引擎 (`libai6_engine.so`)** — 游戏目录收录 [14 款 AI6WIN 作品](docs/elf_engine_audit.md#21-ai6win-titles-14-games)，包括《媚肉之香》及番外篇、《民工女友》《麻吕的患者是蓝领 1–3》《人间残渣》《河原崎家一族2》《光与影的传说》等：
    - 完整支持 `.arc` 归档、松散文件覆盖与 `xermaoarchive.bin` 汉化覆盖层
    - 支持 `.rmt`（含汉化 `RMT\0`）与 `.akb` 图像解码
    - 完整字节码 VM、FreeType2 中文渲染（CP936 / CP932 / UTF-8 自动检测）与 WAV / Ogg 混音
    - 内置 **DirectX MSZIP `.x` 模型 + `.3dm` 贴图 3D 洋馆漫游** 软光栅渲染器与小地图 HUD
    - 内置 **VSD MPEG-1 视频播放器**（`pl_mpeg`），兼容文本与二进制 `.mov` 索引
    - PC 兼容存档格式（`FLAG000..101`、`SaveData001..101.dat`、`Thm001..101`、`onemes.dat`）
  - **AI5WIN / AIWIN 引擎 (`libai5_engine.so`)** — 基于 `nunuhara/ai5-sdl2` + `libai5` 移植至 Android `arm64-v8a`，游戏目录收录 30 款 AI5WIN / AIWIN 作品（*YU-NO*、《同级生 1/2》《下级生》《下级生2》《遗作》《臭作》《鬼作》《爱姐妹》《河原崎家的一族》《野野村病院的人们》《花与蛇》等）：
    - 零外部 `iconv` / `libpng` / `SDL2_ttf` / `libsndfile` 动态库依赖
    - 内置 CP932 / CP936 / UTF-8 编码自动探测、FreeType2 描边字体层与 WAV / Ogg / MP3 (`dr_mp3`) 音频混音
- **AliceHub 风格纯原生安卓 UI**
  - 完整收录 **44 款 elf 游戏目录** 与精简 WebP 封面，支持按引擎筛选（全部 / 已安装 / AI6WIN / AI5WIN）、收藏、搜索与排序
  - 内置原生 `libarchive_jni.so` 与 ISO9660 解析器，支持 **ZIP / RAR / 7z / ISO / MDF / BIN+CUE / 本地文件夹** 导入及**在线下载**（支持并发下载、断点续传与 SHA-256 校验），自动识别引擎、标题与中文汉化补丁
  - 浅色 / 深色 / 自定义调色板主题、中/日/英三语界面、存档管理（ZIP 备份恢复）、MOD/补丁无损管理（`.elfhub_backup/`）
  - 局内悬浮快捷菜单（快进、自动、回看、快存/快读、1x–4x 倍速、截图、返回标题）与可编辑虚拟手柄（含 **3D 探索方向键预设**）及蓝牙/USB 手柄支持

## 目录结构

| 路径 | 说明 |
|---|---|
| `engine/` | AI6WIN C11 SDL2 原生引擎 (`libai6_engine.so`) 与 Linux 无头自测工具 |
| `ai5_engine/` | AI5WIN / AIWIN Android 移植版 (`libai5_engine.so`) |
| `archive_jni/` | `libarchive` JNI 压缩包解压模块 (`libarchive_jni.so`) |
| `project/` | Android Gradle 工程 (`io.github.elfhub`) |
| `docs/elf_engine_audit.md` | 44 款 elf 作品引擎分类、分辨率与特征检测审计报告 |
| `CMakeLists.txt` & `build-shared-libs.sh` | Android `arm64-v8a` 全依赖交叉编译脚本 |

## 从源码构建

```bash
# 1. 交叉编译全部 Android arm64-v8a 原生库（首次自动编译 SDL2/FreeType2/Vorbis/libarchive）
chmod +x build-shared-libs.sh
./build-shared-libs.sh

# 2. 打包 Android APK
cd project
./gradlew assembleDebug assembleRelease
```

APK 输出位置：
- `project/app/build/outputs/apk/release/app-release.apk`
- `project/app/build/outputs/apk/debug/app-debug.apk`

> **免责声明**：本仓库不包含任何受版权保护的游戏本体、语音、CG 或剧本资源；请在应用内导入您合法拥有的正版 PC 游戏目录或压缩包。
