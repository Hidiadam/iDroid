// SPDX-License-Identifier: GPL-3.0-or-later
// The SPS comes from an S25+ MediaCodec encoding synthetic 1920x1080 NV12 bars.
// Reference NALs use FFmpeg's h264_metadata=tick_rate=120/1:fixed_frame_rate_flag=0
// at 60 fps, or tick_rate=60/1 at 30 fps.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../guest/carplay/avc_timing.h"

static const uint8_t sps[] = {
    0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
    0x2c, 0xd4, 0x18, 0x18, 0x14, 0x1b, 0x42, 0x84, 0xd4,
};

static void check(const uint8_t* input, size_t size, unsigned fps,
                  const uint8_t* expected, size_t length) {
  uint8_t out[64];
  assert(length < sizeof out);
  for (size_t n = 0; n < size; ++n)
    assert(!ftvcAvcTiming(input, n, fps, out, sizeof out));
  for (size_t capacity = 0; capacity < length; ++capacity) {
    memset(out, 0xa5, sizeof out);
    assert(!ftvcAvcTiming(input, size, fps, out, capacity));
    for (size_t j = capacity; j < sizeof out; ++j) assert(out[j] == 0xa5);
  }
  memset(out, 0xa5, sizeof out);
  assert(ftvcAvcTiming(input, size, fps, out, length) == length);
  assert(!memcmp(out, expected, length) && out[length] == 0xa5);
  // An existing clock must win, even with a different requested rate.
  assert(!ftvcAvcTiming(expected, length, fps == 60 ? 30 : 60, out, sizeof out));
}

int main(void) {
  uint8_t timed[] = {
      0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
      0x2c, 0xd4, 0x18, 0x18, 0x15, 0x00, 0x00, 0x03, 0x00, 0x01,
      0x00, 0x00, 0x03, 0x00, 0x78, 0x0d, 0xa1, 0x42, 0x6a,
  };
  check(sps, sizeof sps, 60, timed, sizeof timed);
  timed[24] = 0x3c;  // time_scale = 60, num_units_in_tick = 1
  check(sps, sizeof sps, 30, timed, sizeof timed);

  // Drop the optional video signal fields. The clock now starts mid-byte.
  const uint8_t no_signal[] = {
      0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
      0x2c, 0x03, 0x68, 0x50, 0x9a, 0x80,
  };
  const uint8_t unaligned[] = {
      0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
      0x2c, 0x20, 0x00, 0x00, 0x03, 0x00, 0x20, 0x00, 0x00, 0x0f,
      0x01, 0xb4, 0x28, 0x4d, 0x40,
  };
  check(no_signal, sizeof no_signal, 60, unaligned, sizeof unaligned);

  // FFmpeg sample_aspect_ratio=256/1 places an emulation prevention byte
  // in the extended SAR. It must survive the round trip, once only.
  uint8_t escaped[] = {
      0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
      0x2f, 0xfe, 0x02, 0x00, 0x00, 0x03, 0x02, 0xd4, 0x18, 0x18,
      0x14, 0x1b, 0x42, 0x84, 0xd4,
  };
  const uint8_t with_sar[] = {
      0x67, 0x64, 0x00, 0x2a, 0xac, 0xb4, 0x03, 0xc0, 0x11, 0x3f,
      0x2f, 0xfe, 0x02, 0x00, 0x00, 0x03, 0x02, 0xd4, 0x18, 0x18,
      0x15, 0x00, 0x00, 0x03, 0x00, 0x01, 0x00, 0x00, 0x03, 0x00,
      0x78, 0x0d, 0xa1, 0x42, 0x6a,
  };
  check(escaped, sizeof escaped, 60, with_sar, sizeof with_sar);

  uint8_t out[64];
  escaped[16] = 4;  // 00 00 03 04 is not a valid escape
  assert(!ftvcAvcTiming(escaped, sizeof escaped, 60, out, sizeof out));
  assert(!ftvcAvcTiming(sps, sizeof sps, 0, out, sizeof out));
  assert(!ftvcAvcTiming(sps, sizeof sps, UINT32_MAX, out, sizeof out));
  uint8_t other[sizeof sps];
  memcpy(other, sps, sizeof sps);
  other[10] = 0x2a;  // vui_parameters_present_flag = 0 followed by rbsp_stop_one_bit
  assert(!ftvcAvcTiming(other, 11, 60, out, sizeof out));
  other[10] = sps[10];
  other[0] = 0x68;  // PPS
  assert(!ftvcAvcTiming(other, sizeof other, 60, out, sizeof out));
  other[0] = sps[0];
  other[1] = 110;  // High 10, not a supported profile
  assert(!ftvcAvcTiming(other, sizeof other, 60, out, sizeof out));
  puts("ftvc AVC: SPS timing, emulation prevention, truncation and bounds passed");
}
