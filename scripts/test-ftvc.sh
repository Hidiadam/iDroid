#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# macOS only. No device, firmware, camera, or VideoToolbox registration.
set -eu
cd "$(dirname "$0")/.."
out=build/ftvc
mkdir -p "$out"
xcrun --sdk macosx clang -O2 -Wall -Wextra -Werror \
    tests/host/ftvctimingtest.c -o "$out/ftvctimingtest"
"$out/ftvctimingtest"
for mode in factory plugin; do
  set --
  if [ "$mode" = plugin ]; then set -- -DTEST_INTEGRATED_FTVC; fi
  xcrun --sdk macosx clang -O2 -Wall -Werror -fno-objc-arc "$@" \
      -framework Foundation -framework CoreVideo -framework CoreMedia \
      -framework Accelerate -framework VideoToolbox \
      tests/host/FtvcEncoderTest.m -o "$out/ftvcencodertest-$mode"
  "$out/ftvcencodertest-$mode"
done
