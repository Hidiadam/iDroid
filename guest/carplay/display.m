// SPDX-License-Identifier: GPL-3.0-or-later
// Built into H264H7.videoencoder for airplayd when --carplay is enabled.
// The kernel selects camera.sock mode 8 and checks the guest and executable
// before exposing or opening /dev/idroid-carplay-encoder.
#include "ftvc.h"
#include <fcntl.h>
#include <unistd.h>

static int openCarPlayStream(int width, int height, unsigned *fps) {
  (void)width;
  (void)height;
  *fps = 30;  // VideoEncoderLink's nominal clock, independent of the display refresh
  return open("/dev/idroid-carplay-encoder", O_RDWR | O_CLOEXEC);
}

OSStatus idroidRegisterCarPlayDisplay(void) {
  if (access("/dev/idroid-carplay-encoder", R_OK | W_OK) != 0) return 0;
  return idroidRegisterFtvcEncoder(openCarPlayStream);
}
