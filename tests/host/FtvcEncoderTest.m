// SPDX-License-Identifier: GPL-3.0-or-later
// Private registration and object allocation are stand-ins in this translation
// unit. Exercise the real pixel buffers, format descriptions and sample queue.
#include <assert.h>
#include <dlfcn.h>
#include <stdlib.h>
static void *testSymbol(void *, const char *);
#define dlsym testSymbol
#define IDROID_FTVC_ENCODER
#import "../../guest/camera/encoder.m"
#undef dlsym

#ifdef TEST_INTEGRATED_FTVC
// Exercise the actual H264H7.videoencoder entry point and CarPlay display
// gating. Supply local stand-ins for getprogname, access and open so we verify
// process selection, --carplay device gating and the open flags at session start.
static const char *testProgName(void);
static int displayAccess(const char *path, int mode);
static int displayDevice(const char *path, int flags);
static int hevcRegistrations;
void registerVideoEncoder(OSType codec, NSString *identifier) {
  assert(codec == kCMVideoCodecType_HEVC);
  assert([identifier isEqualToString:@"com.apple.videotoolbox.videoencoder.hevc"]);
  ++hevcRegistrations;
}
#define getprogname testProgName
#define access displayAccess
#define open displayDevice
#import "../../guest/carplay/display.m"
#import "../../guest/airplay/plugin.m"
#undef open
#undef access
#undef getprogname
#endif

static struct Encoder state;
static CFTypeRef testObject;
static const struct Base *base;
static bool noDuration, dependent, invalidateOnEmit, cancelPending;
static int cancelled;
static typeof(create) *factory;
static int registrations, opens, frames;
static OSStatus emitError;
static int peer = -1;
static unsigned nominal = 30;

// libx264 Baseline, two synthetic 18x16 black frames. Remove the VUI clock
// from the SPS for the handshake and compare against the original below.
static const uint8_t sps[] = {
    0x67,0x42,0xc0,0x0a,0xd9,0x0b,0xe2,0x3c,0x04,0x07,0x89,0x13,0x24};
static const uint8_t timed[] = {
    0x67,0x42,0xc0,0x0a,0xd9,0x0b,0xe2,0x3c,0x04,0x40,0,0,3,0,0x40,0,0,0x0f,3,0xc4,0x89,0x92};
static const uint8_t pps[] = {0x68,0xcb,0x83,0xcb,0x20};
static const uint8_t idr[] = {0x65,0x88,0x84,0x0a,0xf2,0x62,0x80,0,0xa7,0xbc,0x9e};
static const uint8_t predicted[] = {0x41,0x9a,0x38,0x13,0xee};

static int openStream(int width, int height, unsigned *fps) {
  ++opens;
  assert(width == 18 && height == 16);
  if (peer < 0) return -1;
  int pair[2];
  assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, pair));
  peer = pair[1];
  *fps = nominal;
  uint32_t sizes[] = {htonl(sizeof sps), htonl(sizeof pps)};
  assert(write(peer, sizes, sizeof sizes) == sizeof sizes);
  assert(write(peer, sps, sizeof sps) == sizeof sps);
  assert(write(peer, pps, sizeof pps) == sizeof pps);
  return pair[0];
}

#ifdef TEST_INTEGRATED_FTVC
static const char *activeProg;
static bool carPlayAllowed;
static int accessChecks;

static const char *testProgName(void) { return activeProg; }

static int displayAccess(const char *path, int mode) {
  assert(!strcmp(path, "/dev/idroid-carplay-encoder"));
  assert(mode == (R_OK | W_OK));
  ++accessChecks;
  if (carPlayAllowed) return 0;
  errno = ENOENT;
  return -1;
}

static int displayDevice(const char *path, int flags) {
  assert(!strcmp(path, "/dev/idroid-carplay-encoder"));
  assert(flags == (O_RDWR | O_CLOEXEC));
  unsigned unused;
  return openStream(18, 16, &unused);
}
#endif

static int unavailable(int width, int height, unsigned *fps) { return -1; }

static const void *classID(void) { return &state; }
void *CMBaseObjectGetDerivedStorage(CFTypeRef object) {
  assert(object == testObject);
  return &state;
}
int CMDerivedObjectCreate(CFAllocatorRef a, const void *table, const void *cls, CFTypeRef *out) {
  assert(cls == classID() && ((const struct Table *)table)->base->storage == sizeof state);
  memset(&state, 0, sizeof state);
  base = ((const struct Table *)table)->base;
  *out = testObject = CFDataCreateMutable(NULL, 0);
  return 0;
}

