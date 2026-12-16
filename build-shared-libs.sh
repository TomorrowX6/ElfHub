#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ABI="${ANDROID_ABI:-arm64-v8a}"
API="${ANDROID_API_LEVEL:-26}"
JOBS="${JOBS:-$(nproc)}"

# Locate Android NDK
NDK_DIR="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
if [ -z "${NDK_DIR}" ] || [ ! -d "${NDK_DIR}" ]; then
  for cand in \
    "${ANDROID_NDK_LATEST_HOME:-}" \
    /root/.cache/android-sdk/ndk/27.3.13750724 \
    "${ANDROID_HOME:-/usr/local/lib/android/sdk}"/ndk/*; do
    if [ -n "${cand}" ] && [ -f "${cand}/build/cmake/android.toolchain.cmake" ]; then
      NDK_DIR="${cand}"
      break
    fi
  done
fi
if [ -z "${NDK_DIR}" ] || [ ! -f "${NDK_DIR}/build/cmake/android.toolchain.cmake" ]; then
  echo "ERROR: Android NDK not found. Set ANDROID_NDK_HOME." >&2
  exit 1
fi

TOOLCHAIN="${NDK_DIR}/build/cmake/android.toolchain.cmake"
LLVM_BIN="$(ls -d "${NDK_DIR}"/toolchains/llvm/prebuilt/*/bin | head -n 1)"
JNI_OUT="${ROOT_DIR}/project/app/src/main/jniLibs/${ABI}"
mkdir -p "${JNI_OUT}"

# Stage third-party native libs (reuse existing STAGE_DIR if populated, otherwise build via superbuild)
BUILD_ROOT="${ROOT_DIR}/build/android-${ABI}"
STAGE_DIR="${STAGE_DIR:-${BUILD_ROOT}/deps/stage}"
if [ ! -f "${STAGE_DIR}/lib/libSDL2.so" ] || \
   [ ! -f "${STAGE_DIR}/lib/libfreetype.a" ] || \
   [ ! -f "${STAGE_DIR}/lib/libvorbisfile.a" ] || \
   [ ! -f "${STAGE_DIR}/lib/libarchive.a" ]; then
  echo "=== [0/3] Building third-party Android ${ABI} deps (SDL2, FreeType2, Ogg/Vorbis, libarchive) ==="
  cmake -S "${ROOT_DIR}" -B "${BUILD_ROOT}/deps" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN}" \
    -DANDROID_ABI="${ABI}" \
    -DANDROID_PLATFORM="android-${API}" \
    -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON
  cmake --build "${BUILD_ROOT}/deps" -j"${JOBS}"
  STAGE_DIR="${BUILD_ROOT}/deps/stage"
else
  echo "=== [0/3] Reusing prebuilt Android ${ABI} stage: ${STAGE_DIR} ==="
fi

echo "=== [1/3] Building AI6WIN native engine (libai6_engine.so) ==="
cmake -S "${ROOT_DIR}/engine" -B "${BUILD_ROOT}/engine" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN}" \
  -DANDROID_ABI="${ABI}" \
  -DANDROID_PLATFORM="${API}" \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DSTAGE_DIR="${STAGE_DIR}" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_ROOT}/engine" -j"${JOBS}"
cp "${BUILD_ROOT}/engine/libai6_engine.so" "${JNI_OUT}/libai6_engine.so"

echo "=== [2/3] Building AI5WIN native engine (libai5_engine.so) ==="
cmake -S "${ROOT_DIR}/ai5_engine" -B "${BUILD_ROOT}/ai5_engine" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN}" \
  -DANDROID_ABI="${ABI}" \
  -DANDROID_PLATFORM="android-${API}" \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DAI5_STAGE_DIR="${STAGE_DIR}" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_ROOT}/ai5_engine" -j"${JOBS}"
cp "${BUILD_ROOT}/ai5_engine/libai5_engine.so" "${JNI_OUT}/libai5_engine.so"

echo "=== [3/3] Building archive_jni (libarchive_jni.so) & staging libSDL2.so ==="
cmake -S "${ROOT_DIR}/archive_jni" -B "${BUILD_ROOT}/archive_jni" -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE="${TOOLCHAIN}" \
  -DANDROID_ABI="${ABI}" \
  -DANDROID_PLATFORM="${API}" \
  -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
  -DCMAKE_FIND_ROOT_PATH="${STAGE_DIR}" \
  -DCMAKE_INSTALL_PREFIX="${STAGE_DIR}" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_ROOT}/archive_jni" -j"${JOBS}"
cp "${BUILD_ROOT}/archive_jni/libarchive_jni.so" "${JNI_OUT}/libarchive_jni.so"
cp "${STAGE_DIR}/lib/libSDL2.so" "${JNI_OUT}/libSDL2.so"

if [ -x "${LLVM_BIN}/llvm-strip" ]; then
  "${LLVM_BIN}/llvm-strip" --strip-unneeded \
    "${JNI_OUT}/libai6_engine.so" \
    "${JNI_OUT}/libai5_engine.so" \
    "${JNI_OUT}/libarchive_jni.so" \
    "${JNI_OUT}/libSDL2.so"
fi

echo "=== Done! Packaged ${ABI} native libraries ==="
ls -lh "${JNI_OUT}"
