// SPDX-License-Identifier: GPL-3.0-or-later
#import <Foundation/Foundation.h>
#import <VideoToolbox/VideoToolbox.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <unistd.h>

#include "base.h"
#ifdef IDROID_FTVC_ENCODER
// The CarPlay ftvc path is built into H264H7.videoencoder alongside the
// AirPlay HEVC path. It uses the mode 8 AVC wire format and registers only
// ftvc in airplayd when --carplay exposes /dev/idroid-carplay-encoder.
#include <pthread.h>
#include "../carplay/avc_timing.h"
#include "../carplay/ftvc.h"
#include "../carplay/ftvc_pixels.h"
static IDroidFtvcOpen openDisplayStream;
static char displayQueueKey;
#else
#include "encoder.h"
#endif

// VideoToolbox's local encoder interface, observed with a registered encoder
// and VTCompressionSession on iPhone14,7 (24B156). cameracaptured registers it for its
// recordings (AVC), avconferenced for the screen it sends to an AirPlay receiver (HEVC).
static const void *(*encoderClass)(void);
static OSStatus (*setAttributes)(void *, CFDictionaryRef);
static OSStatus (*emit)(void *, void *, OSStatus, VTEncodeInfoFlags, CMSampleBufferRef);

static atomic_uint configuring;

#ifndef IDROID_FTVC_ENCODER
bool cameraEncoderStarting(void) {
  return atomic_load_explicit(&configuring, memory_order_relaxed) != 0;
}
#endif

struct Encoder {
  int socket;
  int width, height;
  void *session;
  CMVideoFormatDescriptionRef format;
  uint8_t *pixels;
  dispatch_queue_t queue;
  dispatch_semaphore_t slots;
  atomic_int failure;
#ifdef IDROID_FTVC_ENCODER
  pthread_mutex_t submitLock;
  bool lockReady;
#else
  // The screen's alone, as its session sets them. The rate changes as it streams.
  bool screen;
  bool features;        // the receiver takes the end of a frame for flags (accessUnit)
  int rate;             // frames a second
  int bitrate;
  atomic_int newBitrate;  // 0: as it is
  int interval, sinceSync;
#endif
};

static bool transfer(int fd, void *bytes, size_t count, bool sendFrame) {
  uint8_t *p = bytes;
  while (count) {
    // ikernel suppresses SIGPIPE on send when the Android codec disconnects.
    ssize_t n = sendFrame ? send(fd, p, count, 0) : read(fd, p, count);
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) return false;
    p += n;
    count -= n;
  }
  return true;
}

// Replies carry no frame identifiers. After a partial transfer the next reply
// can no longer be paired with a source timestamp.
static OSStatus failSession(struct Encoder *e, OSStatus status) {
  int first = 0;
  if (!atomic_compare_exchange_strong(&e->failure, &first, status)) return first;
  shutdown(e->socket, SHUT_RDWR);
  return status;
}

#ifdef IDROID_FTVC_ENCODER
static void closeDisplayStream(struct Encoder *e) {
  if (e->socket >= 0) close(e->socket);
  e->socket = -1;
}
#endif

static int invalidate(CFTypeRef object) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
#ifdef IDROID_FTVC_ENCODER
  // Stop admission before draining. An emit callback or the last release
  // of an asynchronous frame can invalidate from this very queue.
  if (!e->lockReady) return 0;
  pthread_mutex_lock(&e->submitLock);
  if (e->socket >= 0) failSession(e, kVTInvalidSessionErr);
  pthread_mutex_unlock(&e->submitLock);
  if (e->queue && dispatch_get_specific(&displayQueueKey) != e) dispatch_sync(e->queue, ^{});
  pthread_mutex_lock(&e->submitLock);
  closeDisplayStream(e);
  pthread_mutex_unlock(&e->submitLock);
#else
  if (e->queue) dispatch_sync(e->queue, ^{});
  if (e->socket >= 0) close(e->socket);
  e->socket = -1;
#endif
  return 0;
}

static void finalize(CFTypeRef object) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
  invalidate(object);
  if (e->format) CFRelease(e->format);
  if (e->slots) dispatch_release(e->slots);
  if (e->queue) dispatch_release(e->queue);
#ifdef IDROID_FTVC_ENCODER
  if (e->lockReady) pthread_mutex_destroy(&e->submitLock);
#endif
  free(e->pixels);
}

