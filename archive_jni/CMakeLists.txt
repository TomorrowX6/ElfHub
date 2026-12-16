cmake_minimum_required(VERSION 3.14)
project(archive_jni C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_library(LIBARCHIVE_LIB NAMES archive PATHS "${CMAKE_FIND_ROOT_PATH}/lib" "${CMAKE_INSTALL_PREFIX}/lib" NO_DEFAULT_PATH REQUIRED)
find_library(LIBLZMA_LIB NAMES lzma PATHS "${CMAKE_FIND_ROOT_PATH}/lib" "${CMAKE_INSTALL_PREFIX}/lib" NO_DEFAULT_PATH REQUIRED)
find_package(ZLIB REQUIRED)

add_library(archive_jni SHARED archive_jni.c zip_parallel.c)
target_include_directories(archive_jni PRIVATE
  "${CMAKE_FIND_ROOT_PATH}/include"
  "${CMAKE_INSTALL_PREFIX}/include"
)
target_compile_definitions(archive_jni PRIVATE
  LIBARCHIVE_STATIC
  _FILE_OFFSET_BITS=64
  $<$<NOT:$<CONFIG:Debug>>:NDEBUG>
)
target_compile_options(archive_jni PRIVATE -ffunction-sections -fdata-sections)
target_link_libraries(archive_jni PRIVATE
  "${LIBARCHIVE_LIB}"
  "${LIBLZMA_LIB}"
  ZLIB::ZLIB
)
if(ANDROID)
  target_link_libraries(archive_jni PRIVATE log)
  target_link_options(archive_jni PRIVATE "LINKER:-z,max-page-size=16384")
else()
  target_link_libraries(archive_jni PRIVATE pthread)
endif()
target_link_options(archive_jni PRIVATE "-Wl,--gc-sections")

install(TARGETS archive_jni LIBRARY DESTINATION lib)
