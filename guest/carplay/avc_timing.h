// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// H.264 sections 7.3.2.1.1 and E.1.1. Some decoders collect several
// pictures to estimate the frame rate when the VUI has no clock. A screen
// sharing session may have just one picture until the user interacts.
struct AvcBits {
  const uint8_t *data;
  size_t pos, end;
};

static unsigned avcRead(struct AvcBits *b, unsigned count) {
  if (b->pos + count > b->end) {
    b->pos = b->end + 1;
    return 0;
  }
  unsigned value = 0;
  while (count--) {
    size_t i = b->pos++;
    value = (value << 1) | ((b->data[i / 8] >> (7 - i % 8)) & 1);
  }
  return value;
}

static unsigned avcUE(struct AvcBits *b) {
  unsigned zeros = 0;
  while (!avcRead(b, 1)) {
    if (++zeros > 30 || b->pos > b->end) {
      b->pos = b->end + 1;
      return 0;
    }
  }
  return ((1u << zeros) - 1) + avcRead(b, zeros);
}

// Leave unsupported syntax and existing timing untouched. The bridge
// supplies progressive 8-bit 4:2:0 and does not require custom scaling lists.
static size_t avcTimingPosition(struct AvcBits *b) {
  unsigned profile = avcRead(b, 8);
  avcRead(b, 16);  // constraints and level
  avcUE(b);        // seq_parameter_set_id
  if (profile == 100) {
    if (avcUE(b) != 1 || avcUE(b) || avcUE(b) || avcRead(b, 2)) return 0;
  } else if (profile != 66 && profile != 77) {
    return 0;
  }
  avcUE(b);  // log2_max_frame_num_minus4
  unsigned poc = avcUE(b);
  if (!poc) avcUE(b);
  else if (poc != 2) return 0;
  avcUE(b);  // max_num_ref_frames
  avcRead(b, 1);
  avcUE(b);  // width
  avcUE(b);  // height
  if (!avcRead(b, 1)) return 0;  // frame_mbs_only_flag
  avcRead(b, 1);
  if (avcRead(b, 1))
    for (int i = 0; i < 4; ++i) avcUE(b);  // frame cropping
  if (!avcRead(b, 1)) return 0;  // vui_parameters_present_flag
  if (avcRead(b, 1) && avcRead(b, 8) == 255) avcRead(b, 32);
  if (avcRead(b, 1)) avcRead(b, 1);  // overscan
  if (avcRead(b, 1)) {
    avcRead(b, 4);  // video format and range
    if (avcRead(b, 1)) avcRead(b, 24);
  }
  if (avcRead(b, 1)) {
    avcUE(b);
    avcUE(b);
  }
  size_t flag = b->pos;
  if (avcRead(b, 1) || avcRead(b, 2)) return 0;  // timing present or HRD
  avcRead(b, 1);  // pic_struct_present_flag
  if (avcRead(b, 1)) {
    avcRead(b, 1);
    for (int i = 0; i < 6; ++i) avcUE(b);
  }
  return b->pos == b->end ? flag : 0;
}

// Input and output include the NAL header, without a start code. Return 0
// to use the original SPS. Run once at encoder creation, never per picture.
static size_t ftvcAvcTiming(const uint8_t *nal, size_t size, unsigned fps,
                               uint8_t *out, size_t capacity) {
  uint8_t rbsp[256];
  if (!nal || !out || size < 5 || size > sizeof(rbsp) || (nal[0] & 0x9f) != 7 ||
      !(nal[0] & 0x60) || !fps || fps > 240)
    return 0;
  size_t n = 0;
  unsigned zeros = 0;
  for (size_t i = 1; i < size; ++i) {
    if (zeros == 2 && nal[i] <= 3) {
      if (nal[i] != 3 || i + 1 == size || nal[i + 1] > 3) return 0;
      zeros = 0;
      continue;
    }
    rbsp[n++] = nal[i];
    zeros = nal[i] ? 0 : zeros + 1;
  }
  if (!rbsp[n - 1]) return 0;
  size_t stop = n * 8 - 1 - __builtin_ctz((unsigned)rbsp[n - 1]);
  struct AvcBits bits = {rbsp, 0, stop};
  size_t flag = avcTimingPosition(&bits);
  if (!flag || !capacity) return 0;

  // Insert num_units_in_tick=1, time_scale=2*fps, fixed_frame_rate_flag=0.
  // Preserve the remaining VUI bits and stop bit, then escape the new RBSP.
  uint64_t clock = (UINT64_C(1) << 32) | (2u * fps);
  size_t written = 1;
  out[0] = nal[0];
  zeros = 0;
  uint8_t byte = 0;
  for (size_t i = 0; i < (stop + 65 + 8) / 8 * 8; ++i) {
    unsigned bit = 0;
    if (i == flag) bit = 1;
    else if (i > flag && i <= flag + 64) bit = (clock >> (flag + 64 - i)) & 1;
    else if (i < flag || i > flag + 65) {
      size_t src = i < flag ? i : i - 65;
      if (src <= stop) bit = (rbsp[src / 8] >> (7 - src % 8)) & 1;
    }
    byte = (uint8_t)((byte << 1) | bit);
    if (i % 8 != 7) continue;
    if (zeros == 2 && byte <= 3) {
      if (written == capacity) return 0;
      out[written++] = 3;
      zeros = 0;
    }
    if (written == capacity) return 0;
    out[written++] = byte;
    zeros = byte ? 0 : zeros + 1;
  }
  return written;
}