#ifdef IDROID_FTVC_ENCODER
static bool configure(struct Encoder *e) {
  if (!openDisplayStream || e->width <= 0 || e->height <= 0 ||
      e->width > 4096 || e->height > 4096 || ((e->width | e->height) & 1)) return false;
  unsigned fps = 0;
  int fd = openDisplayStream(e->width, e->height, &fps);
  if (fd < 0) return false;
  if (!fps || fps > 240) {
    close(fd);
    return false;
  }
  e->socket = fd;
  struct timeval timeout = {2, 0};
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  uint32_t words[] = {htonl(e->width), htonl(e->height)};
  if (!transfer(fd, words, sizeof(words), true) || !transfer(fd, words, sizeof(words), false))
    return false;
  size_t sizes[] = {ntohl(words[0]), ntohl(words[1])};
  if (!sizes[0] || !sizes[1] || sizes[0] > UINT16_MAX || sizes[1] > UINT16_MAX) return false;
  NSMutableData *config = [NSMutableData dataWithLength:sizes[0] + sizes[1]];
  if (!transfer(fd, config.mutableBytes, config.length, false)) return false;
  const uint8_t *params[] = {config.bytes, (const uint8_t *)config.bytes + sizes[0]};
  uint8_t timed[400];
  size_t n = ftvcAvcTiming(params[0], sizes[0], fps, timed, sizeof timed);
  if (n) {
    params[0] = timed;
    sizes[0] = n;
  }
  return CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, 2, params, sizes, 4, &e->format) == 0;
}
#else
static bool connectCodec(struct Encoder *e) {
  int fd = open(e->screen ? "/dev/idroid-screen-encoder" : "/dev/idroid-camera-encoder", O_RDWR | O_CLOEXEC);
  if (fd < 0) return false;
  e->socket = fd;
  struct timeval timeout = {2, 0};
  int one = 1;
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  // The app says at once whether the phone has a hardware HEVC encoder.
  uint32_t ready;
  return !e->screen || transfer(fd, &ready, sizeof(ready), false);
}

static bool configure(struct Encoder *e) {
  atomic_store(&e->newBitrate, 0);
  uint32_t words[] = {htonl(e->width), htonl(e->height), htonl(e->rate), htonl(e->bitrate)};
  int count = e->screen ? 3 : 2;  // SPS and PPS, after HEVC's VPS
  size_t sizes[3], total = 0;
  if (!transfer(e->socket, words, (e->screen ? 4 : 2) * sizeof(words[0]), true) ||
      !transfer(e->socket, words, count * sizeof(words[0]), false)) return false;
  for (int i = 0; i < count; ++i) {
    sizes[i] = ntohl(words[i]);
    if (!sizes[i] || sizes[i] > UINT16_MAX) return false;
    total += sizes[i];
  }
  NSMutableData *config = [NSMutableData dataWithLength:total];
  if (!transfer(e->socket, config.mutableBytes, total, false)) return false;
  const uint8_t *params[3] = {config.bytes};
  for (int i = 1; i < count; ++i) params[i] = params[i - 1] + sizes[i - 1];
  e->pixels = malloc(5 + (size_t)e->width * e->height * 3 / 2);
  if (!e->pixels) return false;
  return (e->screen ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, count, params, sizes, 4, NULL, &e->format)
                    : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, params, sizes, 4, &e->format)) == 0;
}
#endif

static int start(CFTypeRef object, void *session, CMVideoDimensions size) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
#ifdef IDROID_FTVC_ENCODER
  if (e->queue || atomic_load(&e->failure)) return kVTInvalidSessionErr;
#endif
  e->width = size.width;
  e->height = size.height;
  e->session = session;
  // Decline before accepting any source frames so VT can try its software encoder.
  atomic_fetch_add_explicit(&configuring, 1, memory_order_relaxed);
#ifdef IDROID_FTVC_ENCODER
  bool ready = configure(e);
  atomic_fetch_sub_explicit(&configuring, 1, memory_order_relaxed);
  if (!ready) {
    closeDisplayStream(e);
    return kVTVideoEncoderNotAvailableNowErr;
  }
  e->pixels = malloc(1 + (size_t)e->width * e->height * 3 / 2);
  if (!e->pixels) {
    closeDisplayStream(e);
    return kVTAllocationFailedErr;
  }
  e->queue = dispatch_queue_create("dev.idroid.carplay.ftvc", DISPATCH_QUEUE_SERIAL);
  dispatch_queue_set_specific(e->queue, &displayQueueKey, e, NULL);
