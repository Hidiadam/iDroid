#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later

# Builds the location daemon (guest/location, arm64e, iOS and macOS SDKs) into
# build/guest-location/idroid-location and idroid-location-mac, ad hoc signed with its
# entitlements. The app puts it into the root's /usr/libexec at every boot (GuestFiles)
# and fwprep registers its job. Built and signed in a temporary directory and moved into
# place only once both are done: a binary without its entitlements could read no fix.
set -eu
cd "$(dirname "$0")/.."
O=build/guest-location
mkdir -p "$O"
T=$(mktemp -d "$O/.build.XXXXXX")
trap 'rm -rf "$T"' EXIT
xcrun -sdk iphoneos clang -arch arm64e -miphoneos-version-min=27.0 -O1 -Wall -fobjc-arc \
  -framework Foundation -framework CoreLocation -framework ExternalAccessory \
  guest/location/idroid-location.m -o "$T/idroid-location"
codesign -f -s - --entitlements guest/location/entitlements.plist "$T/idroid-location"

xcrun -sdk macosx clang -arch arm64e -mmacosx-version-min=27.0 -O1 -Wall -fobjc-arc \
  -framework Foundation -framework CoreLocation -framework ExternalAccessory \
  guest/location/idroid-location.m -o "$T/idroid-location-mac"
codesign -f -s - --entitlements guest/location/entitlements.plist "$T/idroid-location-mac"

mv -f "$T/idroid-location" "$O/idroid-location"
mv -f "$T/idroid-location-mac" "$O/idroid-location-mac"
ls -l "$O/idroid-location" "$O/idroid-location-mac"
