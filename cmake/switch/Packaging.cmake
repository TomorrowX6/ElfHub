function(elfhub_switch_package target romfs engine_id display_name engine_macro)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  find_package(PNG REQUIRED)
  find_package(JPEG REQUIRED)
  find_package(Freetype REQUIRED)
  find_package(ZLIB REQUIRED)

  get_filename_component(repo "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../.." ABSOLUTE)

  target_sources(${target} PRIVATE
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/switch_crash.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/launcher.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/picker_art.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/hub_json.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/fs_util.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/model.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/controller_profile.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/controller_runtime.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/runtime_capture.c"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/runtime_menu.c")

  target_include_directories(${target} PRIVATE
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}"
    "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub"
    "${repo}/engine"
    "${repo}/ai5_engine/compat"
    "${repo}/ai5_engine/ai5-sdl2/include")
  if(DEFINED ENV{DEVKITPRO})
    if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include")
      target_include_directories(${target} PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include")
    endif()
    if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include/SDL2")
      target_include_directories(${target} PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include/SDL2")
    endif()
    if(EXISTS "$ENV{DEVKITPRO}/portlibs/switch/include/freetype2")
      target_include_directories(${target} PRIVATE "$ENV{DEVKITPRO}/portlibs/switch/include/freetype2")
    endif()
  endif()

  if(TARGET elfhub_online_catalog AND DEFINED ELFHUB_ONLINE_CATALOG_DIR)
    add_dependencies(${target} elfhub_online_catalog)
    target_include_directories(${target} PRIVATE "${ELFHUB_ONLINE_CATALOG_DIR}")
  else()
    set(_pkg_cat_dir "${CMAKE_CURRENT_BINARY_DIR}/${target}_catalog")
    set(_pkg_cat_inc "${_pkg_cat_dir}/online_catalog.inc")
    set(_pkg_kt_dir "${repo}/project/app/src/main/java/io/github/elfhub")
    add_custom_command(
      OUTPUT "${_pkg_cat_inc}"
      COMMAND Python3::Interpreter "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/generate_online_catalog.py"
        "${repo}" "${_pkg_cat_inc}"
      DEPENDS
        "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/hub/generate_online_catalog.py"
        "${_pkg_kt_dir}/GameCatalog.kt"
        "${_pkg_kt_dir}/OnlineInstaller.kt"
      VERBATIM)
    target_sources(${target} PRIVATE "${_pkg_cat_inc}")
    target_include_directories(${target} PRIVATE "${_pkg_cat_dir}")
  endif()

  if(NOT DEFINED ELFHUB_APP_VERSION OR ELFHUB_APP_VERSION STREQUAL "")
    if(DEFINED ELFHUB_VERSION AND NOT ELFHUB_VERSION STREQUAL "")
      set(ELFHUB_APP_VERSION "${ELFHUB_VERSION}")
    else()
      set(ELFHUB_APP_VERSION "1.1.28")
    endif()
  endif()
  if(NOT DEFINED ELFHUB_GIT_COMMIT OR ELFHUB_GIT_COMMIT STREQUAL "")
    set(ELFHUB_GIT_COMMIT "dev")
  endif()

  target_compile_definitions(${target} PRIVATE
    _DEFAULT_SOURCE
    ELFHUB_SWITCH=1
    ELFHUB_HAS_CATALOG=1
    SDL_MAIN_HANDLED
    ELFHUB_ENGINE="${engine_id}"
    ${engine_macro}=1
    ELFHUB_APP_VERSION="${ELFHUB_APP_VERSION}"
    ELFHUB_VERSION="${ELFHUB_APP_VERSION}"
    ELFHUB_GIT_COMMIT="${ELFHUB_GIT_COMMIT}")

  target_compile_options(${target} PRIVATE $<$<NOT:$<CONFIG:Debug>>:-O3> -ffunction-sections -fdata-sections)
  target_link_options(${target} PRIVATE -Wl,--gc-sections)
  set_target_properties(${target} PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON)

  target_link_libraries(${target} PRIVATE Freetype::Freetype PNG::PNG JPEG::JPEG ZLIB::ZLIB m)
  foreach(_opt_lib harfbuzz bz2 brotlidec brotlicommon)
    find_library(_elfhub_${_opt_lib} ${_opt_lib})
    if(_elfhub_${_opt_lib})
      target_link_libraries(${target} PRIVATE "${_elfhub_${_opt_lib}}")
    endif()
  endforeach()

  # Engine NROs do not duplicate ElfHub.nro's catalog covers or fonts;
  # generate only the 256x256 NRO header icon and embed the compact elfhub.png logo.
  if(EXISTS "${repo}/docs/elfhub_icon_512.png")
    set(icon "${repo}/docs/elfhub_icon_512.png")
  else()
    set(icon "${repo}/project/app/src/main/res/mipmap-xxxhdpi/ic_launcher.png")
  endif()
  get_filename_component(artwork_script "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/generate_artwork.py" ABSOLUTE)
  set(nro_icon "${CMAKE_CURRENT_BINARY_DIR}/${target}-icon.jpg")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${artwork_script}" "${icon}")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}" -c
      "import sys; from pathlib import Path; sys.path.insert(0, sys.argv[1]); import generate_artwork; generate_artwork.render(Path(sys.argv[2]), Path(sys.argv[3]), (256, 256), 0)"
      "${CMAKE_CURRENT_FUNCTION_LIST_DIR}" "${icon}" "${nro_icon}"
    RESULT_VARIABLE icon_result)
  if(NOT icon_result STREQUAL "0")
    message(FATAL_ERROR "Could not generate Switch NRO icon for ${target} (Python Pillow is required)")
  endif()

  file(REMOVE_RECURSE "${romfs}")
  file(MAKE_DIRECTORY "${romfs}")
  configure_file("${icon}" "${romfs}/elfhub.png" COPYONLY)
  dkp_add_asset_target(${target}_romfs "${romfs}")
  dkp_track_assets(${target}_romfs FILES elfhub.png)
  nx_generate_nacp(${target}.nacp
    NAME "ElfHub - ${display_name}"
    AUTHOR "ElfHub"
    VERSION "${ELFHUB_APP_VERSION}")
  nx_create_nro(${target} ICON "${nro_icon}" NACP ${target}.nacp ROMFS ${target}_romfs)

  if(DEFINED artifacts AND NOT artifacts STREQUAL "")
    add_custom_target(${target}_artifact ALL
      COMMAND ${CMAKE_COMMAND} -E make_directory "${artifacts}"
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/${target}.nro" "${artifacts}/${target}.nro"
      DEPENDS ${target}_nro)
  endif()
endfunction()