#else
  // The screen's rates are set after this, and a session of another size may replace this one
  // before it has a frame: the codec is configured for the first frame (encode).
  bool ready = connectCodec(e) && (e->screen || configure(e));
  atomic_fetch_sub_explicit(&configuring, 1, memory_order_relaxed);
  if (!ready) return kVTVideoEncoderNotAvailableNowErr;
  e->queue = dispatch_queue_create("dev.idroid.video-encoder", DISPATCH_QUEUE_SERIAL);
#endif
  // Accept a full capture pool while the first encoded replies are pending.
  e->slots = dispatch_semaphore_create(6);
  NSDictionary *attributes = @{
#ifdef IDROID_FTVC_ENCODER
    (id)kCVPixelBufferPixelFormatTypeKey : @[
      @(kCVPixelFormatType_420YpCbCr8BiPlanarFullRange),
      @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange)
    ],
#else
    (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange),
#endif
    (id)kCVPixelBufferWidthKey : @(size.width),
    (id)kCVPixelBufferHeightKey : @(size.height),
    (id)kCVPixelBufferIOSurfacePropertiesKey : @{}
  };
#ifdef IDROID_FTVC_ENCODER
  OSStatus status = setAttributes(session, (CFDictionaryRef)attributes);
  if (status) invalidate(object);
  return status;
#else
  return setAttributes(session, (CFDictionaryRef)attributes);
#endif
}

static bool sendPixel(struct Encoder *e, CVPixelBufferRef pixel, bool sync) {
#ifdef IDROID_FTVC_ENCODER
  if (!pixel || CVPixelBufferGetWidth(pixel) != (size_t)e->width ||
      CVPixelBufferGetHeight(pixel) != (size_t)e->height ||
      CVPixelBufferLockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly)) return false;
  bool packed = ftvcPack(pixel, e->pixels + 1, e->width, e->height);
  CVPixelBufferUnlockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly);
  e->pixels[0] = sync;
  return packed && transfer(e->socket, e->pixels, 1 + (size_t)e->width * e->height * 3 / 2, true);
#else
  if (CVPixelBufferGetPixelFormatType(pixel) != kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange ||
      CVPixelBufferGetWidth(pixel) != e->width || CVPixelBufferGetHeight(pixel) != e->height ||
      CVPixelBufferLockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly)) return false;
  uint8_t *p = e->pixels;
  *p++ = sync;
  if (e->screen) {
    uint32_t bitrate = htonl(atomic_exchange(&e->newBitrate, 0));
    memcpy(p, &bitrate, sizeof(bitrate));
    p += sizeof(bitrate);
  }
  for (int i = 0; i < 2; ++i) {
    const uint8_t *src = CVPixelBufferGetBaseAddressOfPlane(pixel, i);
    size_t stride = CVPixelBufferGetBytesPerRowOfPlane(pixel, i);
    size_t rows = e->height >> i;
    for (size_t y = 0; y < rows; ++y) {
      memcpy(p, src + y * stride, e->width);
      p += e->width;
    }
  }
  CVPixelBufferUnlockBaseAddress(pixel, kCVPixelBufferLock_ReadOnly);
  return transfer(e->socket, e->pixels, p - e->pixels, true);
#endif
}

// Annex B can mix three- and four-byte start codes. MOV samples use four-byte lengths.
static size_t nextNAL(const uint8_t *p, size_t pos, size_t end) {
  while (pos + 3 <= end) {
    if (!p[pos] && !p[pos + 1] && (p[pos + 2] == 1 ||
        (!p[pos + 2] && pos + 3 < end && p[pos + 3] == 1))) return pos;
    ++pos;
  }
  return end;
}

