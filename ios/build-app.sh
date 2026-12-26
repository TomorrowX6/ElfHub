#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
mode="${1:-sim}"
arch="${2:-${IOS_ARCH:-arm64}}"
case "$mode" in
  sim) sdk=iphonesimulator; configuration=Debug ;;
  ipa) sdk=iphoneos; configuration=Release ;;
  *) echo "Usage: $0 [sim|ipa] [arch]" >&2; exit 2 ;;
esac

bash "$root/build-native.sh" "$sdk" "$arch"
python3 "$root/generate-catalog.py" \
  --catalog-dir "$root/build/Catalog" \
  --appicon-dir "$root/build/AppIcon" \
  --licenses-dir "$root/build/licenses"

fonts="$root/build/Fonts"
mkdir -p "$fonts"
font_url="https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004"
fetch_font() {
  local rel="$1" output="$2" checksum="$3"
  if ! printf '%s  %s\n' "$checksum" "$output" | shasum -a 256 -c -s 2>/dev/null; then
    local tmp="$output.tmp.$$"
    curl --fail --silent --show-error --location --retry 3 "$font_url/$rel" -o "$tmp"
    printf '%s  %s\n' "$checksum" "$tmp" | shasum -a 256 -c
    mv -f "$tmp" "$output"
  fi
}
fetch_font "Sans/OTC/NotoSansCJK-Regular.ttc" "$fonts/NotoSansCJK-Regular.ttc" "b76b0433203017ca80401b2ee0dd69350349871c4b19d504c34dbdd80541690a"
fetch_font "LICENSE" "$fonts/OFL.txt" "6a73f9541c2de74158c0e7cf6b0a58ef774f5a780bf191f2d7ec9cc53efe2bf2"

hvf_ldflags=""
ftoption="$root/build/$sdk/stage/include/freetype2/freetype/config/ftoption.h"
if [[ -f "$ftoption" ]] && grep -q '^#define FT_CONFIG_OPTION_HVF' "$ftoption"; then
  hvf_ldflags="-weak-lhvf"
fi

git_commit="$(git -C "$root" rev-parse HEAD 2>/dev/null || echo unknown)"

xcodegen generate --spec "$root/project.yml"

xcodebuild \
  -project "$root/ElfHub.xcodeproj" \
  -scheme ElfHub \
  -configuration "$configuration" \
  -sdk "$sdk" \
  -derivedDataPath "$root/build/app-$sdk" \
  ARCHS="$arch" \
  CODE_SIGNING_ALLOWED=NO \
  HVF_LDFLAGS="$hvf_ldflags" \
  CURRENT_PROJECT_VERSION="${IOS_BUILD_NUMBER:-1}" \
  ELFHUB_GIT_COMMIT="$git_commit" \
  MARKETING_VERSION="${IOS_MARKETING_VERSION:-1.1.28}" \
  build

app="$root/build/app-$sdk/Build/Products/$configuration-$sdk/ElfHub.app"
if [[ ! -d "$app" ]]; then
  echo "Expected built app bundle missing: $app" >&2
  exit 1
fi
if [[ ! -s "$app/Fonts/NotoSansCJK-Regular.ttc" ]]; then
  echo "Expected bundled CJK font missing: $app/Fonts/NotoSansCJK-Regular.ttc" >&2
  exit 1
fi

if [[ "$mode" == "ipa" ]]; then
  package="$(mktemp -d "$root/build/package.XXXXXX")"
  trap 'rm -rf "$package"' EXIT
  mkdir -p "$package/Payload"
  ditto "$app" "$package/Payload/ElfHub.app"
  if [[ -f "$package/Payload/ElfHub.app/ElfHub" ]]; then
    xcrun strip -x "$package/Payload/ElfHub.app/ElfHub"
  fi
  rm -f "$root/build/ElfHub.ipa"
  (cd "$package" && /usr/bin/zip -qry "$root/build/ElfHub.ipa" Payload)
  unzip -tq "$root/build/ElfHub.ipa"
  echo "Unsigned IPA: $root/build/ElfHub.ipa"
fi
