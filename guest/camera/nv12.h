// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <Accelerate/Accelerate.h>
#include <CoreVideo/CoreVideo.h>

// The caller locks the BGRA destination and supplies equally sized NV12 input.
static inline bool nv12_to_bgra(const vImage_Buffer planes[2], CVPixelBufferRef image,
                               const vImage_YpCbCrToARGBMatrix *coefficients, bool full) {
  vImage_YpCbCrPixelRange range = {full ? 0 : 16, 128, full ? 255 : 235, full ? 255 : 240,
                                  255, 0, 255, 0};
  vImage_YpCbCrToARGB info;
  if (vImageConvert_YpCbCrToARGB_GenerateConversion(coefficients, &range, &info,
                                                    kvImage420Yp8_CbCr8, kvImageARGB8888, 0))
    return false;

  vImage_Buffer output = {CVPixelBufferGetBaseAddress(image), CVPixelBufferGetHeight(image),
                          CVPixelBufferGetWidth(image), CVPixelBufferGetBytesPerRow(image)};
  const uint8_t bgra[] = {3, 2, 1, 0};
  vImage_Error err = vImageConvert_420Yp8_CbCr8ToARGB8888(
      &planes[0], &planes[1], &output, &info, bgra, 255, kvImageDoNotTile);
  return err == kvImageNoError;
}