#ifdef IDROID_FTVC_ENCODER
static CMBlockBufferRef accessUnit(const uint8_t *p, size_t size) {
  const bool flags = false;
#else
// With `flags`, the last one ends in one more byte: the receiver of a stream with negotiated
// features takes the last byte of each frame for flags that say which fields stand before it,
// and cuts them off, so without one it cuts the picture's own data. 0 is no fields.
static CMBlockBufferRef accessUnit(const uint8_t *p, size_t size, bool flags) {
#endif
  CMBlockBufferRef block = NULL;
  if (CMBlockBufferCreateEmpty(NULL, 1, 0, &block)) return NULL;
  size_t offset = 0;
  while (offset < size) {
    if (nextNAL(p, offset, size) != offset) goto fail;
    size_t begin = offset + (p[offset + 2] == 1 ? 3 : 4);
    offset = nextNAL(p, begin, size);
    if (offset <= begin) goto fail;
#ifdef IDROID_FTVC_ENCODER
    // The sample description carries the timed SPS and PPS. A repeated
    // in-band copy would replace the clock with the original untimed one.
    unsigned type = p[begin] & 31;
    if (type == 7 || type == 8 || type == 9) continue;
#endif
    size_t count = offset - begin, extra = flags && offset == size;
    uint32_t length = htonl(count + extra);
    size_t at = CMBlockBufferGetDataLength(block), whole = 4 + count + extra;
    if (CMBlockBufferAppendMemoryBlock(block, NULL, whole, NULL, NULL, 0, whole, 0) ||
        CMBlockBufferReplaceDataBytes(&length, block, at, 4) ||
        CMBlockBufferReplaceDataBytes(p + begin, block, at + 4, count) ||
        (extra && CMBlockBufferFillDataBytes(0, block, at + 4 + count, extra))) goto fail;
  }
#ifdef IDROID_FTVC_ENCODER
  if (!CMBlockBufferGetDataLength(block)) goto fail;
#endif
  return block;
fail:
  CFRelease(block);
  return NULL;
}

static OSStatus receiveSample(struct Encoder *e, CMTime pts, CMTime duration,
                         CMSampleBufferRef *out) {
  uint32_t word;
  if (!transfer(e->socket, &word, sizeof(word), false))
    return kVTVideoEncoderMalfunctionErr;
  int32_t length = ntohl(word);
  size_t size = llabs(length);
  if (!size || size > 4 * 1024 * 1024) return kVTVideoEncoderMalfunctionErr;
  NSMutableData *bytes = [NSMutableData dataWithLength:size];
  if (!transfer(e->socket, bytes.mutableBytes, size, false)) return kVTVideoEncoderMalfunctionErr;
#ifdef IDROID_FTVC_ENCODER
  CMBlockBufferRef block = accessUnit(bytes.bytes, size);
#else
  CMBlockBufferRef block = accessUnit(bytes.bytes, size, e->features);
#endif
  if (!block) return kVTVideoEncoderMalfunctionErr;
  size_t count = CMBlockBufferGetDataLength(block);
  CMSampleTimingInfo timing = {duration, pts, kCMTimeInvalid};
  CMSampleBufferRef sample = NULL;
  OSStatus status = CMSampleBufferCreateReady(NULL, block, e->format, 1, 1, &timing, 1, &count, &sample);
  CFRelease(block);
  if (status) return status;
#ifdef IDROID_FTVC_ENCODER
  // The display sender needs an explicit random access indication to
  // start the stream. Camera samples keep their existing attachments.
  CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sample, true);
  if (!attachments || !CFArrayGetCount(attachments)) {
    CFRelease(sample);
    return kVTAllocationFailedErr;
  }
  CFMutableDictionaryRef info = (CFMutableDictionaryRef)CFArrayGetValueAtIndex(attachments, 0);
  CFDictionarySetValue(info, kCMSampleAttachmentKey_DependsOnOthers,
                       length < 0 ? kCFBooleanTrue : kCFBooleanFalse);
  if (length < 0) CFDictionarySetValue(info, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
#else
  if (length < 0 || e->screen) {
    CFMutableDictionaryRef attachments = (CFMutableDictionaryRef)
        CFArrayGetValueAtIndex(CMSampleBufferGetSampleAttachmentsArray(sample, true), 0);
    if (length < 0) CFDictionarySetValue(attachments, kCMSampleAttachmentKey_NotSync, kCFBooleanTrue);
    // AVConference sends nothing until a frame that says it depends on no other.
    if (e->screen)
      CFDictionarySetValue(attachments, kCMSampleAttachmentKey_DependsOnOthers,
                           length < 0 ? kCFBooleanTrue : kCFBooleanFalse);
  }
#endif
  *out = sample;
  return 0;
}

#ifndef IDROID_FTVC_ENCODER
// A receiver that lost part of a frame asks for a refresh, about four times a second until it
// has one, and avconferenced hands each request to the encoder with the next frame as this
// option: the first macroblock of each slice the receiver did get (none: nothing to build on).
// An encoder that can could refresh the lost slices alone; this one sends a sync frame. Without
// one the receiver kept the broken picture until, 15 seconds on, it asked for a key frame.
static NSString *const kFirstMacroblocksReceived = @"EncoderFirstMbInRecvSlices";
#endif

static int encode(CFTypeRef object, void *source, CVPixelBufferRef pixel, CMTime pts, CMTime duration,
                  CFDictionaryRef options, VTEncodeInfoFlags *flags) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
#ifdef IDROID_FTVC_ENCODER
  // Additional sync requests observed on the 24B156 CarPlay display.
  NSDictionary *hints = (NSDictionary *)options;
  id force = hints[(id)kVTEncodeFrameOptionKey_ForceKeyFrame], frameType = hints[@"UserFrameType"];
  bool sync = ([force respondsToSelector:@selector(boolValue)] && [force boolValue]) ||
              ([frameType respondsToSelector:@selector(intValue)] && [frameType intValue] == 3) ||
              hints[@"SetDPB"] != nil;
  if (!e->slots) return kVTInvalidSessionErr;
#else
  NSDictionary *o = (NSDictionary *)options;
  bool sync = [o[(id)kVTEncodeFrameOptionKey_ForceKeyFrame] boolValue] || o[kFirstMacroblocksReceived];
#endif
  // Don't stall upstream processing on a codec round trip. Bound the number
  // of outstanding replies and preserve submission order through flush.
  dispatch_semaphore_wait(e->slots, DISPATCH_TIME_FOREVER);
#ifdef IDROID_FTVC_ENCODER
  // Keep the shared NV12 buffer, write order and reply order together.
  pthread_mutex_lock(&e->submitLock);
#endif
  OSStatus failure = atomic_load(&e->failure);
#ifndef IDROID_FTVC_ENCODER
  if (!failure && !e->pixels && !configure(e))
    failure = failSession(e, kVTVideoEncoderNotAvailableNowErr);
  if (e->interval > 0 && e->sinceSync >= e->interval) sync = true;
  e->sinceSync = sync ? 1 : e->sinceSync + 1;
#endif
  if (!failure && !sendPixel(e, pixel, sync))
    failure = failSession(e, kVTVideoEncoderMalfunctionErr);
  if (failure) {
#ifdef IDROID_FTVC_ENCODER
    pthread_mutex_unlock(&e->submitLock);
#endif
    dispatch_semaphore_signal(e->slots);
    return failure;
  }
  if (flags) *flags = kVTEncodeInfo_Asynchronous;
#ifdef IDROID_FTVC_ENCODER
  CFRetain(object);
#endif
  dispatch_async(e->queue, ^{
    @autoreleasepool {
      CMSampleBufferRef sample = NULL;
      OSStatus status = atomic_load(&e->failure);
      if (!status) {
        status = receiveSample(e, pts, duration, &sample);
        if (status) status = failSession(e, status);
      }
#ifdef IDROID_FTVC_ENCODER
      OSStatus sent = emit(e->session, source, status, kVTEncodeInfo_Asynchronous, sample);
      if (sent) failSession(e, sent);
#else
      emit(e->session, source, status, kVTEncodeInfo_Asynchronous, sample);
#endif
      if (sample) CFRelease(sample);
      dispatch_semaphore_signal(e->slots);
#ifdef IDROID_FTVC_ENCODER
      CFRelease(object);
#endif
    }
  });
#ifdef IDROID_FTVC_ENCODER
  pthread_mutex_unlock(&e->submitLock);
#endif
  return 0;
}

