cmake_minimum_required(VERSION 3.16)
project(ai6_engine C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(CORE_SOURCES
    ai6_lzss.c
    ai6_arc.c
    ai6_mb4.c
    ai6_rmt.c
    ai6_area.c
    ai6_ax.c
    ai6_mov.c
    ai6_vm.c
    ai6_encoding.c
    ai6_ai_translate.c
    ai6_font.c
    ai6_audio.c
    ai6_save.c
    ai6_xmesh.c
    ai6_3dmap.c
    ai6_runtime.c
    ai6_ui_modes.c
    ai6_native_ui.c
)

if(ANDROID)
    set(STAGE_DIR "" CACHE PATH "Prebuilt Android arm64-v8a stage directory")
    if(NOT STAGE_DIR)
        message(FATAL_ERROR "STAGE_DIR must point to Android stage dir with include/ and lib/")
    endif()

    add_library(ai6_engine SHARED ${CORE_SOURCES} ai6_main.c)
    target_include_directories(ai6_engine PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${STAGE_DIR}/include
        ${STAGE_DIR}/include/SDL2
        ${STAGE_DIR}/include/freetype2
    )
    target_compile_options(ai6_engine PRIVATE -O3 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter)
    target_link_libraries(ai6_engine PRIVATE
        ${STAGE_DIR}/lib/libSDL2.so
        ${STAGE_DIR}/lib/libfreetype.a
        ${STAGE_DIR}/lib/libvorbisfile.a
        ${STAGE_DIR}/lib/libvorbis.a
        ${STAGE_DIR}/lib/libogg.a
        z m log android GLESv2
    )
else()
    include(CTest)
    if(BUILD_TESTING)
        add_executable(ai6_arc_test ai6_arc_test.c ai6_arc.c ai6_lzss.c)
        target_link_libraries(ai6_arc_test PRIVATE z)
        add_test(NAME ai6_arc_test COMMAND ai6_arc_test)
    endif()

    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL2 REQUIRED sdl2)
    pkg_check_modules(FT REQUIRED freetype2)
    pkg_check_modules(VORBISFILE REQUIRED vorbisfile)

    add_executable(ai6_host_test ${CORE_SOURCES} ai6_host_test.c)
    target_include_directories(ai6_host_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${SDL2_INCLUDE_DIRS}
        ${FT_INCLUDE_DIRS}
        ${VORBISFILE_INCLUDE_DIRS}
    )
    target_compile_options(ai6_host_test PRIVATE -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter)
    target_link_libraries(ai6_host_test PRIVATE
        ${SDL2_LIBRARIES}
        ${FT_LIBRARIES}
        ${VORBISFILE_LIBRARIES}
        z m
    )

    add_executable(ai6_player ${CORE_SOURCES} ai6_main.c)
    target_include_directories(ai6_player PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${SDL2_INCLUDE_DIRS}
        ${FT_INCLUDE_DIRS}
        ${VORBISFILE_INCLUDE_DIRS}
    )
    target_compile_options(ai6_player PRIVATE -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter)
    target_link_libraries(ai6_player PRIVATE
        ${SDL2_LIBRARIES}
        ${FT_LIBRARIES}
        ${VORBISFILE_LIBRARIES}
        z m
    )
endif()
