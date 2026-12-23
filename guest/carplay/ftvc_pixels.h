// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#import <Accelerate/Accelerate.h>
#import <CoreVideo/CoreVideo.h>
#include <dispatch/dispatch.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// The display on 24B156 gives ftvc full-range NV12 (420f). The Android
// hardware encoder expects video range (420v). Convert while copying into
// the packed wire buffer, without touching the source or its row padding.
static bool ftvcPack(CVPixelBufferRef pixel, uint8_t *dst, size_t width, size_t height) {
  OSType format = CVPixelBufferGetPixelFormatType(pixel);
  bool full = format == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
  if ((!full && format != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange) ||
      CVPixelBufferGetPlaneCount(pixel) != 2) return false;
  static uint8_t levels[2][256];
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    for (unsigned i = 0; i < 256; ++i) {
      levels[0][i] = 16 + (i * 219 + 127) / 255;
      levels[1][i] = 16 + (i * 224 + 127) / 255;
    }
  });
  for (size_t plane = 0; plane < 2; ++plane) {
    uint8_t *src = CVPixelBufferGetBaseAddressOfPlane(pixel, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, plane), rows = height >> plane;
    if (!src || stride < width || CVPixelBufferGetHeightOfPlane(pixel, plane) < rows) return false;
    if (full) {
      vImage_Buffer in = {src, rows, width, stride}, out = {dst, rows, width, width};
      if (vImageTableLookUp_Planar8(&in, &out, levels[plane], kvImageNoFlags) != kvImageNoError) {
        for (size_t y = 0; y < rows; ++y)
          for (size_t x = 0; x < width; ++x) dst[y * width + x] = levels[plane][src[y * stride + x]];
      }
    } else {
      for (size_t y = 0; y < rows; ++y) memcpy(dst + y * width, src + y * stride, width);
    }
    dst += width * rows;
  }
  return true;
}