static int complete(CFTypeRef object, CMTime until) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
#ifdef IDROID_FTVC_ENCODER
  if (!e->queue) return kVTInvalidSessionErr;
  if (dispatch_get_specific(&displayQueueKey) == e) return atomic_load(&e->failure);
#endif
  dispatch_sync(e->queue, ^{});
  return atomic_load(&e->failure);
}

#ifdef IDROID_FTVC_ENCODER
// Session hints observed on the 24B156 display sender. Mode 8 has a fixed
// configuration, so these do not advertise a new rate or a property readback.
static int displayHint(CFTypeRef object, CFStringRef key, CFTypeRef value) {
  static NSString *const hints[] = {
    @"AverageBitRate", @"DataRateLimits", @"ExpectedFrameRate", @"MaxKeyFrameInterval",
    @"MaxKeyFrameIntervalDuration", @"AllowFrameReordering", @"RealTime", @"ProfileLevel",
    @"H264EntropyMode", @"MaxFrameDelayCount", @"PixelTransferProperties", @"ColorPrimaries",
    @"TransferFunction", @"YCbCrMatrix"
  };
  if (key) {
    for (size_t i = 0; i < sizeof hints / sizeof hints[0]; ++i)
      if ([(NSString *)key isEqualToString:hints[i]]) return 0;
  }
  return kVTPropertyNotSupportedErr;
}

