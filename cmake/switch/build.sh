#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "$0")/../.." && pwd)"
cd "$ROOT"

DEVKITPRO_IMAGE="devkitpro/devkita64:20260219@sha256:1fc388c3a0d34bd2045a6dadcb1020e069d5f876a187fd705de14b4440c00282"
BUILD_DIR="$ROOT/build/switch"
CMAKE_BUILD_DIR="$BUILD_DIR/native"
ARTIFACTS_DIR="$CMAKE_BUILD_DIR/artifacts"
ZIP_PATH="$BUILD_DIR/ElfHub-Switch.zip"

if [[ "${ELFHUB_SKIP_TESTS:-0}" != "1" ]]; then
    echo "==> Running ElfHub Switch host verification tests..."
    bash "$ROOT/cmake/switch/test-switch-hub.sh"
fi

GIT_COMMIT="${ELFHUB_GIT_COMMIT:-$(git rev-parse --short=12 HEAD 2>/dev/null || echo unknown)}"
GIT_TIMESTAMP="${ELFHUB_GIT_TIMESTAMP:-$(git show -s --format=%cs HEAD 2>/dev/null || echo unknown)}"
APP_VERSION="${ELFHUB_APP_VERSION:-1.1.28}"

mkdir -p "$BUILD_DIR"

build_inside_dkp() {
    export PATH="${DEVKITPRO:-/opt/devkitpro}/portlibs/switch/bin:${DEVKITPRO:-/opt/devkitpro}/devkitA64/bin:${DEVKITPRO:-/opt/devkitpro}/tools/bin:$PATH"
    local gen_args=()
    if command -v ninja >/dev/null 2>&1; then
        gen_args=(-G Ninja)
    fi
    aarch64-none-elf-cmake "${gen_args[@]}" \
        -S "$ROOT/cmake/switch" \
        -B "$CMAKE_BUILD_DIR" \
        -DCMAKE_BUILD_TYPE=Release \
        -DELFHUB_APP_VERSION="$APP_VERSION" \
        -DELFHUB_GIT_COMMIT="$GIT_COMMIT" \
        -DELFHUB_GIT_TIMESTAMP="$GIT_TIMESTAMP"
    cmake --build "$CMAKE_BUILD_DIR" --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc 2>/dev/null || echo 2)}"
}

if command -v aarch64-none-elf-cmake >/dev/null 2>&1; then
    echo "==> Building Switch NROs directly inside devkitA64 environment..."
    build_inside_dkp
elif [[ -x "${DEVKITPRO:-/opt/devkitpro}/portlibs/switch/bin/aarch64-none-elf-cmake" ]]; then
    echo "==> Building Switch NROs using local DEVKITPRO toolchain..."
    build_inside_dkp
else
    if ! command -v docker >/dev/null 2>&1; then
        echo "ERROR: Neither devkitA64 (aarch64-none-elf-cmake) nor docker is available." >&2
        exit 1
    fi
    echo "==> Building Switch NROs inside pinned container: $DEVKITPRO_IMAGE"
    docker run --rm -u "$(id -u):$(id -g)" -v "$ROOT:/src" -w /src \
        "$DEVKITPRO_IMAGE" bash -euc '
            export PATH="$DEVKITPRO/portlibs/switch/bin:$DEVKITPRO/devkitA64/bin:$DEVKITPRO/tools/bin:$PATH"
            gen_args=()
            if command -v ninja >/dev/null 2>&1; then
                gen_args=(-G Ninja)
            fi
            aarch64-none-elf-cmake "${gen_args[@]}" \
                -S /src/cmake/switch \
                -B /src/build/switch/native \
                -DCMAKE_BUILD_TYPE=Release \
                -DELFHUB_APP_VERSION="$1" \
                -DELFHUB_GIT_COMMIT="$2" \
                -DELFHUB_GIT_TIMESTAMP="$3"
            cmake --build /src/build/switch/native --parallel "${CMAKE_BUILD_PARALLEL_LEVEL:-$(nproc)}"
        ' -- "$APP_VERSION" "$GIT_COMMIT" "$GIT_TIMESTAMP"
fi

echo "==> Verifying NRO0 magic headers on all 3 NROs..."
for nro in ElfHub.nro ai5win.nro ai6win.nro; do
    path="$ARTIFACTS_DIR/$nro"
    if [[ ! -s "$path" ]]; then
        echo "ERROR: Missing or empty NRO artifact: $path" >&2
        exit 1
    fi
    magic="$(dd if="$path" bs=1 skip=16 count=4 status=none)"
    if [[ "$magic" != "NRO0" ]]; then
        echo "ERROR: Invalid NRO0 header in $path (got '$magic')" >&2
        exit 1
    fi
    printf '  OK: %-12s (%s bytes, NRO0 verified)\n' "$nro" "$(wc -c < "$path")"
done

echo "==> Packaging ElfHub-Switch.zip..."
STAGE="$(mktemp -d "$BUILD_DIR/package.XXXXXX")"
trap 'rm -rf -- "$STAGE"' EXIT
mkdir -p "$STAGE/switch"
install -m 644 "$ARTIFACTS_DIR/ElfHub.nro" "$STAGE/switch/ElfHub.nro"
install -m 644 "$ARTIFACTS_DIR/ai5win.nro" "$STAGE/switch/ai5win.nro"
install -m 644 "$ARTIFACTS_DIR/ai6win.nro" "$STAGE/switch/ai6win.nro"

(cd "$STAGE" && zip -qr "$STAGE/ElfHub-Switch.zip" switch)
unzip -tq "$STAGE/ElfHub-Switch.zip"
mv -f "$STAGE/ElfHub-Switch.zip" "$ZIP_PATH"

echo "==> Switch release package ready: $ZIP_PATH"
