cmake_minimum_required(VERSION 3.24)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()

project(elfhub-ios LANGUAGES C CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  message(FATAL_ERROR "Use build-native.sh to select an iOS SDK (iphoneos or iphonesimulator)")
endif()

include(ExternalProject)

set(stage "${CMAKE_BINARY_DIR}/stage")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE "Release")
endif()
option(ELFHUB_IOS_USE_PREBUILT_STAGE "Reuse cached 3rd-party libraries in stage when patch stamp matches" ON)
set(ios_arch "${CMAKE_OSX_ARCHITECTURES}")
if(NOT ios_arch)
  set(ios_arch "arm64")
endif()
set(ios_deploy "${CMAKE_OSX_DEPLOYMENT_TARGET}")
if(NOT ios_deploy)
  set(ios_deploy "15.0")
endif()

if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
  set(ios_sdk_name "iphonesimulator")
  set(ios_target "${ios_arch}-apple-ios${ios_deploy}-simulator")
else()
  set(ios_sdk_name "iphoneos")
  set(ios_target "${ios_arch}-apple-ios${ios_deploy}")
endif()

execute_process(
  COMMAND xcrun --sdk "${ios_sdk_name}" --show-sdk-path
  OUTPUT_VARIABLE sdk_path
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)

set(common
  -DCMAKE_SYSTEM_NAME=iOS
  -DCMAKE_SYSTEM_PROCESSOR=${ios_arch}
  -DCMAKE_OSX_SYSROOT=${sdk_path}
  -DCMAKE_OSX_ARCHITECTURES=${ios_arch}
  -DCMAKE_OSX_DEPLOYMENT_TARGET=${ios_deploy}
  -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
  -DCMAKE_INSTALL_PREFIX=${stage}
  -DCMAKE_STAGING_PREFIX=${stage}
  -DCMAKE_PREFIX_PATH=${stage}
  -DCMAKE_FIND_ROOT_PATH=${stage}
  -DCMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY
  -DCMAKE_FIND_ROOT_PATH_MODE_INCLUDE=ONLY
  -DCMAKE_FIND_ROOT_PATH_MODE_PACKAGE=ONLY
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
  -DBUILD_SHARED_LIBS=OFF
  -DBUILD_TESTING=OFF
)

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-messagebox.cmake"
  "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-lifecycle.cmake"
  "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-uikit-resize.cmake"
)
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-messagebox.cmake" _hash_msgbox)
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-lifecycle.cmake" _hash_lifecycle)
file(SHA256 "${CMAKE_CURRENT_LIST_DIR}/patch-sdl-uikit-resize.cmake" _hash_resize)
string(CONCAT _deps_stamp_input
  "sdk=${ios_sdk_name};arch=${ios_arch};deploy=${ios_deploy};type=${CMAKE_BUILD_TYPE};"
  "deps=libogg-1.3.5,libvorbis-1.3.7,xz-5.8.4,libarchive-3.8.11,SDL2-2.30.9,freetype-VER-2-15-0;"
  "patches=${_hash_msgbox},${_hash_lifecycle},${_hash_resize}"
)
string(SHA256 _deps_stamp_expected "${_deps_stamp_input}")
set(_deps_stamp_file "${stage}/.deps-stamp")

set(_use_prebuilt_deps FALSE)
if(ELFHUB_IOS_USE_PREBUILT_STAGE AND EXISTS "${_deps_stamp_file}")
  file(READ "${_deps_stamp_file}" _deps_stamp_actual)
  string(STRIP "${_deps_stamp_actual}" _deps_stamp_actual)
  if(_deps_stamp_actual STREQUAL "${_deps_stamp_expected}")
    set(_all_staged TRUE)
    foreach(_req_artifact IN ITEMS
      "${stage}/lib/libogg.a"
      "${stage}/lib/libvorbis.a"
      "${stage}/lib/libvorbisfile.a"
      "${stage}/lib/liblzma.a"
      "${stage}/lib/libarchive.a"
      "${stage}/lib/libSDL2.a"
      "${stage}/lib/libfreetype.a"
      "${stage}/include/SDL2/SDL.h"
      "${stage}/include/freetype2/ft2build.h"
      "${stage}/include/archive.h"
    )
      if(NOT EXISTS "${_req_artifact}")
        set(_all_staged FALSE)
        break()
      endif()
    endforeach()
    if(_all_staged)
      set(_use_prebuilt_deps TRUE)
    endif()
  endif()
endif()

if(_use_prebuilt_deps)
  message(STATUS "ElfHub iOS: reusing cached 3rd-party stage in ${stage} (stamp ${_deps_stamp_expected})")
