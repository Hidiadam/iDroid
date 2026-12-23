// SPDX-License-Identifier: GPL-3.0-or-later
// On macOS: clang tests/host/CameraOutputsTest.m -framework Foundation -framework CoreMedia
//   -framework CoreVideo -framework Accelerate -o /tmp/camera-outputs && /tmp/camera-outputs
#import "../../guest/camera/provider.m"
#include <assert.h>

// Stand in for the private object factory. The pump and pixel pools are real.
static struct StreamState state;
void *CMBaseObjectGetDerivedStorage(CFTypeRef stream) { return &state; }
const void *FigCaptureDeviceGetClassID(void) { abort(); }
const void *FigCaptureStreamGetClassID(void) { abort(); }
int CMDerivedObjectCreate(CFAllocatorRef a, const void *b, const void *c, CFTypeRef *d) { abort(); }
void registerVideoEncoder(OSType codec, NSString *identifier) {}
bool cameraEncoderStarting(void) { return false; }

static NSDictionary *pool_config(int width, int height, OSType format) {
  NSDictionary *attrs = @{(id)kCVPixelBufferWidthKey: @(width),
                          (id)kCVPixelBufferHeightKey: @(height),
                          (id)kCVPixelBufferPixelFormatTypeKey: @(format)};
  CVPixelBufferPoolRef pool = NULL;
  assert(!CVPixelBufferPoolCreate(NULL, NULL, (CFDictionaryRef)attrs, &pool));
  NSDictionary *config = @{@"BufferPool": (id)pool};
  CVPixelBufferPoolRelease(pool);
  return config;
}

static NSDictionary *configuration(int width, int height) {
  return pool_config(width, height, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange);
}

static void test_dynamic_outputs(void) {
  @autoreleasepool {
    CFTypeRef stream = CFSTR("test");
    pthread_mutex_init(&state.lock, NULL);
    pthread_cond_init(&state.done, NULL);
    state.lockInit = true;
    __block int previews = 0, frames = 0, photos = 0;
    __block CMTime previewTime = kCMTimeInvalid;
    NSDictionary *previewOnly = @{@"PrimaryScaler": @YES, @"StillImage": @YES, @"Extra": @NO};
    NSDictionary *both = @{@"PrimaryScaler": @YES, @"StillImage": @YES, @"Extra": @YES};
    FrameHandler preview = ^(CVPixelBufferRef image, CMTime pts) {
      assert(CVPixelBufferGetWidth(image) == 1440);
      previewTime = pts;
      if (++previews == 1)
        set(stream, CFSTR("VideoOutputsEnabled"), (CFTypeRef)both);
    };
    FrameHandler data = ^(CVPixelBufferRef image, CMTime pts) {
      assert(CVPixelBufferGetWidth(image) == 640 && CVPixelBufferGetHeight(image) == 480);
      assert(CMTIME_IS_VALID(pts) && CMTimeCompare(pts, previewTime) == 0);
      assert(!CVPixelBufferLockBaseAddress(image, kCVPixelBufferLock_ReadOnly));
      assert(*(uint8_t *)CVPixelBufferGetBaseAddressOfPlane(image, 0) == 42);
      CVPixelBufferUnlockBaseAddress(image, kCVPixelBufferLock_ReadOnly);
      if (++frames == 2)
        set(stream, CFSTR("VideoOutputsEnabled"), (CFTypeRef)previewOnly);
    };
    FrameHandler photo = ^(CVPixelBufferRef image, CMTime pts) { photos++; };
    NSDictionary *handlers = @{@"PrimaryScaler": @{@"PixelBufferHandler": [[preview copy] autorelease]},
                               @"Extra": @{@"PixelBufferHandler": [[data copy] autorelease]},
                               @"StillImage": @{@"PixelBufferHandler": [[photo copy] autorelease]}};
    NSDictionary *configs = @{@"PrimaryScaler": configuration(1440, 1080),
                              @"Extra": configuration(640, 480), @"StillImage": configuration(16, 16)};
    set(stream, CFSTR("VideoOutputHandlers"), (CFTypeRef)handlers);
    set(stream, CFSTR("VideoOutputConfigurations"), (CFTypeRef)configs);
    set(stream, CFSTR("VideoOutputsEnabled"), (CFTypeRef)previewOnly);

    FILE *input = tmpfile();
    assert(input);
    struct FrameSize sizes[] = {{1440, 1080}, {16, 16}};
    assert(fwrite(sizes, sizeof sizes, 1, input) == 1);
    uint8_t *pixels = malloc(1440 * 1080 * 3 / 2);
    memset(pixels, 42, 1440 * 1080 * 3 / 2);
    for (int i = 0; i < 5; ++i) {
      uint8_t tag = i == 2;
      int64_t ts = 1000000000LL + i * 33333333LL;
      assert(fwrite(&tag, 1, 1, input) == 1);
      assert(fwrite(&ts, sizeof ts, 1, input) == 1);
      assert(fwrite(pixels, sizes[tag].width * sizes[tag].height * 3 / 2, 1, input) == 1);
    }
    free(pixels);
    rewind(input);
    state.control = dup(fileno(input)) + 1;
    state.pumping = true;
    pump(CFRetain(stream), dup(fileno(input)), state.session, CFSTR("PortTypeFront"));
    fclose(input);
    assert(previews == 4 && frames == 2 && photos == 1);
    stream_dispose(stream);
  }
}

