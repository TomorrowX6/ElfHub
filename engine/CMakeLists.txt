cmake_minimum_required(VERSION 3.16)
project(ai6_engine C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(ELFHUB_IOS "Build AI6WIN engine as static library for iOS" OFF)
option(ELFHUB_SWITCH "Build AI6WIN engine as static library for Nintendo Switch" OFF)

set(CORE_SOURCES
    ai6_lzss.c
    ai6_arc.c
    ai6_mb4.c
    ai6_uif.c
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

if(ELFHUB_IOS)
    set(STAGE_DIR "" CACHE PATH "Prebuilt iOS dependency stage directory")
    if(NOT STAGE_DIR)
        message(FATAL_ERROR "STAGE_DIR must point to iOS stage dir with include/ and lib/")
    endif()

    add_library(ai6_engine STATIC ${CORE_SOURCES} ai6_main.c)
    target_compile_definitions(ai6_engine PRIVATE
        ELFHUB_IOS=1
        SDL_MAIN_HANDLED
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
    )
    target_include_directories(ai6_engine
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}
        PRIVATE
            ${STAGE_DIR}/include
            ${STAGE_DIR}/include/SDL2
            ${STAGE_DIR}/include/freetype2
    )
    target_compile_options(ai6_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -fno-common
        -Wall
        -Wextra
        -Wno-unused-function
        -Wno-unused-parameter
    )
    install(TARGETS ai6_engine ARCHIVE DESTINATION lib)
elseif(ELFHUB_SWITCH)
    find_package(SDL2 REQUIRED)
    find_package(Freetype REQUIRED)
    find_package(ZLIB REQUIRED)

    add_library(ai6_engine STATIC ${CORE_SOURCES} ai6_main.c)
    target_compile_definitions(ai6_engine PRIVATE
        ELFHUB_SWITCH=1
        SDL_MAIN_HANDLED
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
    )
    target_include_directories(ai6_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    if(SDL2_INCLUDE_DIRS)
        target_include_directories(ai6_engine PRIVATE ${SDL2_INCLUDE_DIRS})
    endif()
    if(FREETYPE_INCLUDE_DIRS)
        target_include_directories(ai6_engine PRIVATE ${FREETYPE_INCLUDE_DIRS})
    endif()
    if(DEFINED ENV{DEVKITPRO} AND EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include")
        target_include_directories(ai6_engine PRIVATE
            "$ENV{DEVKITPRO}/portlibs/switch/include"
            "$ENV{DEVKITPRO}/portlibs/switch/include/SDL2"
            "$ENV{DEVKITPRO}/portlibs/switch/include/freetype2"
        )
    endif()
    target_compile_options(ai6_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wall
        -Wextra
        -Wno-unused-function
        -Wno-unused-parameter
    )
    target_link_libraries(ai6_engine PUBLIC
        SDL2::SDL2
        Freetype::Freetype
        vorbisfile
        vorbis
        ogg
        ZLIB::ZLIB
        m
    )
    install(TARGETS ai6_engine ARCHIVE DESTINATION lib)
elseif(ANDROID)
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
    target_compile_definitions(ai6_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
    )
    target_compile_options(ai6_engine PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wall
        -Wextra
        -Wno-unused-function
        -Wno-unused-parameter
    )
    target_link_options(ai6_engine PRIVATE
        -Wl,--no-undefined
        -Wl,-z,max-page-size=16384
    )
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

    if(BUILD_TESTING)
        add_executable(ai6_engine_test ${CORE_SOURCES} ai6_engine_test.c)
        target_include_directories(ai6_engine_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}
            ${SDL2_INCLUDE_DIRS}
            ${FT_INCLUDE_DIRS}
            ${VORBISFILE_INCLUDE_DIRS}
        )
        target_compile_definitions(ai6_engine_test PRIVATE
            $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
        )
        target_compile_options(ai6_engine_test PRIVATE
            $<$<NOT:$<CONFIG:Debug>>:-O3>
            -ffunction-sections
            -fdata-sections
            -Wall
            -Wextra
            -Wno-unused-function
            -Wno-unused-parameter
        )
        target_link_libraries(ai6_engine_test PRIVATE
            ${SDL2_LIBRARIES}
            ${FT_LIBRARIES}
            ${VORBISFILE_LIBRARIES}
            z m
        )
        add_test(NAME ai6_engine_test COMMAND ai6_engine_test)
    endif()

    add_executable(ai6_host_test ${CORE_SOURCES} ai6_host_test.c)
    target_include_directories(ai6_host_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${SDL2_INCLUDE_DIRS}
        ${FT_INCLUDE_DIRS}
        ${VORBISFILE_INCLUDE_DIRS}
    )
    target_compile_definitions(ai6_host_test PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
    )
    target_compile_options(ai6_host_test PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wall
        -Wextra
        -Wno-unused-function
        -Wno-unused-parameter
    )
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
    target_compile_definitions(ai6_player PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
    )
    target_compile_options(ai6_player PRIVATE
        $<$<NOT:$<CONFIG:Debug>>:-O3>
        -ffunction-sections
        -fdata-sections
        -Wall
        -Wextra
        -Wno-unused-function
        -Wno-unused-parameter
    )
    target_link_libraries(ai6_player PRIVATE
        ${SDL2_LIBRARIES}
        ${FT_LIBRARIES}
        ${VORBISFILE_LIBRARIES}
        z m
    )
endif()
