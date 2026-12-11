#!/bin/bash
set -euo pipefail
cd "$HOME/xnu-work/xnu-diagnostic"
grep -n 'case 97:.*Sumire diagnostic' iokit/Kernel/arm/OP2Framebuffer.cpp
developer=/Applications/Xcode.app/Contents/Developer
ios="$developer/Platforms/iPhoneOS.platform/Developer/SDKs/iPhoneOS.sdk"
host="$developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX10.14.sdk"
test -f "$ios/SDKSettings.plist"
test -f "$host/SDKSettings.plist"
sdk=$(/usr/libexec/PlistBuddy -c 'Print :Version' "$ios/SDKSettings.plist")
export PATH="$developer/usr/bin:$PATH"
ARCH_STRING_FOR_CURRENT_MACHINE_CONFIG=arm64 "$developer/usr/bin/make" -j4 BUILD_STATIC_LINK=0 \
  SDKROOT="$ios" SDKVERSION="$sdk" HOST_OS_VERSION=10.14 HOST_SDKROOT="$host" PLATFORM=iPhoneOS \
  XCRUN="$HOME/bin/xcrun-sumire" SDKROOT_RESOLVED="$ios" HOST_SDKROOT_RESOLVED="$host" \
  EMBEDDED_DEVICE_MAP="sh $HOME/ios-sumire/tools/embedded-device-map-sumire.sh" EDM_DBPATH=/dev/null \
  INCFLAGS_SDK="-I$ios/usr/include -I$ios/usr/local/include/kernel" \
  ARCH_CONFIGS=ARM64 KERNEL_CONFIGS=DEVELOPMENT MACHINE_CONFIGS=SUMIRE \
  > "$HOME/xnu-work/build-scanout.log" 2>&1 || { tail -60 "$HOME/xnu-work/build-scanout.log"; exit 1; }
tail -18 "$HOME/xnu-work/build-scanout.log"
kernel=BUILD/obj/DEVELOPMENT_ARM64_SUMIRE/mach.development.sumire
shasum -a 256 "$kernel"