else()
  function(dependency name)
    cmake_parse_arguments(PARSE_ARGV 1 dep "" "URL_HASH" "URL;CMAKE_ARGS")
    ExternalProject_Add(${name}
      URL ${dep_URL}
      URL_HASH ${dep_URL_HASH}
      CMAKE_ARGS ${common} ${dep_CMAKE_ARGS}
    )
  endfunction()

  dependency(libogg
    URL
      https://github.com/xiph/ogg/releases/download/v1.3.5/libogg-1.3.5.tar.xz
      https://downloads.xiph.org/releases/ogg/libogg-1.3.5.tar.xz
    URL_HASH SHA1=5a368421a636f7faa4c2f662857cb507dffd7c99
    CMAKE_ARGS -DINSTALL_DOCS=OFF
  )

  dependency(libvorbis
    URL
      https://github.com/xiph/vorbis/releases/download/v1.3.7/libvorbis-1.3.7.tar.xz
      https://downloads.xiph.org/releases/vorbis/libvorbis-1.3.7.tar.xz
    URL_HASH SHA1=0a2dd71a999656b8091506839e8007a61a8fda1f
  )
  ExternalProject_Add_StepDependencies(libvorbis configure libogg)

  dependency(xz
    URL
      https://github.com/tukaani-project/xz/releases/download/v5.8.4/xz-5.8.4.tar.xz
      https://downloads.sourceforge.net/project/lzmautils/xz-5.8.4.tar.xz
    URL_HASH SHA256=4ce24038fd4221e0d13bc1a2de7a4db56e90b92b3bf75321f6c14be73f65de4b
    CMAKE_ARGS
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DXZ_TOOL_XZ=OFF -DXZ_TOOL_XZDEC=OFF -DXZ_TOOL_LZMADEC=OFF
      -DXZ_TOOL_LZMAINFO=OFF -DXZ_TOOL_SCRIPTS=OFF -DXZ_DOC=OFF -DXZ_NLS=OFF
  )

  dependency(libarchive
    URL
      https://github.com/libarchive/libarchive/releases/download/v3.8.11/libarchive-3.8.11.tar.xz
      https://www.libarchive.org/downloads/libarchive-3.8.11.tar.xz
    URL_HASH SHA256=a3dc0872b1b39da34dc18ef1b944f0f11ffd37425d70ae04be679279f1cf43d2
    CMAKE_ARGS
      -DCMAKE_POSITION_INDEPENDENT_CODE=ON
      -DENABLE_TAR=OFF -DENABLE_CPIO=OFF -DENABLE_CAT=OFF -DENABLE_UNZIP=OFF
      -DENABLE_TEST=OFF -DENABLE_OPENSSL=OFF -DENABLE_NETTLE=OFF -DENABLE_MBEDTLS=OFF
      -DENABLE_LIBB2=OFF -DENABLE_LZ4=OFF -DENABLE_LZO=OFF -DENABLE_ZSTD=OFF
      -DENABLE_BZip2=OFF -DENABLE_LIBXML2=OFF -DENABLE_EXPAT=OFF
      -DENABLE_PCREPOSIX=OFF -DENABLE_PCRE2POSIX=OFF -DENABLE_ICONV=OFF
      -DENABLE_ACL=OFF -DENABLE_XATTR=OFF -DENABLE_LZMA=ON -DENABLE_ZLIB=ON
  )
  ExternalProject_Add_StepDependencies(libarchive configure xz)

  dependency(SDL2
    URL
      https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz
      https://www.libsdl.org/release/SDL2-2.30.9.tar.gz
    URL_HASH SHA1=9403df0573d47f62f2de074b582b87576bb4abbc
    CMAKE_ARGS
      -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST=OFF -DSDL_TESTS=OFF
  )
  ExternalProject_Add_Step(SDL2 elfhub_messagebox_patch
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=<SOURCE_DIR>
      -P ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-messagebox.cmake
    DEPENDEES patch DEPENDERS configure
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-messagebox.cmake
  )
  ExternalProject_Add_Step(SDL2 elfhub_lifecycle_patch
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=<SOURCE_DIR>
      -P ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-lifecycle.cmake
    DEPENDEES patch DEPENDERS configure
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-lifecycle.cmake
  )
  ExternalProject_Add_Step(SDL2 elfhub_uikit_resize_patch
    COMMAND ${CMAKE_COMMAND} -DSOURCE_DIR=<SOURCE_DIR>
      -P ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-uikit-resize.cmake
    DEPENDEES patch DEPENDERS configure
    DEPENDS ${CMAKE_CURRENT_LIST_DIR}/patch-sdl-uikit-resize.cmake
  )

  ExternalProject_Add(freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG VER-2-15-0
    GIT_SHALLOW TRUE
    CMAKE_ARGS ${common}
      -DFT_DISABLE_HARFBUZZ=ON -DFT_DISABLE_BROTLI=ON
      -DFT_DISABLE_BZIP2=ON -DFT_DISABLE_PNG=ON
  )

  add_custom_target(deps_stage_stamp ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${stage}"
    COMMAND ${CMAKE_COMMAND} "-DFILE=${_deps_stamp_file}" "-DCONTENT=${_deps_stamp_expected}"
      -P "${CMAKE_BINARY_DIR}/write-deps-stamp.cmake"
    DEPENDS libogg libvorbis xz libarchive SDL2 freetype
    VERBATIM
  )
  file(WRITE "${CMAKE_BINARY_DIR}/write-deps-stamp.cmake"
    "file(WRITE \"\${FILE}\" \"\${CONTENT}\\n\")\n"
  )
