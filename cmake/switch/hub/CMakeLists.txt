if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  cmake_minimum_required(VERSION 3.18)
  project(ElfHub LANGUAGES C)
endif()

if(NOT NINTENDO_SWITCH AND NOT DEFINED ELFHUB_LINUX)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(ELFHUB_LINUX ON)
  endif()
endif()

if(NOT DEFINED ELFHUB_APP_VERSION OR ELFHUB_APP_VERSION STREQUAL "")
  if(DEFINED ELFHUB_VERSION AND NOT ELFHUB_VERSION STREQUAL "")
    set(ELFHUB_APP_VERSION "${ELFHUB_VERSION}")
  else()
    set(ELFHUB_APP_VERSION "1.1.27")
  endif()
endif()

find_package(Freetype REQUIRED)
find_package(PNG REQUIRED)
find_package(JPEG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
if(NOT TARGET LibArchive::LibArchive)
  find_package(LibArchive REQUIRED)
endif()

if(ELFHUB_LINUX)
  if(NOT TARGET SDL2::SDL2)
    find_package(SDL2 REQUIRED)
  endif()
  if(NOT TARGET CURL::libcurl)
    find_package(CURL REQUIRED)
  endif()
  find_package(Threads REQUIRED)
endif()

get_filename_component(repo_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(android_dir "${repo_root}/project/app/src/main")
set(kotlin_dir "${android_dir}/java/io/github/elfhub")
set(fonts_dir "${repo_root}/ai5_engine/ai5-sdl2/fonts")

if(TARGET elfhub_online_catalog AND DEFINED ELFHUB_ONLINE_CATALOG_DIR)
  set(_hub_catalog_dir "${ELFHUB_ONLINE_CATALOG_DIR}")
  set(_hub_catalog_src "")
else()
  set(online_catalog "${CMAKE_CURRENT_BINARY_DIR}/online_catalog.inc")
  add_custom_command(
    OUTPUT "${online_catalog}"
    COMMAND Python3::Interpreter "${CMAKE_CURRENT_LIST_DIR}/generate_online_catalog.py"
      "${repo_root}" "${online_catalog}"
    DEPENDS
      "${CMAKE_CURRENT_LIST_DIR}/generate_online_catalog.py"
      "${kotlin_dir}/GameCatalog.kt"
      "${kotlin_dir}/OnlineInstaller.kt"
    VERBATIM)
  set(_hub_catalog_dir "${CMAKE_CURRENT_BINARY_DIR}")
  set(_hub_catalog_src "${online_catalog}")
endif()

add_executable(ElfHub
  ../switch_crash.c
  ../picker_art.c
  app.c
  features.c
  hub_json.c
  fs_util.c
  model.c
  progress.c
  library.c
  details.c
  settings.c
  install_transaction.c
  local_import.c
  import_zip.c
  import_iso.c
  import_screen.c
  save_store.c
  save_manager.c
  webdav_sync.c
  webdav_screen.c
  mods_install.c
  mods_screen.c
  controller_profile.c
  controller_editor.c
  online_manifest.c
  online_download.c
  online_install.c
  online.c
  support_files.c
  support_text.c
  support_storage.c
  support_ui.c
  update_check.c
  update_screen.c
  ${_hub_catalog_src})

if(TARGET elfhub_online_catalog)
  add_dependencies(ElfHub elfhub_online_catalog)
endif()

if(ELFHUB_LINUX)
  target_sources(ElfHub PRIVATE platform_linux.c)
else()
  target_sources(ElfHub PRIVATE platform_switch.c)
endif()

target_include_directories(ElfHub PRIVATE
  "${CMAKE_CURRENT_LIST_DIR}"
  "${CMAKE_CURRENT_LIST_DIR}/.."
  "${_hub_catalog_dir}")

target_compile_options(ElfHub PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O3> -ffunction-sections -fdata-sections)
target_link_options(ElfHub PRIVATE -Wl,--gc-sections)
set_target_properties(ElfHub PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)

if(DEFINED ELFHUB_GIT_COMMIT AND NOT ELFHUB_GIT_COMMIT STREQUAL "")
  set(git_commit "${ELFHUB_GIT_COMMIT}")
  set(git_status 0)
else()
  execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${repo_root}"
    RESULT_VARIABLE git_status
    OUTPUT_VARIABLE git_commit
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
endif()
if(NOT git_status EQUAL 0 OR git_commit STREQUAL "")
  set(git_commit "unknown")
endif()

if(DEFINED ELFHUB_GIT_TIMESTAMP AND NOT ELFHUB_GIT_TIMESTAMP STREQUAL "")
  set(git_ts "${ELFHUB_GIT_TIMESTAMP}")
  set(git_ts_status 0)
else()
  execute_process(
    COMMAND git show -s --format=%cs HEAD
    WORKING_DIRECTORY "${repo_root}"
    RESULT_VARIABLE git_ts_status
    OUTPUT_VARIABLE git_ts
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
endif()
if(NOT git_ts_status EQUAL 0 OR git_ts STREQUAL "")
  set(git_ts "unknown")
endif()

target_compile_definitions(ElfHub PRIVATE
  _DEFAULT_SOURCE
  ELFHUB_HAS_CATALOG=1
  ELFHUB_APP_VERSION="${ELFHUB_APP_VERSION}"
  ELFHUB_VERSION="${ELFHUB_APP_VERSION}"
  ELFHUB_GIT_COMMIT="${git_commit}"
  ELFHUB_GIT_TIMESTAMP="${git_ts}")

include(../Artwork.cmake)

if(EXISTS "${repo_root}/docs/elfhub_icon_512.png")
  set(app_icon_png "${repo_root}/docs/elfhub_icon_512.png")
else()
  set(app_icon_png "${android_dir}/res/mipmap-xxxhdpi/ic_launcher.png")
endif()

function(elfhub_stage_support_docs out_dir)
  file(MAKE_DIRECTORY "${out_dir}")
  file(WRITE "${out_dir}/elfhub-notice.txt"
    "ElfHub for Nintendo Switch (v${ELFHUB_APP_VERSION})\n"
    "Repository: https://github.com/TomorrowX6/ElfHub\n"
    "Commit: ${git_commit} (${git_ts})\n\n"
    "Multi-NRO runtime package:\n"
    "  - ElfHub.nro: Native Switch Library Hub UI\n"
    "  - ai5win.nro: AI5WIN engine runtime (ai5-sdl2)\n"
    "  - ai6win.nro: AI6WIN engine runtime\n\n"
    "ElfHub uses Nintendo Switch Horizon OS shared fonts (via libnx pl service)\n"
    "alongside bundled Kosugi and DotGothic16 fonts for Japanese and Chinese text.\n")

  if(EXISTS "${repo_root}/ai5_engine/ai5-sdl2/LICENSE")
    configure_file("${repo_root}/ai5_engine/ai5-sdl2/LICENSE" "${out_dir}/ai5-sdl2.txt" COPYONLY)
  else()
    file(WRITE "${out_dir}/ai5-sdl2.txt" "AI5WIN (ai5-sdl2) is licensed under the GNU General Public License v2.0.\n")
  endif()

  if(EXISTS "${fonts_dir}/Kosugi-Regular.license")
    configure_file("${fonts_dir}/Kosugi-Regular.license" "${out_dir}/kosugi-font.txt" COPYONLY)
  else()
    file(WRITE "${out_dir}/kosugi-font.txt" "Kosugi font is licensed under the Apache License, Version 2.0.\n")
  endif()

  if(EXISTS "${fonts_dir}/DotGothic16-Regular.license")
    configure_file("${fonts_dir}/DotGothic16-Regular.license" "${out_dir}/dotgothic16-font.txt" COPYONLY)
  else()
    file(WRITE "${out_dir}/dotgothic16-font.txt" "DotGothic16 font is licensed under the SIL Open Font License 1.1.\n")
  endif()

  set(_tp_text
    "Third-Party Open-Source Components Bundled/Linked in ElfHub Switch\n"
    "==================================================================\n\n"
    "- devkitPro libnx (ISC License)\n"
    "- SDL2 (zlib License)\n"
    "- FreeType (FreeType License / GPLv2)\n"
    "- libpng (libpng License)\n"
    "- libjpeg-turbo (IJG / Modified BSD / zlib License)\n"
    "- libvorbis & libogg (BSD-3-Clause License)\n"
    "- libcurl (curl License, MIT-like)\n"
    "- mbedTLS (Apache-2.0 / GPL-2.0)\n"
    "- libarchive, bzip2, xz/liblzma, lz4, zstd, expat, zlib (BSD / MIT / Public Domain / zlib)\n\n"
    "Full license texts are available in the devkitPro portlibs distribution and upstream repositories.\n")
  string(CONCAT _tp_joined ${_tp_text})
  file(WRITE "${out_dir}/third-party.txt" "${_tp_joined}")
endfunction()

if(ELFHUB_LINUX)
  target_compile_definitions(ElfHub PRIVATE ELFHUB_LINUX=1 ELFHUB_HUB_APP=1)
  if(TARGET SDL2::SDL2)
    set(hub_sdl2_target SDL2::SDL2)
  else()
    target_include_directories(ElfHub PRIVATE ${SDL2_INCLUDE_DIRS})
    set(hub_sdl2_target ${SDL2_LIBRARIES})
  endif()
  target_link_libraries(ElfHub PRIVATE
    ${hub_sdl2_target}
    Freetype::Freetype
    PNG::PNG
    JPEG::JPEG
    CURL::libcurl
    LibArchive::LibArchive
    ZLIB::ZLIB
    Threads::Threads
    m)

  set(linux_assets "${CMAKE_CURRENT_BINARY_DIR}/share/elfhub")
  file(MAKE_DIRECTORY "${linux_assets}/fonts" "${linux_assets}/support")
  configure_file("${app_icon_png}" "${linux_assets}/elfhub.png" COPYONLY)
  elfhub_stage_support_docs("${linux_assets}/support")
  elfhub_switch_artwork(ElfHub "${linux_assets}")
else()
  target_compile_definitions(ElfHub PRIVATE ELFHUB_SWITCH=1 ELFHUB_SWITCH_HUB=1 ELFHUB_HUB_APP=1)

  if(DEFINED ENV{DEVKITPRO})
    if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include")
      target_include_directories(ElfHub PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include")
    endif()
    if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include/freetype2")
      target_include_directories(ElfHub PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include/freetype2")
    endif()
  endif()

  find_package(CURL QUIET)
  if(TARGET CURL::libcurl)
    set(_hub_curl CURL::libcurl)
  else()
    set(_hub_curl curl)
  endif()

  target_link_libraries(ElfHub PRIVATE
    Freetype::Freetype
    PNG::PNG
    JPEG::JPEG
    ${_hub_curl}
    LibArchive::LibArchive
    bz2
    lzma
    lz4
    zstd
    expat
    ZLIB::ZLIB
    m)

  foreach(_opt_lib harfbuzz brotlidec brotlicommon mbedtls mbedx509 mbedcrypto)
    find_library(_found_${_opt_lib} ${_opt_lib})
    if(_found_${_opt_lib})
      target_link_libraries(ElfHub PRIVATE "${_found_${_opt_lib}}")
    endif()
  endforeach()

  set(romfs "${CMAKE_CURRENT_BINARY_DIR}/romfs")
  file(MAKE_DIRECTORY "${romfs}/fonts" "${romfs}/support")

  set(kosugi_ttf "${fonts_dir}/Kosugi-Regular.ttf")
  set(dotgothic_ttf "${fonts_dir}/DotGothic16-Regular.ttf")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${kosugi_ttf}" "${dotgothic_ttf}")

  file(SIZE "${kosugi_ttf}" kosugi_size)
  file(ARCHIVE_CREATE OUTPUT "${romfs}/fonts/Kosugi-Regular.ttf.gz"
    PATHS "${kosugi_ttf}" FORMAT raw COMPRESSION GZip COMPRESSION_LEVEL 9)
  file(ARCHIVE_CREATE OUTPUT "${romfs}/fonts/DotGothic16-Regular.ttf.gz"
    PATHS "${dotgothic_ttf}" FORMAT raw COMPRESSION GZip COMPRESSION_LEVEL 9)
  target_compile_definitions(ElfHub PRIVATE ELFHUB_PICKER_COMPRESSED_FONT_SIZE=${kosugi_size})

  configure_file("${app_icon_png}" "${romfs}/elfhub.png" COPYONLY)
  elfhub_stage_support_docs("${romfs}/support")
  elfhub_switch_artwork(ElfHub "${romfs}")

  dkp_add_asset_target(ElfHub_romfs "${romfs}")
  dkp_track_assets(ElfHub_romfs FILES
    elfhub.png
    fonts/Kosugi-Regular.ttf.gz
    fonts/DotGothic16-Regular.ttf.gz
    support/elfhub-notice.txt
    support/ai5-sdl2.txt
    support/kosugi-font.txt
    support/dotgothic16-font.txt
    support/third-party.txt
    ${elfhub_artwork_assets})

  nx_generate_nacp(ElfHub.nacp
    NAME "ElfHub"
    AUTHOR "ElfHub"
    VERSION "${ELFHUB_APP_VERSION}")
  nx_create_nro(ElfHub ICON "${elfhub_nro_icon}" NACP ElfHub.nacp ROMFS ElfHub_romfs)

  if(DEFINED artifacts AND NOT artifacts STREQUAL "")
    add_custom_target(ElfHub_artifact ALL
      COMMAND ${CMAKE_COMMAND} -E make_directory "${artifacts}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/ElfHub.nro" "${artifacts}/ElfHub.nro"
      DEPENDS ElfHub_nro)
  endif()
endif()
