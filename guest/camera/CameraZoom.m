// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <objc/runtime.h>

// fwprep publishes separate Camera2 streams. A physical wide stream already
// starts at 1x, even when a separate ultra wide stream is available.
static BOOL separateWideStream(NSArray *devices) {
  BOOL wide = NO;
  for (NSDictionary *device in devices) {
    if ([device[@"uniqueName"] isEqual:@"Back Dual Wide Camera"]) return NO;
    if ([device[@"uniqueName"] isEqual:@"Back Camera"] && [device[@"iDroidStream"] isEqual:@5])
      wide = YES;
  }
  return wide;
}

// CameraUI on D27 (24B156), observed in Camera on device. Position 0 is
// the rear camera. At graph rebuild Camera applies this multiplier again
// to the previous zoom, e.g. 1.05687 -> 2.11375, then clamps at 3x.
static double (*originalFactor)(id, SEL, NSInteger);
static double wideFactor(id self, SEL cmd, NSInteger position) {
  double factor = originalFactor(self, cmd, position);
  return position == 0 && factor == 2.0 ? 1.0 : factor;
}

__attribute__((constructor)) static void installCameraZoom(void) {
  @autoreleasepool {
    Method method = class_getInstanceMethod(NSClassFromString(@"CAMCaptureCapabilities"),
        NSSelectorFromString(@"superWideToWideZoomFactorForDevicePosition:"));
    if (!method || strcmp(method_getTypeEncoding(method), "d24@0:8q16")) return;
    NSDictionary *profile = [NSDictionary dictionaryWithContentsOfFile:
        @"/System/Library/PrivateFrameworks/CMCapture.framework/D27/AVCaptureSession.plist"];
    if (!separateWideStream(profile[@"AVCaptureDevices"])) return;
    originalFactor = (void *)method_setImplementation(method, (IMP)wideFactor);
  }
}
