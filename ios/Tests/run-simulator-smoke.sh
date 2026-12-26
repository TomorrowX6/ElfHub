#!/usr/bin/env bash
set -euo pipefail

ios="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
bundle="io.github.elfhub"
skip_build=0
device=""

while [[ $# -gt 0 ]]; do
  case "$1" in
    --skip-build) skip_build=1; shift ;;
    *) device="$1"; shift ;;
  esac
done

if [[ "$skip_build" -eq 0 ]]; then
  bash "$ios/build-app.sh" sim
fi

app="$ios/build/app-iphonesimulator/Build/Products/Debug-iphonesimulator/ElfHub.app"
if [[ ! -d "$app" ]]; then
  echo "Missing built simulator app: $app" >&2
  exit 1
fi
if [[ ! -s "$app/Fonts/NotoSansCJK-Regular.ttc" ]]; then
  echo "Missing bundled CJK font in simulator app: $app/Fonts/NotoSansCJK-Regular.ttc" >&2
  exit 1
fi

if [[ -z "$device" ]]; then
  device="$(xcrun simctl list devices available -j | python3 -c '
import json, re, sys
devices = json.load(sys.stdin)["devices"]
runtimes = []
for runtime, entries in devices.items():
    m = re.search(r"\.iOS-(\d+)-(\d+)(?:-(\d+))?$", runtime)
    if m:
        ver = (int(m.group(1)), int(m.group(2)), int(m.group(3) or 0))
        runtimes.append((ver, entries))
for _, entries in sorted(runtimes, key=lambda x: x[0], reverse=True):
    iphone = next(
        (d["udid"] for d in entries if d.get("isAvailable", True) and d["name"].startswith("iPhone")),
        None,
    )
    if iphone:
        print(iphone)
        break
else:
    sys.exit("No available iPhone simulator")
')"
fi

scratch="$(mktemp -d "${TMPDIR:-/tmp}/elfhub-sim-smoke.XXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT

xcrun simctl bootstatus "$device" -b
xcrun simctl install "$device" "$app"
container="$(xcrun simctl get_app_container "$device" "$bundle" data)"

run_smoke() {
  local mode="$1"
  local shot="$container/Documents/${mode}.bmp"
  rm -f "$shot" "$container/Documents/.${mode}.bmp"

  echo "Launching ${bundle} --${mode} on simulator ${device}..."
  xcrun simctl launch --terminate-running-process \
    --stdout="$scratch/$mode.stdout" \
    --stderr="$scratch/$mode.stderr" \
    "$device" "$bundle" "--${mode}"

  for ((attempt = 0; attempt < 45; attempt++)); do
    if [[ -s "$shot" ]]; then
      file "$shot" | grep -F 'PC bitmap'
      xcrun simctl terminate "$device" "$bundle" >/dev/null 2>&1 || true
      echo "PASS: ${mode} produced valid BMP at ${shot}"
      return 0
    fi
    sleep 1
  done

  echo "FAIL: ${mode} did not produce a valid BMP within 45s" >&2
  tail -n 100 "$scratch/$mode.stdout" "$scratch/$mode.stderr" || true
  xcrun simctl spawn "$device" log show --last 3m --predicate 'process == "ElfHub"' || true
  return 1
}

run_smoke ai5-selftest
run_smoke ai6-selftest
echo "All ElfHub iOS Simulator smoke tests passed."
