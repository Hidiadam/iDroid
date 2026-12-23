<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# HomeView on Android (experimental)

This targets the tabletop HomeView, **HomeAccessory17,1 (J490AP), 27.3
build 24V669**. The system identifies itself as Apple TVOS but runs BreadBoard
on a square touch display. The wall model and HomePod are outside this port.

The app downloads and prepares it like the other systems, no computer needed: choose
**HomeView Software** on the welcome screen or **Settings → Device → Apple HomeView**.
It lives in `files/homeview/`, separate from Apple TV and the other guests.

## Requirements

- The device and the APK need what [Apple TV](tvos.md#requirements) needs. Use hardware
  rendering.
- Allow 29 GB free. The download is 7.4 GB and the installed system 14.1 GB. The download
  is deleted after the installation. An IPSW already on the phone
  (`HomeAccessory17,1,HomeAccessory17,2_27.3_24V669_Restore.ipsw`) needs 21.6 GB.

The firmware is an ordinary IPSW laid out as the watch's, with the shared cache on the
System volume. The guest's Metal client is made as [Apple TV's](tvos.md#the-firmware) is,
at every boot.

## Opening HomeView

If another guest is active, long-press the launcher icon, then choose **Settings → Device
→ Apple HomeView**. Touch the picture directly. Settings also deletes the system.

Swipe up from the bottom edge of the **square display**, above the lower
black margin, to open the launcher or return from an app. Swipe up from
inside the grid to scroll to Settings and Timers. Tap an icon to open it.
In Calendar, swipe vertically to change months. In Timers, tap a duration
to start, then use pause or cancel.

## Using a small screen

Android's auto-rotate and rotation lock control the window. The 1088 × 1088
picture stays upright in portrait and landscape. The side margins in
landscape preserve the square aspect ratio.

- Spread two fingers to zoom up to 4×. Drag with both fingers to pan.
  Pinch inward to fit the whole picture again.
- Tap the magnifier at bottom left to hold the framing and send two-finger
  gestures to the app. Tap again to adjust the view. HomeView starts with
  panel zoom enabled independently of the iPad setting.
- If the bottom of the guest is offscreen, zoom back out before swiping home.

## Limits

This is a single local guest profile. The User volume maps to a directory
in the guest, with no independent storage or security boundary. Account
sign-in, Home pairing, Siri, sound and network services are unverified.
Widgets may be blank or show offline data.
