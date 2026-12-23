// SPDX-License-Identifier: GPL-3.0-or-later
#import "../../guest/camera/CameraZoom.m"
#include <assert.h>

static double reported;
static double factor(id self, SEL cmd, NSInteger position) { return reported; }

int main(void) {
  @autoreleasepool {
    NSDictionary *wide = @{@"uniqueName": @"Back Camera", @"iDroidStream": @5};
    NSDictionary *dual = @{@"uniqueName": @"Back Dual Wide Camera"};
    NSDictionary *ultra = @{@"uniqueName": @"Back Ultra Wide Camera"};
    assert(!separateWideStream(nil));
    assert(!separateWideStream(@[ultra]));
    assert(!separateWideStream(@[@{@"uniqueName": @"Back Camera"}]));
    assert(!separateWideStream(@[wide, dual]));
    assert(separateWideStream(@[wide, ultra]));

    originalFactor = factor;
    reported = 2;
    double zoom = 1.3;
    for (int i = 0; i < 2; ++i) zoom *= wideFactor(nil, NULL, 0);
    assert(zoom == 1.3);
    assert(wideFactor(nil, NULL, 1) == 2);
    reported = 1.5;
    assert(wideFactor(nil, NULL, 0) == 1.5);
  }
}