endif()

ExternalProject_Add(ai6_engine
  SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../engine
  CMAKE_ARGS ${common}
    -DELFHUB_IOS=ON
    -DSTAGE_DIR=${stage}
  BUILD_ALWAYS YES
)
ExternalProject_Add_Step(ai6_engine stage_sync
  COMMAND ${CMAKE_COMMAND} -E true
  DEPENDEES install
  ALWAYS 1
  BYPRODUCTS "${stage}/lib/libai6_engine.a"
)
if(NOT _use_prebuilt_deps)
  ExternalProject_Add_StepDependencies(ai6_engine configure SDL2 freetype libogg libvorbis)
endif()

ExternalProject_Add(ai5_engine
  SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}/../ai5_engine
  CMAKE_ARGS ${common}
    -DELFHUB_IOS=ON
    -DSTAGE_DIR=${stage}
  BUILD_ALWAYS YES
)
ExternalProject_Add_Step(ai5_engine stage_sync
  COMMAND ${CMAKE_COMMAND} -E true
  DEPENDEES install
  ALWAYS 1
  BYPRODUCTS "${stage}/lib/libai5_engine.a"
)
if(NOT _use_prebuilt_deps)
  ExternalProject_Add_StepDependencies(ai5_engine configure SDL2 freetype libogg libvorbis)
endif()

function(isolate_engine name)
  set(input "${stage}/lib/lib${name}.a")
  set(object "${stage}/lib/${name}_isolated.o")
  set(archive "${stage}/lib/lib${name}_isolated.a")
  set(exports "")
  foreach(symbol IN LISTS ARGN)
    list(APPEND exports -Wl,-exported_symbol,_${symbol})
  endforeach()
  add_custom_command(
    OUTPUT ${object} ${archive}
    COMMAND ${CMAKE_C_COMPILER} -target ${ios_target} -isysroot ${sdk_path}
      -nostdlib -Wl,-r -Wl,-all_load ${input} ${exports} -o ${object}
    COMMAND ${CMAKE_COMMAND} -E rm -f ${archive}
    COMMAND ${CMAKE_AR} qc ${archive} ${object}
    COMMAND ${CMAKE_RANLIB} ${archive}
    DEPENDS ${input}
    VERBATIM
  )
  add_custom_target(${name}_isolated ALL DEPENDS ${archive})
endfunction()

isolate_engine(ai6_engine
  ai6_engine_main
  ai6_cmd_toggle_skip
  ai6_cmd_toggle_auto
  ai6_cmd_set_skip
  ai6_cmd_set_auto
  ai6_cmd_get_skip_auto_state
  ai6_cmd_open_backlog
  ai6_cmd_open_save
  ai6_cmd_open_load
  ai6_cmd_open_config
  ai6_cmd_quick_save
  ai6_cmd_quick_load
  ai6_cmd_set_speed
  ai6_cmd_return_title
  ai6_cmd_save_screenshot
  ai6_cmd_send_key
  ai6_cmd_quit
  ai6_inject_pointer_move
  ai6_inject_mouse_button
  ai6_inject_mouse_wheel
  ai6_inject_key
  ai6_get_canvas_size
  ai6_audio_set_user_bus
  ai6_audio_get_user_bus
)

isolate_engine(ai5_engine
  ai5_engine_main
  ai5_cmd_send_key
  ai5_cmd_toggle_skip
  ai5_cmd_set_skip
  ai5_cmd_get_skip_state
  ai5_cmd_quit
  ai5_cmd_set_encoding
  ai5_cmd_save_screenshot
  ai5_inject_pointer_move
  ai5_inject_mouse_button
  ai5_inject_mouse_wheel
  ai5_get_canvas_size
  ai5_audio_set_paused
  ai5_audio_retry_device
  mixer_set_user_bus
  mixer_get_user_bus
)
