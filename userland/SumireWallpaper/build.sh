#!/bin/bash
# Build a standalone Settings module, without linking it into a system process.
set -euo pipefail
out="${1:?new output directory}/Wallpaper.bundle"
test ! -e "$out" && test ! -L "$out" || exit 1
mkdir -p "$out"
cd "$(dirname "$0")"
plutil -convert binary1 -o "$out/Info.plist" Info.plist
clang -target arm64-apple-ios12.0 -isysroot "$IPHONEOS_SDK" -bundle -fobjc-arc -Oz \
    -Wl,-dead_strip -fvisibility=hidden -Wall -Wextra -Werror -Wno-deprecated-declarations \
    SumireWallpaper.m Wallpaper.tbd Preferences.tbd -framework UIKit -framework Foundation -framework ImageIO \
    -framework CoreGraphics -framework IOKit -o "$out/SumireWallpaper"
strip -x "$out/SumireWallpaper"
nm -um "$out/SumireWallpaper" | grep -F '_OBJC_IVAR_$_PSListController._specifiers (from Preferences)'
codesign -s - --force "$out"
codesign --verify --strict --verbose=2 "$out"
codesign --verify --strict "$out/SumireWallpaper"
plutil -lint "$out/Info.plist"
wc -c "$out/SumireWallpaper"
shasum -a 256 "$out/SumireWallpaper"