static OSStatus recordFactory(OSType codec, CFDictionaryRef info, typeof(create) *make) {
  assert(codec == 'ftvc' && info && make);
  assert([((NSDictionary *)info)[@"VTIsHardwareAccelerated"] boolValue]);
  assert([((NSDictionary *)info)[@"VTRating"] intValue] == 1000000);
  ++registrations;
  factory = make;
  return 0;
}

static OSStatus attributes(void *session, CFDictionaryRef attrs) {
  NSArray *formats = ((NSDictionary *)attrs)[(id)kCVPixelBufferPixelFormatTypeKey];
  assert(formats.count == 2);
  assert([formats containsObject:@(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange)]);
  assert([formats containsObject:@(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)]);
  return 0;
}

static OSStatus sample(void *session, void *source, OSStatus status,
                       VTEncodeInfoFlags flags, CMSampleBufferRef buffer) {
  if (cancelPending) {
    assert(status == kVTInvalidSessionErr && !buffer);
    ++cancelled;
    return 0;
  }
  assert(!status && flags == kVTEncodeInfo_Asynchronous && buffer);
  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(buffer, false);
  assert(attachments && CFArrayGetCount(attachments) == 1);
  CFDictionaryRef info = CFArrayGetValueAtIndex(attachments, 0);
  assert(CFDictionaryGetValue(info, kCMSampleAttachmentKey_DependsOnOthers) ==
         (dependent ? kCFBooleanTrue : kCFBooleanFalse));
  assert(CFDictionaryGetValue(info, kCMSampleAttachmentKey_NotSync) == (dependent ? kCFBooleanTrue : NULL));
  CMTime pts = CMTimeMake(frames * 2 + (noDuration ? 1 : 0), 60);
  assert(CMTimeCompare(CMSampleBufferGetPresentationTimeStamp(buffer), pts) == 0);
  if (noDuration) assert(!CMTIME_IS_VALID(CMSampleBufferGetDuration(buffer)));
  else assert(CMTimeCompare(CMSampleBufferGetDuration(buffer), CMTimeMake(1, 30)) == 0);
  CMBlockBufferRef block = CMSampleBufferGetDataBuffer(buffer);
  uint8_t bytes[4 + sizeof idr];
  size_t size = dependent ? sizeof predicted : sizeof idr;
  assert(CMBlockBufferGetDataLength(block) == size + 4);
  assert(!CMBlockBufferCopyDataBytes(block, 0, size + 4, bytes));
  assert(bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 && bytes[3] == size);
  assert(!memcmp(bytes + 4, dependent ? predicted : idr, size));
  ++frames;
  if (invalidateOnEmit) assert(!base->invalidate(testObject));
  return emitError;
}

static void *testSymbol(void *handle, const char *name) {
  if (!strcmp(name, "VTRegisterVideoEncoderWithInfo")) return recordFactory;
  if (!strcmp(name, "VTVideoEncoderGetClassID")) return classID;
  if (!strcmp(name, "VTEncoderSessionSetPixelBufferAttributes")) return attributes;
  if (!strcmp(name, "VTEncoderSessionEmitEncodedFrame")) return sample;
  return NULL;
}

