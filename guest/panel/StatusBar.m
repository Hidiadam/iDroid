// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#include <string.h>

// Observed in SpringBoard on 24B156. The fixed-notch provider returns Nil
// for 780x1688 at 2x. Split1170 lays out the same 390-point wide screen.
static Class (*originalProvider)(id, SEL, id, id);
static Class fallback;

static Class provider(id self, SEL cmd, id screen, id info) {
  return originalProvider(self, cmd, screen, info) ?: fallback;
}

__attribute__((constructor)) static void installStatusBar(void) {
  @autoreleasepool {
    Class fixed = NSClassFromString(@"STUIStatusBarVisualProvider_FixedSplit");
    fallback = NSClassFromString(@"STUIStatusBarVisualProvider_Split1170");
    if (!fixed || !fallback) return;
    SEL selectProvider = NSSelectorFromString(@"visualProviderSubclassForScreen:visualProviderInfo:");
    Method method = class_getInstanceMethod(object_getClass(fixed), selectProvider);
    if (!method || strcmp(method_getTypeEncoding(method), "#32@0:8@16@24")) return;
    originalProvider = (void *)method_setImplementation(method, (IMP)provider);
  }
}