static int copyDisplayHint(CFTypeRef object, CFStringRef key, CFAllocatorRef allocator, CFTypeRef *out) {
  if (out) *out = NULL;
  return kVTPropertyNotSupportedErr;
}
#else
// What a screen's session may set. VideoToolbox asks setProperty for nothing that is not here.
static OSStatus copySupported(CFTypeRef object, CFDictionaryRef *out) {
  NSDictionary *settable = @{(id)kVTPropertyReadWriteStatusKey : (id)kVTPropertyReadWriteStatus_ReadWrite};
  *out = (CFDictionaryRef)[@{
    (id)kVTCompressionPropertyKey_AverageBitRate : settable,
    (id)kVTCompressionPropertyKey_ExpectedFrameRate : settable,
    (id)kVTCompressionPropertyKey_RealTime : settable,
    (id)kVTCompressionPropertyKey_ProfileLevel : settable,
    (id)kVTCompressionPropertyKey_AllowFrameReordering : settable,
    (id)kVTCompressionPropertyKey_MaxKeyFrameInterval : settable,
    (id)kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration : settable,
    @"NegotiationDetails" : settable,
  } retain];
  return 0;
}

static int copyProperty(CFTypeRef object, CFStringRef key, CFAllocatorRef allocator, CFTypeRef *out) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
  int value;
  if (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) value = e->bitrate;
  else if (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate)) value = e->rate;
  else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) value = e->interval;
  else return kVTPropertyNotSupportedErr;
  *out = CFNumberCreate(allocator, kCFNumberIntType, &value);
  return 0;
}

static int setProperty(CFTypeRef object, CFStringRef key, CFTypeRef value) {
  struct Encoder *e = CMBaseObjectGetDerivedStorage(object);
  bool number = value && CFGetTypeID(value) == CFNumberGetTypeID();
  bool string = value && CFGetTypeID(value) == CFStringGetTypeID();
  int n = number ? [(NSNumber *)value intValue] : 0;
  if (CFEqual(key, kVTCompressionPropertyKey_AverageBitRate)) {
    if (n <= 0) return kVTParameterErr;
    e->bitrate = n;
    atomic_store(&e->newBitrate, n);
  } else if (CFEqual(key, kVTCompressionPropertyKey_ExpectedFrameRate)) {
    if (n > 0 && n <= 240) e->rate = n;  // 0: not known
  } else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameInterval)) {
    if (!number || n < 0) return kVTParameterErr;
    e->interval = n;  // 0: the encoder's choice, which is none but the ones asked for
  } else if (CFEqual(key, kVTCompressionPropertyKey_MaxKeyFrameIntervalDuration)) {
    if (!number || [(NSNumber *)value doubleValue] != 0) return kVTParameterErr;  // 0: no limit
  } else if (CFEqual(key, kVTCompressionPropertyKey_ProfileLevel)) {
    // 8 bits a sample; the level is the codec's choice for the size and the rates.
    if (!string || ![(NSString *)value hasPrefix:@"HEVC_Main_"]) return kVTParameterErr;
  } else if (CFEqual(key, CFSTR("NegotiationDetails"))) {
    // "FLS" alone is a list of no features.
    e->features = string && [(NSString *)value length] && ![(NSString *)value isEqualToString:@"FLS"];
  } else if (!CFEqual(key, kVTCompressionPropertyKey_RealTime) &&
             !CFEqual(key, kVTCompressionPropertyKey_AllowFrameReordering)) {
    return kVTPropertyNotSupportedErr;
  }
  return 0;
}
#endif