static void init_stream(void) {
  assert(!state.lockInit && !state.properties);
  pthread_mutex_init(&state.lock, NULL);
  pthread_cond_init(&state.done, NULL);
  state.lockInit = true;
}

static FILE *small_frames(bool zeroTimestamps) {
  FILE *input = tmpfile();
  assert(input);
  struct FrameSize sizes[] = {{16, 16}, {16, 16}};
  assert(fwrite(sizes, sizeof sizes, 1, input) == 1);
  uint8_t pixels[16 * 16 * 3 / 2];
  memset(pixels, 42, sizeof pixels);
  for (int i = 0; i < 3; ++i) {
    uint8_t tag = 0;
    int64_t ts = zeroTimestamps ? (i < 2 ? 0 : 1000000000000LL)
                                : 1000000000LL + i * 33333333LL;
    assert(fwrite(&tag, 1, 1, input) == 1);
    assert(fwrite(&ts, sizeof ts, 1, input) == 1);
    assert(fwrite(pixels, sizeof pixels, 1, input) == 1);
  }
  return input;
}

static void run_small_frames(CFTypeRef stream, bool zeroTimestamps) {
  FILE *input = small_frames(zeroTimestamps);
  rewind(input);
  state.control = dup(fileno(input)) + 1;
  state.pumping = true;
  pump(CFRetain(stream), dup(fileno(input)), state.session, CFSTR("PortTypeFront"));
  fclose(input);
}

static void test_zero_timestamps(void) {
  init_stream();
  CFTypeRef stream = CFSTR("zero-timestamps");
  __block CMTime frameTime = kCMTimeInvalid;
  __block int previews = 0, extra = 0;
  CMTime before = CMClockGetTime(CMClockGetHostTimeClock());
  FrameHandler preview = ^(CVPixelBufferRef pixel, CMTime pts) {
    assert(CMTIME_IS_VALID(pts));
    frameTime = pts;
    previews++;
  };
  FrameHandler data = ^(CVPixelBufferRef pixel, CMTime pts) {
    assert(CMTimeCompare(pts, frameTime) == 0);
    extra++;
  };
  set(stream, CFSTR("VideoOutputsEnabled"), (CFTypeRef)@{@"PrimaryScaler": @YES, @"Extra": @YES});
  set(stream, CFSTR("VideoOutputHandlers"), (CFTypeRef)@{
      @"PrimaryScaler": @{@"PixelBufferHandler": [[preview copy] autorelease]},
      @"Extra": @{@"PixelBufferHandler": [[data copy] autorelease]}});
  set(stream, CFSTR("VideoOutputConfigurations"), (CFTypeRef)@{
      @"PrimaryScaler": configuration(16, 16), @"Extra": configuration(16, 16)});
  run_small_frames(stream, true);
  CMTime after = CMClockGetTime(CMClockGetHostTimeClock());
  assert(previews == 3 && extra == 3);
  // The first nonzero camera timestamp reanchors; it is not an absolute offset from zero.
  assert(CMTimeCompare(frameTime, before) >= 0 && CMTimeCompare(frameTime, after) <= 0);
  stream_dispose(stream);
}

