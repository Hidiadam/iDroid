#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the VideoToolbox encoder plug-in (guest/airplay + guest/carplay, arm64e) into
# build/guest-airplay/H264H7.videoencoder, as it goes into the root's /System/Library/VideoEncoders.
# Registers HEVC in avconferenced (AirPlay mirroring) and, when --carplay exposes
# /dev/idroid-carplay-encoder, ftvc in airplayd (Wireless CarPlay).
set -eu
cd "$(dirname "$0")/.."
out=build/guest-airplay/H264H7.videoencoder
obj=build/guest-airplay/obj
mkdir -p "$obj"
trap 'rm -rf "$obj"' EXIT
if [ -n "${IPHONEOS_SDK:-}" ]; then
  cc() {
    xcrun clang -target arm64e-apple-ios16.0 -isysroot "$IPHONEOS_SDK" -O2 -Wall \
        -fvisibility=hidden -fno-objc-arc -fno-objc-msgsend-selector-stubs "$@"
  }
else
  cc() {
    xcrun --sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 -O2 -Wall \
        -fvisibility=hidden -fno-objc-arc -fno-objc-msgsend-selector-stubs "$@"
  }
fi
cc -c guest/airplay/plugin.m -o "$obj/plugin.o"
cc -c guest/camera/encoder.m -o "$obj/encoder.o"
cc -DIDROID_FTVC_ENCODER -c guest/camera/encoder.m -o "$obj/ftvc.o"
cc -c guest/carplay/display.m -o "$obj/display.o"
cc -dynamiclib -Wl,-not_for_dyld_shared_cache \
    -framework Foundation -framework CoreMedia -framework CoreVideo \
    -framework Accelerate -framework CoreFoundation -framework VideoToolbox \
    -Wl,-U,_CMBaseObjectGetDerivedStorage,-U,_CMDerivedObjectCreate \
    -Wl,-install_name,/System/Library/VideoEncoders/H264H7.videoencoder \
    "$obj/plugin.o" "$obj/encoder.o" "$obj/ftvc.o" "$obj/display.o" -o "$out"
codesign -fs - "$out"
