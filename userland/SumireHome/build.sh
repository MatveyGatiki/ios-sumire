#!/bin/bash
set -euo pipefail
dir="$PWD/../ios-base/userland/OP2Metal"
out="$PWD/art-bundle/OP2Metal.bundle"
mkdir -p "$out"
"$XCODE_ROOT/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang" -target arm64-apple-ios12.0 -isysroot "$IPHONEOS_SDK" -bundle -fobjc-arc -Oz -Wl,-no_encryption -Wl,-headerpad,0x20 \
    -Wl,-dead_strip -Wl,-no_function_starts -Wl,-no_data_in_code_info -fvisibility=hidden \
    -I"$dir" -I"$dir/../op2mtl" -Wall -Werror -Wno-deprecated-declarations \
    "$PWD/src/OP2Metal.m" "$dir/op2_metallib.c" \
    -framework Foundation -framework Metal -framework QuartzCore -framework CoreGraphics -framework IOSurface -framework IOKit \
    -o "$out/OP2Metal"
cp "$dir/Info.plist" "$dir/OP2Metal.clients" "$out/"
"$XCODE_ROOT/Toolchains/XcodeDefault.xctoolchain/usr/bin/strip" -x "$out/OP2Metal"
codesign -s - --force "$out/OP2Metal"
codesign --verify --strict --verbose=2 "$out/OP2Metal"
wc -c "$out/OP2Metal"
shasum -a 256 "$out/OP2Metal"
