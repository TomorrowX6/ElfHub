cmake_minimum_required(VERSION 3.18)
project(ElfHubSwitch LANGUAGES C)

if(NOT NINTENDO_SWITCH)
  message(FATAL_ERROR "Configure with devkitPro's aarch64-none-elf-cmake")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

if(DEFINED ELFHUB_VERSION AND NOT ELFHUB_VERSION STREQUAL "" AND (NOT DEFINED ELFHUB_APP_VERSION OR ELFHUB_APP_VERSION STREQUAL ""))
  set(ELFHUB_APP_VERSION "${ELFHUB_VERSION}" CACHE STRING "ElfHub application version" FORCE)
else()
  set(ELFHUB_APP_VERSION "1.1.28" CACHE STRING "ElfHub application version")
endif()
set(ELFHUB_VERSION "${ELFHUB_APP_VERSION}" CACHE STRING "Unified ElfHub version" FORCE)
set(ELFHUB_SWITCH ON CACHE BOOL "Build ElfHub engines for Nintendo Switch" FORCE)

get_filename_component(repo "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(artifacts "${CMAKE_CURRENT_BINARY_DIR}/artifacts")

if(NOT DEFINED ELFHUB_GIT_COMMIT OR ELFHUB_GIT_COMMIT STREQUAL "")
  execute_process(
    COMMAND git rev-parse --short=12 HEAD
    WORKING_DIRECTORY "${repo}"
    RESULT_VARIABLE _git_rc
    OUTPUT_VARIABLE ELFHUB_GIT_COMMIT
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
  if(NOT _git_rc EQUAL 0 OR ELFHUB_GIT_COMMIT STREQUAL "")
    set(ELFHUB_GIT_COMMIT "unknown")
  endif()
endif()

if(NOT DEFINED ELFHUB_GIT_TIMESTAMP OR ELFHUB_GIT_TIMESTAMP STREQUAL "")
  execute_process(
    COMMAND git show -s --format=%cs HEAD
    WORKING_DIRECTORY "${repo}"
    RESULT_VARIABLE _git_ts_rc
    OUTPUT_VARIABLE ELFHUB_GIT_TIMESTAMP
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
  if(NOT _git_ts_rc EQUAL 0 OR ELFHUB_GIT_TIMESTAMP STREQUAL "")
    set(ELFHUB_GIT_TIMESTAMP "unknown")
  endif()
endif()

# Ensure SDL2::SDL2 target exists regardless of devkitPro SDL2 config variant.
find_package(SDL2 REQUIRED)
if(TARGET SDL2::SDL2-static AND NOT TARGET SDL2::SDL2)
  add_library(SDL2::SDL2 ALIAS SDL2::SDL2-static)
endif()

# Generate shared online_catalog.inc once for ElfHub.nro, ai5win.nro, and ai6win.nro.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(ELFHUB_ONLINE_CATALOG_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(ELFHUB_ONLINE_CATALOG_INC "${ELFHUB_ONLINE_CATALOG_DIR}/online_catalog.inc")
set(_kotlin_dir "${repo}/project/app/src/main/java/io/github/elfhub")
add_custom_command(
  OUTPUT "${ELFHUB_ONLINE_CATALOG_INC}"
  COMMAND Python3::Interpreter "${CMAKE_CURRENT_LIST_DIR}/hub/generate_online_catalog.py"
    "${repo}" "${ELFHUB_ONLINE_CATALOG_INC}"
  DEPENDS
    "${CMAKE_CURRENT_LIST_DIR}/hub/generate_online_catalog.py"
    "${_kotlin_dir}/GameCatalog.kt"
    "${_kotlin_dir}/OnlineInstaller.kt"
  VERBATIM)
add_custom_target(elfhub_online_catalog DEPENDS "${ELFHUB_ONLINE_CATALOG_INC}")

include("${CMAKE_CURRENT_LIST_DIR}/Packaging.cmake")

# 1. AI5WIN engine static library + ai5win.nro
add_subdirectory("${repo}/ai5_engine" ai5_engine)
add_executable(ai5win)
target_link_libraries(ai5win PRIVATE ai5_engine)
elfhub_switch_package(ai5win
  "${CMAKE_CURRENT_BINARY_DIR}/ai5win_romfs"
  "ai5win"
  "AI5WIN"
  ELFHUB_SWITCH_AI5)

# 2. AI6WIN engine static library + ai6win.nro
add_subdirectory("${repo}/engine" ai6_engine)
add_executable(ai6win)
target_link_libraries(ai6win PRIVATE ai6_engine)
elfhub_switch_package(ai6win
  "${CMAKE_CURRENT_BINARY_DIR}/ai6win_romfs"
  "ai6win"
  "AI6WIN"
  ELFHUB_SWITCH_AI6)

# 3. ElfHub native Switch Hub UI -> ElfHub.nro
add_subdirectory(hub)