static void test_bgra_output(bool native) {
  init_stream();
  CFTypeRef stream = CFSTR("bgra");
  state.width = 32;
  state.height = 16;
  state.port = CFRetain(CFSTR("PortTypeFront"));
  state.unique = CFRetain(CFSTR("test"));
  CFTypeRef formats = NULL;
  assert(!stream_copy(stream, CFSTR("SupportedFormatsArray"), NULL, &formats));
  NSDictionary *outputs = ((NSArray *)formats)[0][@"SupportedOutputs"];
  NSNumber *bgra = @(kCVPixelFormatType_32BGRA);
  assert([outputs[@"PrimaryScaler"][@"SupportedPixelFormats"] containsObject:bgra]);
  assert(![outputs[@"StillImage"][@"SupportedPixelFormats"] containsObject:bgra]);
  CFRelease(formats);
  __block int previews = 0, frames = 0;
  __block CMTime previewTime = kCMTimeInvalid;
  FrameHandler preview = ^(CVPixelBufferRef pixel, CMTime pts) {
    previewTime = pts;
    previews++;
  };
  FrameHandler data = ^(CVPixelBufferRef pixel, CMTime pts) {
    assert(CMTimeCompare(pts, previewTime) == 0);
    assert(CVPixelBufferGetPixelFormatType(pixel) == kCVPixelFormatType_32BGRA);
    assert(CVPixelBufferGetWidth(pixel) == (native ? 32 : 8));
    assert(CVPixelBufferGetHeight(pixel) == (native ? 16 : 8));
    assert(!CVBufferCopyAttachment(pixel, kCVImageBufferYCbCrMatrixKey, NULL));
    assert(!CVPixelBufferLockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly));
    for (size_t y = 0; y < CVPixelBufferGetHeight(pixel); ++y) {
      const uint8_t *row = (const uint8_t *)CVPixelBufferGetBaseAddress(pixel)
                           + y * CVPixelBufferGetBytesPerRow(pixel);
      for (size_t x = 0; x < CVPixelBufferGetWidth(pixel); ++x) {
        const uint8_t *c = row + 4 * x;
        assert(c[0] <= 2 && c[1] <= 2 && c[2] >= 253 && c[3] == 255);
      }
    }
    CVPixelBufferUnlockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly);
    frames++;
  };
  set(stream, CFSTR("VideoOutputsEnabled"), (CFTypeRef)@{@"PrimaryScaler": @YES, @"Extra": @YES});
  set(stream, CFSTR("VideoOutputHandlers"), (CFTypeRef)@{
      @"PrimaryScaler": @{@"PixelBufferHandler": [[preview copy] autorelease]},
      @"Extra": @{@"PixelBufferHandler": [[data copy] autorelease]}});
  set(stream, CFSTR("VideoOutputConfigurations"), (CFTypeRef)@{
      @"PrimaryScaler": configuration(32, 16), @"Extra": pool_config(native ? 32 : 8, native ? 16 : 8, kCVPixelFormatType_32BGRA)});
  FILE *input = tmpfile();
  assert(input);
  struct FrameSize sizes[] = {{32, 16}, {16, 16}};
  assert(fwrite(sizes, sizeof sizes, 1, input) == 1);
  // BT.601 video-range red. In the resized case, the dark sides must be cropped.
  uint8_t pixels[32 * 16 * 3 / 2];
  for (int i = 0; i < 32 * 16; ++i)
    pixels[i] = (native || (i % 32 >= 8 && i % 32 < 24)) ? 81 : 16;
  for (int i = 32 * 16; i < sizeof pixels; i += 2) {
    pixels[i] = 90;
    pixels[i + 1] = 240;
  }
  for (int i = 1; i <= 3; ++i) {
    int64_t ts = i * 33333333LL;
    fputc(0, input);
    assert(fwrite(&ts, sizeof ts, 1, input) == 1);
    assert(fwrite(pixels, sizeof pixels, 1, input) == 1);
  }
  rewind(input);
  state.control = dup(fileno(input)) + 1;
  state.pumping = true;
  pump(CFRetain(stream), dup(fileno(input)), state.session, CFSTR("PortTypeFront"));
  fclose(input);
  assert(previews == 3 && frames == 3);
  stream_dispose(stream);
}

int main(void) {
  @autoreleasepool {
    test_dynamic_outputs();
    test_bgra_output(true);
    test_bgra_output(false);
    test_zero_timestamps();
    test_zero_timestamps();  // A fresh stream starts its own source-frame clock.
    puts("camera: NV12 and BGRA outputs, zero and nonzero source times, reopen: OK");
  }
}
