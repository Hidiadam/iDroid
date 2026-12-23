// SPDX-License-Identifier: GPL-3.0-or-later

// The Metal device of this process: its class and what it says of itself.
//   metaldev        exit 0 for a usable device, 1 for no device, 2 if the background role is unavailable
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <stdio.h>

// IOGPU.framework's query at RenderBox startup, before the first foreground
// notification. A negative answer leaves NewTerm's SwiftUI terminal blank (#4366).
@protocol IOGPUDeviceRole <MTLDevice>
- (BOOL)supportsBackgroundAppRole;
@end

int main(void) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (!device) {
      printf("metaldev: no Metal device\n");
      return 1;
    }
    printf("metaldev: class %s, superclass %s\n", NSStringFromClass([device class]).UTF8String,
           NSStringFromClass([[device class] superclass]).UTF8String);
    printf("metaldev: name \"%s\", registry id %#llx\n", device.name.UTF8String, device.registryID);
    printf("metaldev: unified memory %d, max buffer length %lu, max threads per group %lu x %lu x %lu\n",
           device.hasUnifiedMemory, (unsigned long)device.maxBufferLength,
           (unsigned long)device.maxThreadsPerThreadgroup.width,
           (unsigned long)device.maxThreadsPerThreadgroup.height,
           (unsigned long)device.maxThreadsPerThreadgroup.depth);
    printf("metaldev: families apple7 %d, apple8 %d, common3 %d, metal3 %d\n",
           [device supportsFamily:MTLGPUFamilyApple7], [device supportsFamily:MTLGPUFamilyApple8],
           [device supportsFamily:MTLGPUFamilyCommon3], [device supportsFamily:MTLGPUFamilyMetal3]);
    if (![device respondsToSelector:@selector(supportsBackgroundAppRole)] ||
        ![(id<IOGPUDeviceRole>)device supportsBackgroundAppRole]) {
      printf("metaldev: background app role unavailable\n");
      return 2;
    }
  }
  printf("metaldev: done\n");
  return 0;
}
