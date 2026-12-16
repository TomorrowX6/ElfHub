#!/usr/bin/env bash
set -euo pipefail

sdk="${1:-iphonesimulator}"
arch="${2:-${IOS_ARCH:-arm64}}"
case "$sdk" in
  iphoneos|iphonesimulator) ;;
  *) echo "Usage: $0 [iphoneos|iphonesimulator] [arch]" >&2; exit 2 ;;
esac

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
jobs="$(sysctl -n hw.ncpu 2>/dev/null || nproc 2>/dev/null || echo 4)"

cmake -S "$root" -B "$root/build/$sdk" -G Ninja \
  -DCMAKE_SYSTEM_NAME=iOS \
  -DCMAKE_OSX_SYSROOT="$sdk" \
  -DCMAKE_OSX_ARCHITECTURES="$arch" \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_BUILD_TYPE=Release

cmake --build "$root/build/$sdk" --parallel "$jobs"
