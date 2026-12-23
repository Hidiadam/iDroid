<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
# Apple TV 4K on Android (experimental)

iDroid can run **AppleTV14,1 (J255AP), tvOS 27.3 build 24K312**.
The app downloads and prepares it like the other systems, no computer needed: choose
**tvOS** on the welcome screen or **Settings → Device → Apple TV 4K**. The Android screen
becomes the remote. The separate `files/tv/` home keeps the phone, tablet, Mac and watch
guests intact.

## Requirements

- Use a device that can run the [GPU host](../gpu/README.md) with its stock Vulkan driver
  and an APK that carries the Watch Metal bundle, as the standard build does. The usual
  Android child process limit adjustment applies.
- Allow 26 GB free. The download is 5.0 GB and the installed system 13.6 GB. The download
  is deleted after the installation. An OTA file already on the phone needs 21 GB.

## The firmware

Apple publishes no IPSW of this build, only the full OTA update: an encrypted Apple Archive
whose blocks are compressed with LZRaven. `fwprep install -device AppleTV14,1` reads it in
place, as it does an IPSW's images:

- `tools/fwprep/ota.go` takes the System volume's files (`AssetData/payloadv2`) and the
  device tree out of the update, and rebases the shared cache as its files are written.
- `tools/fwprep/lzraven/` decodes LZRaven. A stream has no checksum of its own. The AEA
  archive's HMACs authenticate every block before it is decoded.
- `fwprep tv-graphics` makes the guest's Metal client of the Watch one the APK carries:
  it changes the platform in the binary and `Info.plist` and renews the ad hoc signature.
  The app runs it at every boot, so the client always matches its GPU host.
  [HomeView](homeview.md) uses the same client.

To look into an update on a computer:

```sh
scripts/build-fwprep.sh host
build/host/fwprep ota OTA.aea DEST DeviceTree.j255ap.im4p
```

## Using the remote

The first boot can take a minute. The TV is landscape.
The whole screen acts as a clickpad, including the area beside the picture.

| Action | Touch | Keyboard or D-pad |
| --- | --- | --- |
| Move focus | Swipe once in the direction of travel | Arrow |
| Select | Tap anywhere | Enter or center |
| Back | Android Back | Escape |
| TV button (Home by default) | Hold, then release | Home |
| Play/Pause | | Space or media Play/Pause |

For small text, spread two fingers to magnify the entire TV picture up to 4×.
Drag with both fingers to pan the enlarged picture. Pinch inward to fit and
recenter it. The picture moves only along edges that extend beyond the phone.
Lift both fingers before using the one-finger remote again. Zooming changes
only the view on Android, so the guest keeps its resolution and focus.

## On an external display

Connect a display over USB-C (the Android device must support video output) or cast to a
wireless one that Android offers as a second screen. The TV moves to it by itself and this
device stays the remote, with the same gestures except the two-finger zoom. It turns
upright when held so, and has buttons for Back and Home. A physical
keyboard, D-pad or controller works too. After 15 seconds without a touch this device's
screen goes dark. The remote keeps working in the dark, and any touch lights it again.

The button in the corner brings the picture back, or sends it out again. Unplugging the
display brings it back too. Keep iDroid in front: leaving the app or locking the device
ends the output. Android chooses the display's mode and scales the TV's picture to it. The
guest takes its refresh rate at boot, so connect the display before starting the TV to
use the display's rate. There is no sound, here as on the device itself.

Use the normal device switcher to return to another guest. Delete the TV from
Settings like any installed system.

## Limits

Use hardware rendering. Apple Account services, app installation, protected video,
Siri, HDMI mode switching and guest audio are outside this experiment.