static void frame(CFTypeRef object, bool full, NSDictionary *options, bool sync) {
  CVPixelBufferRef pixel = NULL;
  OSType format = full ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                       : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
  NSDictionary *attrs = @{(id)kCVPixelBufferBytesPerRowAlignmentKey: @64};
  assert(!CVPixelBufferCreate(NULL, 18, 16, format, (CFDictionaryRef)attrs, &pixel));
  assert(!CVPixelBufferLockBaseAddress(pixel, 0));
  uint8_t expected[1 + 18 * 24] = {sync};
  size_t offset = 1;
  for (int plane = 0; plane < 2; ++plane) {
    uint8_t *src = CVPixelBufferGetBaseAddressOfPlane(pixel, plane);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, plane);
    assert(stride > 18);
    for (unsigned y = 0; y < (16u >> plane); ++y) {
      memset(src + y * stride, 0xaa, stride);
      for (unsigned x = 0; x < 18; ++x) {
        uint8_t level = (uint8_t)(y * 18 + x + (plane ? frames * 128 : 0));
        src[y * stride + x] = level;
        expected[offset++] = full ? 16 + (level * (plane ? 224 : 219) + 127) / 255 : level;
      }
    }
  }
  CVPixelBufferUnlockBaseAddress(pixel, 0);
  // A repeated SPS, PPS and AUD must not replace the format's timing.
  uint8_t prefix[] = {0, 0, 0, 1};
  uint8_t aud[] = {0, 0, 1, 9, 0x10};
  size_t picture = dependent ? sizeof predicted : sizeof idr;
  int32_t size = (int32_t)(sizeof aud + 3 * sizeof prefix + sizeof sps + sizeof pps + picture);
  uint32_t count = htonl(dependent ? -size : size);
  assert(write(peer, &count, sizeof count) == sizeof count);
  assert(write(peer, aud, sizeof aud) == sizeof aud);
  for (NSData *nal in @[[NSData dataWithBytes:sps length:sizeof sps],
                        [NSData dataWithBytes:pps length:sizeof pps],
                        [NSData dataWithBytes:dependent ? predicted : idr length:picture]]) {
    assert(write(peer, prefix, sizeof prefix) == sizeof prefix);
    assert(write(peer, nal.bytes, nal.length) == (ssize_t)nal.length);
  }
  VTEncodeInfoFlags flags = 0;
  int before = frames;
  CMTime duration = noDuration ? kCMTimeInvalid : CMTimeMake(1, 30);
  CMTime pts = CMTimeMake(before * 2 + (noDuration ? 1 : 0), 60);
  assert(!encode(object, NULL, pixel, pts, duration,
                 (CFDictionaryRef)options, &flags));
  assert(flags == kVTEncodeInfo_Asynchronous);
  uint8_t wire[sizeof expected];
  assert(transfer(peer, wire, sizeof wire, false) && !memcmp(wire, expected, sizeof wire));
  OSStatus expectedStatus = invalidateOnEmit ? kVTInvalidSessionErr : emitError;
  assert(complete(object, kCMTimeInvalid) == expectedStatus && frames == before + 1);
  CVPixelBufferRelease(pixel);
}

