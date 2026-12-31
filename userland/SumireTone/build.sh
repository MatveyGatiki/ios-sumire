#!/bin/bash
set -euo pipefail
out="$1"
test ! -e "$out" && test ! -L "$out" || exit 1
mkdir "$out"
bindir="$XCODE_ROOT/Toolchains/XcodeDefault.xctoolchain/usr/bin"
"$bindir/clang" -target arm64-apple-ios12.0 -isysroot "$IPHONEOS_SDK" -fobjc-arc -Oz \
    -Wall -Wextra -Werror -fvisibility=hidden -Wl,-dead_strip -Wl,-no_function_starts \
    -framework Foundation -framework AVFoundation -framework AudioToolbox -lsqlite3 \
    op2tone.m -o "$out/sumiretone"
"$bindir/strip" -x "$out/sumiretone"
codesign -s - --force --identifier org.oneios.sumire.tone "$out/sumiretone"
codesign --verify --strict "$out/sumiretone"
plutil -convert binary1 -o "$out/org.oneios.sumire.tone.plist" org.oneios.sumire.tone.plist
wc -c "$out/sumiretone"
shasum -a 256 "$out/sumiretone" "$out/org.oneios.sumire.tone.plist"
"$bindir/otool" -L "$out/sumiretone"
