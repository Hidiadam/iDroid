// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <CoreFoundation/CoreFoundation.h>

// Supply a new, authorized, connected encoder stream for a CarPlay display,
// or return -1 to decline the session. Ownership of the descriptor passes to
// the encoder. Report the actual nominal frame rate of the selected encoder.
// The wire format after opening is the AVC camera mode 8 payload.
typedef int (*IDroidFtvcOpen)(int width, int height, unsigned *fps);

// Register the ftvc encoder with the given process-lifetime stream factory.
#ifdef __cplusplus
extern "C" {
#endif
OSStatus idroidRegisterFtvcEncoder(IDroidFtvcOpen openStream);
OSStatus idroidRegisterCarPlayDisplay(void);
#ifdef __cplusplus
}
#endif
