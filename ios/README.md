# ElfHub for iOS

Native iOS (iOS 15.0+) port of **ElfHub**, combining both **AI5WIN** (`ai5-sdl2`) and **AI6WIN** (`ai6_engine`) as isolated static engines inside a single SwiftUI launcher app.

## Requirements (macOS)

- Xcode 15+ with iOS SDK (`iphoneos` / `iphonesimulator`)
- CMake 3.24+, Ninja, XcodeGen (`brew install cmake ninja xcodegen`)
- Python 3 (optional Pillow; falls back to macOS `sips`)

## Build

```bash
# Build iOS Simulator app (Debug)
./ios/build-app.sh sim

# Build unsigned iOS Release IPA -> ios/build/ElfHub.ipa
./ios/build-app.sh ipa
```

## Verification & Smoke Tests

```bash
# Check marketing version consistency
python3 ios/Tests/check_marketing_version.py

# Check SDL2 UIKit patch recipes
python3 ios/Tests/test_lifecycle_patch.py

# Check isolated static engine exports (after build-native.sh)
python3 ios/Tests/test_engine_isolation.py

# Boot iPhone Simulator and run both AI5WIN & AI6WIN self-tests
./ios/Tests/run-simulator-smoke.sh
```
