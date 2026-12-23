// SPDX-License-Identifier: GPL-3.0-or-later

// Hardware video encoders hosted in VideoToolbox's plug-in slot H264H7.videoencoder, which the
// phone's firmware does not carry. Every process that looks for encoders loads this plug-in and
// calls H264H7EncoderRegister():
// - avconferenced gets the HEVC encoder for AirPlay screen mirroring;
// - airplayd gets the ftvc AVC encoder for Wireless CarPlay when --carplay exposes
//   /dev/idroid-carplay-encoder.
// Both paths reuse guest/camera/encoder.m and send frames to the Android app's MediaCodec.
#include <CoreMedia/CoreMedia.h>
#include <stdlib.h>
#include <string.h>

#include "../camera/encoder.h"
#include "../carplay/ftvc.h"

__attribute__((visibility("default"))) void H264H7EncoderRegister(void) {
  const char *prog = getprogname();
  if (!prog) return;
  // ikernel opens the app's encoder for avconferenced alone (open_screen_encoder).
  if (!strcmp(prog, "avconferenced")) {
    // The ID VideoProcessing asks for, which is the firmware's own encoder's: that one is not
    // there without Apple's hardware.
    registerVideoEncoder(kCMVideoCodecType_HEVC, @"com.apple.videotoolbox.videoencoder.hevc");
    return;
  }
  // ikernel exposes /dev/idroid-carplay-encoder to airplayd alone when --carplay is enabled.
  if (!strcmp(prog, "airplayd")) idroidRegisterCarPlayDisplay();
}