static int create(OSType type, CFAllocatorRef allocator, CFTypeRef *out) {
#ifdef IDROID_FTVC_ENCODER
  if (type != 'ftvc' || !out || !openDisplayStream) return kVTParameterErr;
  static const struct Base base = {.version = 1, .storage = sizeof(struct Encoder),
                                  .invalidate = invalidate, .finalize = finalize,
                                  .copy = copyDisplayHint, .set = displayHint,
  };
  static const struct {
    uintptr_t version;
    typeof(start) *begin;
    typeof(encode) *frame;
    typeof(complete) *finish;
    void *supported, *properties, *serializable;
  } methods = {1, start, encode, complete, NULL, NULL, NULL};
  static const struct Table table = {NULL, &base, &methods};
  int rc = CMDerivedObjectCreate(allocator, &table, encoderClass(), out);
#else
  static const struct Base cameraBase = {.version = 1, .storage = sizeof(struct Encoder),
                                        .invalidate = invalidate, .finalize = finalize};
  static const struct Base screenBase = {.version = 1, .storage = sizeof(struct Encoder),
                                        .invalidate = invalidate, .finalize = finalize,
                                        .copy = copyProperty, .set = setProperty};
  static const struct Methods {
    uintptr_t version;
    typeof(start) *begin;
    typeof(encode) *frame;
    typeof(complete) *finish;
    typeof(copySupported) *supported;
    void *properties, *serializable;
  } cameraMethods = {1, start, encode, complete, NULL, NULL, NULL},
    screenMethods = {1, start, encode, complete, copySupported, NULL, NULL};
  static const struct Table camera = {NULL, &cameraBase, &cameraMethods};
  static const struct Table screen = {NULL, &screenBase, &screenMethods};
  bool isScreen = type == kCMVideoCodecType_HEVC;
  int rc = CMDerivedObjectCreate(allocator, isScreen ? &screen : &camera, encoderClass(), out);
#endif
  if (!rc) {
    struct Encoder *e = CMBaseObjectGetDerivedStorage(*out);
    e->socket = -1;
    atomic_init(&e->failure, 0);
#ifdef IDROID_FTVC_ENCODER
    if (pthread_mutex_init(&e->submitLock, NULL)) {
      CFRelease(*out);
      *out = NULL;
      return kVTAllocationFailedErr;
    }
    e->lockReady = true;
#else
    atomic_init(&e->newBitrate, 0);
    e->screen = isScreen;
    e->rate = 60;
    e->bitrate = 10 * 1000 * 1000;
#endif
  }
  return rc;
}

#ifdef IDROID_FTVC_ENCODER
static OSStatus registerLocalEncoder(OSType type) {
#else
void registerVideoEncoder(OSType codec, NSString *identifier) {
#endif
  OSStatus (*reg)(OSType, CFDictionaryRef, typeof(create) *) = dlsym(RTLD_DEFAULT, "VTRegisterVideoEncoderWithInfo");
  encoderClass = dlsym(RTLD_DEFAULT, "VTVideoEncoderGetClassID");
  setAttributes = dlsym(RTLD_DEFAULT, "VTEncoderSessionSetPixelBufferAttributes");
  emit = dlsym(RTLD_DEFAULT, "VTEncoderSessionEmitEncodedFrame");
#ifdef IDROID_FTVC_ENCODER
  if (!reg || !encoderClass || !setAttributes || !emit) return kVTVideoEncoderNotAvailableNowErr;
  @autoreleasepool {
    // Keep the registration metadata alive for later registry queries.
    // Use the display selection priority tested with the 24B156 ftvc path.
    static NSDictionary *info;
    info = [@{@"VTRating": @1000000, @"VTIsHardwareAccelerated": @YES} retain];
    return reg(type, (CFDictionaryRef)info, create);
  }
#else
  if (!reg || !encoderClass || !setAttributes || !emit) return;
  @autoreleasepool {
    NSMutableDictionary *info = [NSMutableDictionary dictionaryWithDictionary:@{@"VTRating": @500, @"VTIsHardwareAccelerated": @YES}];
    if (identifier) info[@"CMClassImplementationID"] = identifier;
    reg(codec, (CFDictionaryRef)info, create);
  }
#endif
}

#ifdef IDROID_FTVC_ENCODER
// 24B156 requests ftvc for the CarPlay virtual display. Built into
// H264H7.videoencoder and registered only in airplayd under --carplay.
OSStatus idroidRegisterFtvcEncoder(IDroidFtvcOpen openStream) {
  if (!openStream) return kVTParameterErr;
  static dispatch_once_t once;
  static OSStatus result;
  dispatch_once(&once, ^{
    openDisplayStream = openStream;
    result = registerLocalEncoder('ftvc');
  });
  return openStream == openDisplayStream ? result : kVTParameterErr;
}
#endif
