cmake_minimum_required(VERSION 3.18)
project(ai5_engine C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

option(ELFHUB_IOS "Build static library for iOS" OFF)
option(ELFHUB_SWITCH "Build static library for Nintendo Switch" OFF)

# Generate version.h from ai5-sdl2 git tag / commit
if(ELFHUB_IOS)
    set(AI5_VCS_TAG "elfhub-ios")
elseif(ELFHUB_SWITCH)
    set(AI5_VCS_TAG "elfhub-switch")
else()
    set(AI5_VCS_TAG "elfhub-android")
endif()
find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ai5-sdl2/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" describe --always --tags
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/ai5-sdl2"
        OUTPUT_VARIABLE _git_tag
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(_git_tag)
        set(AI5_VCS_TAG "${_git_tag}-elfhub")
    endif()
endif()
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/version.h"
    "#define AI5_SDL2_VERSION \"${AI5_VCS_TAG}\"\n")

set(AI5_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/ai5-sdl2")
set(LIBAI5_DIR "${AI5_SRC_DIR}/subprojects/libai5")
set(NULIB_DIR "${LIBAI5_DIR}/nulib")
set(COMPAT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/compat")

set(NULIB_SOURCES
    "${NULIB_DIR}/src/buffer.c"
    "${NULIB_DIR}/src/command.c"
    "${NULIB_DIR}/src/file.c"
    "${NULIB_DIR}/src/hashset.c"
    "${NULIB_DIR}/src/port.c"
    "${NULIB_DIR}/src/sds.c"
    "${NULIB_DIR}/src/system.c"
)

set(LIBAI5_SOURCES
    "${LIBAI5_DIR}/src/a6.c"
    "${LIBAI5_DIR}/src/anim.c"
    "${LIBAI5_DIR}/src/arc/open.c"
    "${LIBAI5_DIR}/src/ccd.c"
    "${LIBAI5_DIR}/src/cg/akb.c"
    "${LIBAI5_DIR}/src/cg/cg.c"
    "${LIBAI5_DIR}/src/cg/gp4.c"
    "${LIBAI5_DIR}/src/cg/gp8.c"
    "${LIBAI5_DIR}/src/cg/gpr.c"
    "${LIBAI5_DIR}/src/cg/gpx.c"
    "${LIBAI5_DIR}/src/cg/g16_24_32.c"
    "${LIBAI5_DIR}/src/cg/gcc.c"
    "${LIBAI5_DIR}/src/cg/mmo.c"
    "${LIBAI5_DIR}/src/game.c"
    "${LIBAI5_DIR}/src/lzss.c"
    "${LIBAI5_DIR}/src/mes/codes.c"
    "${LIBAI5_DIR}/src/mes/parse.c"
    "${LIBAI5_DIR}/src/mes/parse_aiw.c"
    "${LIBAI5_DIR}/src/mes/print.c"
    "${LIBAI5_DIR}/src/mes/print_aiw.c"
    "${LIBAI5_DIR}/src/mes/system.c"
)

set(AI5_SDL2_SOURCES
    "${AI5_SRC_DIR}/src/dk4_map.c"
    "${AI5_SRC_DIR}/src/dk4_scene.c"
    "${AI5_SRC_DIR}/src/dk4_render.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/../engine/ai6_xmesh.c"
    "${AI5_SRC_DIR}/src/aishimai.c"
    "${AI5_SRC_DIR}/src/aiwin_modern.c"
    "${AI5_SRC_DIR}/src/anim.c"
    "${AI5_SRC_DIR}/src/asset.c"
    "${AI5_SRC_DIR}/src/audio.c"
    "${AI5_SRC_DIR}/src/audio_mixer.c"
    "${AI5_SRC_DIR}/src/backlog.c"
    "${AI5_SRC_DIR}/src/beyond.c"
    "${AI5_SRC_DIR}/src/classics.c"
    "${AI5_SRC_DIR}/src/cmdline.c"
    "${AI5_SRC_DIR}/src/cursor.c"
    "${AI5_SRC_DIR}/src/datsuijan2.c"
    "${AI5_SRC_DIR}/src/datsuijan3.c"
    "${AI5_SRC_DIR}/src/datsuijan3_mj.c"
    "${AI5_SRC_DIR}/src/debug.c"
    "${AI5_SRC_DIR}/src/doukyuusei.c"
    "${AI5_SRC_DIR}/src/doukyuusei_2008.c"
    "${AI5_SRC_DIR}/src/doukyuusei2.c"
    "${AI5_SRC_DIR}/src/dungeon.c"
    "${AI5_SRC_DIR}/src/effect.c"
    "${AI5_SRC_DIR}/src/gfx.c"
    "${AI5_SRC_DIR}/src/ini.c"
    "${AI5_SRC_DIR}/src/input.c"
    "${AI5_SRC_DIR}/src/isaku/isaku.c"
    "${AI5_SRC_DIR}/src/isaku/item_window.c"
    "${AI5_SRC_DIR}/src/kakyuusei.c"
    "${AI5_SRC_DIR}/src/main.c"
    "${AI5_SRC_DIR}/src/map.c"
    "${AI5_SRC_DIR}/src/menu.c"
    "${AI5_SRC_DIR}/src/popup_menu.c"
    "${AI5_SRC_DIR}/src/refrain_blue.c"
    "${AI5_SRC_DIR}/src/savedata.c"
    "${AI5_SRC_DIR}/src/shangrlia.c"
    "${AI5_SRC_DIR}/src/shuusaku/menu.c"
    "${AI5_SRC_DIR}/src/shuusaku/name.c"
    "${AI5_SRC_DIR}/src/shuusaku/schedule.c"
    "${AI5_SRC_DIR}/src/shuusaku/schedule_data.c"
    "${AI5_SRC_DIR}/src/shuusaku/shuusaku.c"
    "${AI5_SRC_DIR}/src/shuusaku/status.c"
    "${AI5_SRC_DIR}/src/shuusaku/view.c"
    "${AI5_SRC_DIR}/src/sys.c"
    "${AI5_SRC_DIR}/src/text.c"
    "${AI5_SRC_DIR}/src/texthook.c"
    "${AI5_SRC_DIR}/src/vm.c"
    "${AI5_SRC_DIR}/src/yuno.c"
)

set(COMPAT_SOURCES
    "${COMPAT_DIR}/ai5_encoding.c"
    "${COMPAT_DIR}/ai5_secdic.c"
    "${COMPAT_DIR}/ai5_android_jni.c"
    "${COMPAT_DIR}/ai5_ai_translate.c"
    "${COMPAT_DIR}/sdl_ttf_ft.c"
    "${COMPAT_DIR}/sndfile_shim.c"
    "${COMPAT_DIR}/cg_png_zlib.c"
    "${COMPAT_DIR}/font_tahoma_embed.c"
)

set(ALL_SOURCES
    ${NULIB_SOURCES}
    ${LIBAI5_SOURCES}
    ${AI5_SDL2_SOURCES}
    ${COMPAT_SOURCES}
)

if(ANDROID)
    set(AI5_STAGE_DIR ""
        CACHE PATH "Prebuilt Android arm64-v8a dependency stage directory")
    if(NOT AI5_STAGE_DIR AND STAGE_DIR)
        set(AI5_STAGE_DIR "${STAGE_DIR}")
    endif()
    if(NOT AI5_STAGE_DIR)
        message(FATAL_ERROR "AI5_STAGE_DIR (or STAGE_DIR) must point to Android stage dir with include/ and lib/")
    endif()

    add_library(ai5_engine SHARED ${ALL_SOURCES})

    target_include_directories(ai5_engine PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${COMPAT_DIR}"
        "${AI5_SRC_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
        "${LIBAI5_DIR}/include"
        "${NULIB_DIR}/include"
        "${AI5_STAGE_DIR}/include"
        "${AI5_STAGE_DIR}/include/SDL2"
        "${AI5_STAGE_DIR}/include/freetype2"
    )

    target_compile_definitions(ai5_engine PRIVATE
        _DEFAULT_SOURCE
        EMBED_TAHOMA
        AI5_DATA_DIR="."
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
    )

    target_compile_options(ai5_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -fPIC
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-format
    )

    target_link_options(ai5_engine PRIVATE
        -Wl,--no-undefined
        -Wl,-z,max-page-size=16384
    )

    target_link_libraries(ai5_engine PRIVATE
        "${AI5_STAGE_DIR}/lib/libSDL2.so"
        "${AI5_STAGE_DIR}/lib/libfreetype.a"
        "${AI5_STAGE_DIR}/lib/libvorbisfile.a"
        "${AI5_STAGE_DIR}/lib/libvorbis.a"
        "${AI5_STAGE_DIR}/lib/libogg.a"
        z
        m
        log
        android
        GLESv2
    )
elseif(ELFHUB_IOS)
    set(STAGE_DIR "" CACHE PATH "Prebuilt iOS dependency stage directory")
    if(NOT STAGE_DIR)
        message(FATAL_ERROR "STAGE_DIR must point to iOS stage dir with include/ and lib/")
    endif()

    add_library(ai5_engine STATIC ${ALL_SOURCES})

    target_include_directories(ai5_engine PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${COMPAT_DIR}"
        "${AI5_SRC_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
        "${LIBAI5_DIR}/include"
        "${NULIB_DIR}/include"
        "${STAGE_DIR}/include"
        "${STAGE_DIR}/include/SDL2"
        "${STAGE_DIR}/include/freetype2"
    )

    target_compile_definitions(ai5_engine PRIVATE
        _DEFAULT_SOURCE
        EMBED_TAHOMA
        AI5_DATA_DIR="."
        ELFHUB_IOS=1
        AI5_EMBEDDED=1
        SDL_MAIN_HANDLED
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
    )

    target_compile_options(ai5_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -fno-common
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-format
    )

    install(TARGETS ai5_engine ARCHIVE DESTINATION lib)
elseif(ELFHUB_SWITCH)
    find_package(SDL2 REQUIRED)
    find_package(Freetype REQUIRED)
    find_package(ZLIB REQUIRED)
    find_path(VORBIS_INCLUDE_DIR vorbis/vorbisfile.h)
    find_library(VORBISFILE_LIB vorbisfile)
    find_library(VORBIS_LIB vorbis)
    find_library(OGG_LIB ogg)

    add_library(ai5_engine STATIC ${ALL_SOURCES})

    target_include_directories(ai5_engine PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${COMPAT_DIR}"
        "${AI5_SRC_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
        "${LIBAI5_DIR}/include"
        "${NULIB_DIR}/include"
    )
    if(VORBIS_INCLUDE_DIR)
        target_include_directories(ai5_engine PRIVATE "${VORBIS_INCLUDE_DIR}")
    endif()
    if(DEFINED ENV{DEVKITPRO})
        if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include")
            target_include_directories(ai5_engine PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include")
        endif()
        if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include/SDL2")
            target_include_directories(ai5_engine PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include/SDL2")
        endif()
    endif()

    target_compile_definitions(ai5_engine PRIVATE
        _DEFAULT_SOURCE
        EMBED_TAHOMA
        AI5_DATA_DIR="."
        ELFHUB_SWITCH=1
        AI5_EMBEDDED=1
        SDL_MAIN_HANDLED
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
    )

    target_compile_options(ai5_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-format
    )

    if(TARGET SDL2::SDL2)
        set(_ai5_switch_sdl2 SDL2::SDL2)
    elseif(TARGET SDL2::SDL2-static)
        set(_ai5_switch_sdl2 SDL2::SDL2-static)
    else()
        set(_ai5_switch_sdl2 ${SDL2_LIBRARIES})
        target_include_directories(ai5_engine PRIVATE ${SDL2_INCLUDE_DIRS})
    endif()

    if(VORBISFILE_LIB)
        set(_ai5_switch_vorbisfile "${VORBISFILE_LIB}")
    else()
        set(_ai5_switch_vorbisfile vorbisfile)
    endif()
    if(VORBIS_LIB)
        set(_ai5_switch_vorbis "${VORBIS_LIB}")
    else()
        set(_ai5_switch_vorbis vorbis)
    endif()
    if(OGG_LIB)
        set(_ai5_switch_ogg "${OGG_LIB}")
    else()
        set(_ai5_switch_ogg ogg)
    endif()

    target_link_libraries(ai5_engine PUBLIC
        ${_ai5_switch_sdl2}
        Freetype::Freetype
        ${_ai5_switch_vorbisfile}
        ${_ai5_switch_vorbis}
        ${_ai5_switch_ogg}
        ZLIB::ZLIB
        m
    )

    install(TARGETS ai5_engine ARCHIVE DESTINATION lib)
else()
    include(CTest)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED sdl2)
    pkg_check_modules(FREETYPE REQUIRED freetype2)
    pkg_check_modules(VORBISFILE REQUIRED vorbisfile)
    pkg_check_modules(VORBIS REQUIRED vorbis)
    pkg_check_modules(OGG REQUIRED ogg)
    pkg_check_modules(VORBISENC QUIET vorbisenc)
    find_package(ZLIB REQUIRED)
    find_package(Threads REQUIRED)

    set(HOST_SHARED_SOURCES ${ALL_SOURCES})
    set(HOST_WB_SOURCES
        "${AI5_SRC_DIR}/src/aishimai.c"
        "${AI5_SRC_DIR}/src/datsuijan3.c"
        "${AI5_SRC_DIR}/src/debug.c"
        "${AI5_SRC_DIR}/src/main.c"
        "${AI5_SRC_DIR}/src/map.c"
    )
    list(REMOVE_ITEM HOST_SHARED_SOURCES ${HOST_WB_SOURCES})

    add_library(ai5_engine_host_objs OBJECT ${HOST_SHARED_SOURCES})
    target_include_directories(ai5_engine_host_objs PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${COMPAT_DIR}"
        "${AI5_SRC_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
        "${LIBAI5_DIR}/include"
        "${NULIB_DIR}/include"
        ${SDL2_INCLUDE_DIRS}
        ${FREETYPE_INCLUDE_DIRS}
        ${VORBISFILE_INCLUDE_DIRS}
        ${VORBIS_INCLUDE_DIRS}
        ${OGG_INCLUDE_DIRS}
    )
    target_compile_definitions(ai5_engine_host_objs PRIVATE
        _DEFAULT_SOURCE
        EMBED_TAHOMA
        AI5_DATA_DIR="${AI5_SRC_DIR}"
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
    )
    target_compile_options(ai5_engine_host_objs PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-format
    )

    add_executable(ai5_engine_host
        $<TARGET_OBJECTS:ai5_engine_host_objs>
        ${HOST_WB_SOURCES}
    )

    target_include_directories(ai5_engine_host PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${COMPAT_DIR}"
        "${AI5_SRC_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
        "${LIBAI5_DIR}/include"
        "${NULIB_DIR}/include"
        ${SDL2_INCLUDE_DIRS}
        ${FREETYPE_INCLUDE_DIRS}
        ${VORBISFILE_INCLUDE_DIRS}
        ${VORBIS_INCLUDE_DIRS}
        ${OGG_INCLUDE_DIRS}
    )

    target_compile_definitions(ai5_engine_host PRIVATE
        _DEFAULT_SOURCE
        EMBED_TAHOMA
        AI5_DATA_DIR="${AI5_SRC_DIR}"
        $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
    )

    target_compile_options(ai5_engine_host PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wno-unused-parameter
        -Wno-sign-compare
        -Wno-format
    )

    target_link_libraries(ai5_engine_host PRIVATE
        ${SDL2_LIBRARIES}
        ${FREETYPE_LIBRARIES}
        ${VORBISFILE_LIBRARIES}
        ${VORBIS_LIBRARIES}
        ${OGG_LIBRARIES}
        ZLIB::ZLIB
        Threads::Threads
        m
    )

    if(BUILD_TESTING)
        add_executable(ai5_audit_test
            $<TARGET_OBJECTS:ai5_engine_host_objs>
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_audit_fixes.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_wb_aishimai.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_wb_datsuijan3.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_wb_debug.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_wb_main.c"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ai5_wb_map.c"
        )
        target_include_directories(ai5_audit_test PRIVATE
            "${CMAKE_CURRENT_BINARY_DIR}"
            "${COMPAT_DIR}"
            "${AI5_SRC_DIR}/include"
            "${CMAKE_CURRENT_SOURCE_DIR}/../engine"
            "${LIBAI5_DIR}/include"
            "${NULIB_DIR}/include"
            ${SDL2_INCLUDE_DIRS}
            ${FREETYPE_INCLUDE_DIRS}
            ${VORBISFILE_INCLUDE_DIRS}
            ${VORBIS_INCLUDE_DIRS}
            ${OGG_INCLUDE_DIRS}
        )
        target_compile_definitions(ai5_audit_test PRIVATE
            _DEFAULT_SOURCE
            EMBED_TAHOMA
            AI5_DATA_DIR="${AI5_SRC_DIR}"
            $<$<OR:$<CONFIG:Release>,$<CONFIG:RelWithDebInfo>,$<CONFIG:MinSizeRel>>:NDEBUG>
        )
        target_compile_options(ai5_audit_test PRIVATE
            $<$<NOT:$<CONFIG:Debug>>:-O3>
            -ffunction-sections
            -fdata-sections
            -Wno-unused-parameter
            -Wno-sign-compare
            -Wno-format
        )
        target_link_libraries(ai5_audit_test PRIVATE
            ${SDL2_LIBRARIES}
            ${FREETYPE_LIBRARIES}
            ${VORBISFILE_LIBRARIES}
            ${VORBIS_LIBRARIES}
            ${OGG_LIBRARIES}
            ZLIB::ZLIB
            Threads::Threads
            m
        )
        if(VORBISENC_FOUND)
            target_compile_definitions(ai5_audit_test PRIVATE AI5_HAVE_VORBISENC=1)
            target_include_directories(ai5_audit_test PRIVATE ${VORBISENC_INCLUDE_DIRS})
            target_link_libraries(ai5_audit_test PRIVATE ${VORBISENC_LIBRARIES})
        endif()
        add_test(NAME ai5_audit_test COMMAND ai5_audit_test)
    endif()
endif()