int main(void) {
  @autoreleasepool {
    assert(idroidRegisterFtvcEncoder(NULL) == kVTParameterErr);
#ifdef TEST_INTEGRATED_FTVC
    // Non-airplayd processes never register ftvc; avconferenced gets HEVC only.
    carPlayAllowed = true;
    activeProg = "cameracaptured";
    H264H7EncoderRegister();
    assert(!hevcRegistrations && !registrations && !factory && !accessChecks);
    activeProg = "avconferenced";
    H264H7EncoderRegister();
    assert(hevcRegistrations == 1 && !registrations && !factory && !accessChecks);
    // airplayd without --carplay (/dev/idroid-carplay-encoder absent) registers nothing.
    carPlayAllowed = false;
    activeProg = "airplayd";
    H264H7EncoderRegister();
    assert(hevcRegistrations == 1 && !registrations && !factory && accessChecks == 1);
    // airplayd with --carplay registers ftvc once and stays idempotent.
    carPlayAllowed = true;
    H264H7EncoderRegister();
    assert(hevcRegistrations == 1 && factory && registrations == 1 && accessChecks == 2);
    H264H7EncoderRegister();
    assert(hevcRegistrations == 1 && registrations == 1 && accessChecks == 3);
    assert(!idroidRegisterCarPlayDisplay() && registrations == 1);
    assert(!idroidRegisterFtvcEncoder(openCarPlayStream) && registrations == 1);
#else
    assert(!factory && !registrations);
    assert(!idroidRegisterFtvcEncoder(openStream));
    assert(!idroidRegisterFtvcEncoder(openStream) && registrations == 1);
#endif
    assert(idroidRegisterFtvcEncoder(unavailable) == kVTParameterErr && registrations == 1);
    CFTypeRef object = NULL;
    assert(factory(kCMVideoCodecType_H264, NULL, &object) == kVTParameterErr && !object);
    assert(factory(kCMVideoCodecType_HEVC, NULL, &object) == kVTParameterErr && !object);
    assert(!factory('ftvc', NULL, &object));
    assert(base->set && base->copy);
    assert(!base->set(object, CFSTR("ExpectedFrameRate"), (CFTypeRef)@60));
    assert(!base->set(object, CFSTR("RealTime"), kCFBooleanTrue));
    assert(base->set(object, CFSTR("Unsupported"), NULL) == kVTPropertyNotSupportedErr);
    CFTypeRef hint = kCFBooleanTrue;
    assert(base->copy(object, CFSTR("ExpectedFrameRate"), NULL, &hint) == kVTPropertyNotSupportedErr);
    assert(!hint);
    assert(start(object, NULL, (CMVideoDimensions){17,16}) == kVTVideoEncoderNotAvailableNowErr);
    assert(start(object, NULL, (CMVideoDimensions){0,16}) == kVTVideoEncoderNotAvailableNowErr);
    assert(start(object, NULL, (CMVideoDimensions){4098,16}) == kVTVideoEncoderNotAvailableNowErr);
    assert(!opens);
    CMVideoDimensions size = {18,16};
    assert(start(object, NULL, size) == kVTVideoEncoderNotAvailableNowErr && opens == 1);
    peer = 0;
#ifndef TEST_INTEGRATED_FTVC
    nominal = 0;
    assert(start(object, NULL, size) == kVTVideoEncoderNotAvailableNowErr);
    close(peer);
    nominal = 30;
#endif
    assert(!start(object, NULL, size));
    uint32_t dimensions[2];
    assert(transfer(peer, dimensions, sizeof dimensions, false));
    assert(ntohl(dimensions[0]) == 18 && ntohl(dimensions[1]) == 16);
    const uint8_t *bytes;
    size_t length;
    assert(!CMVideoFormatDescriptionGetH264ParameterSetAtIndex(state.format, 0, &bytes, &length, NULL, NULL));
    assert(length == sizeof timed && !memcmp(bytes, timed, length));
    assert(!CMVideoFormatDescriptionGetH264ParameterSetAtIndex(state.format, 1, &bytes, &length, NULL, NULL));
    assert(length == sizeof pps && !memcmp(bytes, pps, length));
    CVPixelBufferRef bgra = NULL;
    assert(!CVPixelBufferCreate(NULL, 18, 16, kCVPixelFormatType_32BGRA, NULL, &bgra));
    assert(!sendPixel(&state, bgra, false));
    CVPixelBufferRelease(bgra);
    uint8_t onlyAud[] = {0, 0, 1, 9, 0x10};
    assert(!accessUnit(onlyAud, sizeof onlyAud));
    noDuration = true;
    frame(object, true, @{@"UserFrameType": @3}, true);
    noDuration = false;
    frame(object, true, @{@"SetDPB": @1}, true);
    dependent = true;
    frame(object, false, nil, false);
    dependent = false;
    frame(object, false, @{(id)kVTEncodeFrameOptionKey_ForceKeyFrame: @YES}, true);
    emitError = kVTVideoEncoderMalfunctionErr;
    frame(object, true, nil, false);
    assert(complete(object, kCMTimeInvalid) == emitError);
    finalize(object);
    CFRelease(object);
    close(peer);

    // A display can tear down synchronously in its output callback.
    emitError = 0;
    assert(!factory('ftvc', NULL, &object));
    assert(!start(object, NULL, size));
    assert(transfer(peer, dimensions, sizeof dimensions, false));
    invalidateOnEmit = true;
    frame(object, true, nil, false);
    assert(state.socket == -1);
    finalize(object);
    CFRelease(object);
    close(peer);
    invalidateOnEmit = false;

    // Closing a session with an outstanding reply must wake the reader.
    assert(!factory('ftvc', NULL, &object));
    assert(!start(object, NULL, size));
    assert(transfer(peer, dimensions, sizeof dimensions, false));
    CVPixelBufferRef pending = NULL;
    assert(!CVPixelBufferCreate(NULL, 18, 16, kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange,
                                NULL, &pending));
    cancelPending = true;
    assert(!encode(object, NULL, pending, kCMTimeZero, kCMTimeInvalid, NULL, NULL));
    assert(!base->invalidate(object));
    assert(cancelled == 1 && state.socket == -1);
    assert(encode(object, NULL, pending, kCMTimeZero, kCMTimeInvalid, NULL, NULL) == kVTInvalidSessionErr);
    CVPixelBufferRelease(pending);
    finalize(object);
    CFRelease(object);
    close(peer);
    puts("ftvc: registration, 420f/420v, sample timing, keyframes and teardown passed");
  }
  return 0;
}
