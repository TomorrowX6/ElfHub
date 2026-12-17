cmake_minimum_required(VERSION 3.18)

if(CMAKE_VERSION VERSION_GREATER_EQUAL "3.24.0")
  cmake_policy(SET CMP0135 NEW)
endif()

project(elfhub-android)

include(ExternalProject)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(stagingDir "${CMAKE_CURRENT_BINARY_DIR}/stage")

set(COMMON_CMAKE_ARGS
  -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}
  -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}
  -DCMAKE_FIND_ROOT_PATH=${stagingDir}
  -DANDROID_ABI=${ANDROID_ABI}
  -DCMAKE_ANDROID_ARCH_ABI=${ANDROID_ABI}
  -DANDROID_PLATFORM=${ANDROID_PLATFORM}
  -DCMAKE_STAGING_PREFIX:PATH=${stagingDir}
  -DCMAKE_INSTALL_PREFIX:PATH=${stagingDir}
  -DANDROID_USE_LEGACY_TOOLCHAIN_FILE=OFF
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5
  -DCMAKE_POLICY_DEFAULT_CMP0069=NEW
  -DCMAKE_POLICY_DEFAULT_CMP0057=NEW
)

ExternalProject_Add(
  libogg
  URL https://github.com/xiph/ogg/releases/download/v1.3.5/libogg-1.3.5.tar.xz
  URL_HASH SHA1=5a368421a636f7faa4c2f662857cb507dffd7c99
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DBUILD_SHARED_LIBS=OFF
             -DINSTALL_DOCS=OFF
)

ExternalProject_Add(
  libvorbis
  URL https://github.com/xiph/vorbis/releases/download/v1.3.7/libvorbis-1.3.7.tar.xz
  URL_HASH SHA1=0a2dd71a999656b8091506839e8007a61a8fda1f
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DBUILD_SHARED_LIBS=OFF
)
ExternalProject_Add_StepDependencies(libvorbis configure libogg)

ExternalProject_Add(
  freetype
  URL https://downloads.sourceforge.net/project/freetype/freetype2/2.13.3/freetype-2.13.3.tar.xz
      https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz
  URL_HASH SHA256=0550350666d427c74daeb85d5ac7bb353acba5f76956395995311a9c6f063289
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DBUILD_SHARED_LIBS=OFF
             -DFT_DISABLE_HARFBUZZ=ON
             -DFT_DISABLE_BZIP2=ON
             -DFT_DISABLE_PNG=ON
             -DFT_DISABLE_BROTLI=ON
             -DFT_DISABLE_ZLIB=OFF
)

ExternalProject_Add(
  xz
  URL https://github.com/tukaani-project/xz/releases/download/v5.8.4/xz-5.8.4.tar.xz
      https://downloads.sourceforge.net/project/lzmautils/xz-5.8.4.tar.xz
  URL_HASH SHA256=4ce24038fd4221e0d13bc1a2de7a4db56e90b92b3bf75321f6c14be73f65de4b
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DCMAKE_POSITION_INDEPENDENT_CODE=ON
             -DBUILD_SHARED_LIBS=OFF
             -DXZ_TOOL_XZ=OFF
             -DXZ_TOOL_XZDEC=OFF
             -DXZ_TOOL_LZMADEC=OFF
             -DXZ_TOOL_LZMAINFO=OFF
             -DXZ_TOOL_SCRIPTS=OFF
             -DXZ_DOC=OFF
             -DXZ_NLS=OFF
)

ExternalProject_Add(
  libarchive
  URL https://github.com/libarchive/libarchive/releases/download/v3.8.11/libarchive-3.8.11.tar.xz
  URL_HASH SHA256=a3dc0872b1b39da34dc18ef1b944f0f11ffd37425d70ae04be679279f1cf43d2
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DCMAKE_POSITION_INDEPENDENT_CODE=ON
             -DBUILD_SHARED_LIBS=OFF
             -DENABLE_TAR=OFF
             -DENABLE_CPIO=OFF
             -DENABLE_CAT=OFF
             -DENABLE_UNZIP=OFF
             -DENABLE_TEST=OFF
             -DENABLE_OPENSSL=OFF
             -DENABLE_NETTLE=OFF
             -DENABLE_MBEDTLS=OFF
             -DENABLE_LIBB2=OFF
             -DENABLE_LZ4=OFF
             -DENABLE_LZO=OFF
             -DENABLE_ZSTD=OFF
             -DENABLE_BZip2=OFF
             -DENABLE_LIBXML2=OFF
             -DENABLE_EXPAT=OFF
             -DENABLE_PCREPOSIX=OFF
             -DENABLE_PCRE2POSIX=OFF
             -DENABLE_ICONV=OFF
             -DENABLE_ACL=OFF
             -DENABLE_XATTR=OFF
             -DENABLE_LZMA=ON
             -DENABLE_ZLIB=ON
)
ExternalProject_Add_StepDependencies(libarchive configure xz)

ExternalProject_Add(
  SDL2
  URL https://github.com/libsdl-org/SDL/releases/download/release-2.30.9/SDL2-2.30.9.tar.gz
  URL_HASH SHA1=9403df0573d47f62f2de074b582b87576bb4abbc
  CMAKE_ARGS ${COMMON_CMAKE_ARGS}
             -DSDL_SHARED=ON
             -DSDL_STATIC=OFF
             -DSDL_TEST=OFF
             -DSDL_TESTS=OFF
             "-DCMAKE_SHARED_LINKER_FLAGS=-Wl,-z,max-page-size=16384"
)
