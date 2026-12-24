// SPDX-License-Identifier: GPL-3.0-or-later

#include "fsevents.h"

#include <sys/random.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

#include "fileport.h"
#include "log.h"
#include "open_guard.h"
#include "proc.h"
#include "shm.h"

namespace idroid::fsevents {

std::atomic<uint32_t>* g_wanted = nullptr;

namespace {

namespace d = idroid::darwin;

// The bytes of a queue: the paths and records of a few thousand events. The arena gives pages
// as they are first written, so a watcher that keeps up costs little of it.
constexpr size_t kQueueBytes = 1u << 20;

// A queued event: this, then its paths. The record a read gives is made then, in the form the
// watcher has asked for by that time.
struct Queued {
  struct Info {
    uint64_t ino;
    int32_t dev;
    uint32_t mode, uid, document;
  };
  static_assert(sizeof(Info) == 24);  // FSE_ARG_FINFO's bytes
  uint64_t time;
  int32_t type, pid;
  Info info[2];
  uint16_t path_len[2];  // with the NUL; the second is 0 but for a rename
  bool has_info[2];
  bool cut;
};

struct Watcher {
  std::atomic<bool> used;
  bool compact, extended, dropped;
  bool quiet;           // the host would not ring it, so the next event tries again
  uint32_t missed;      // events lost since it last had room
  uint64_t name;        // its doorbell's
  uint32_t types;       // a bit for each one it wants
  uint32_t depth;       // the most events queued
  uint32_t count;       // of them, for depth only: a killed process can leave it one off
  std::atomic<uint64_t> head, tail;  // bytes ever taken and queued: what is between them is there
  uint64_t last;        // its newest event's time, which is its id (FSEVENTS_GET_CURRENT_ID)
  uint32_t ndevices;
  int32_t devices[kMaxDevices];  // whose events it does not want
  uint8_t* bytes;
};

// A process can be killed holding the lock, which the next one then takes (shm::Lock). So one
// store makes each change: tail for an event queued, head for one taken, used for a watcher.
struct Shared {
  std::atomic<uint32_t> wanted;
  shm::Lock lock;
  Watcher watchers[kWatchers];
};

Shared* g_shared = nullptr;
int g_ringer = -1;  // every process's, from before the first fork
sockaddr_un g_ringer_name;
socklen_t g_ringer_len;
// Set where a watcher is made or received and kept by a fork, so other processes' reads look no
// further.
std::atomic<bool> g_have_watcher{false};

// A doorbell's address: a NUL (the abstract namespace), this, and its number. The number is
// random, so one that closed is never another's later.
constexpr char kNamePrefix[] = "\0idroid-fsevents-";
constexpr size_t kPrefixBytes = sizeof kNamePrefix - 1;
constexpr socklen_t kNameLen = offsetof(sockaddr_un, sun_path) + kPrefixBytes + sizeof(uint64_t);

sockaddr_un address(uint64_t name) {
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  memcpy(addr.sun_path, kNamePrefix, kPrefixBytes);
  memcpy(addr.sun_path + kPrefixBytes, &name, sizeof name);
  return addr;
}

uint64_t name_of(int fd) {
  sockaddr_un addr{};
  socklen_t len = sizeof addr;
  if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0 || addr.sun_family != AF_UNIX ||
      len != kNameLen || memcmp(addr.sun_path, kNamePrefix, kPrefixBytes) != 0)
    return 0;
  uint64_t name;
  memcpy(&name, addr.sun_path + kPrefixBytes, sizeof name);
  return name;
}

// The rest is called with the lock held.

Watcher* find(uint64_t name) {
  if (g_shared && name)
    for (Watcher& w : g_shared->watchers)
      if (w.used && w.name == name) return &w;
  return nullptr;
}

void update_wanted() {
  uint32_t types = 0;
  for (const Watcher& w : g_shared->watchers)
    if (w.used) types |= w.types;
  g_shared->wanted.store(types, std::memory_order_relaxed);
}

void release(Watcher& w) {
  w.used.store(false, std::memory_order_release);
  update_wanted();
  shm::free(w.bytes);
  w.bytes = nullptr;
}

enum class Ring { kRung, kFailed, kGone };

Ring ring(Watcher& w) {
  const sockaddr_un addr = address(w.name);
  const int saved = errno;
  const char bell = 0;
  ssize_t n;
  do {
    n = sendto(g_ringer, &bell, 1, MSG_DONTWAIT | MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&addr), kNameLen);
  } while (n < 0 && errno == EINTR);
  // Refused: nobody has the name any more.
  w.quiet = n != 1;
  const Ring result = n == 1 ? Ring::kRung : errno == ECONNREFUSED ? Ring::kGone : Ring::kFailed;
  errno = saved;
  return result;
}

// Whether every descriptor of a watcher has closed, found out without ringing it: one with
// nothing to read would look ready. fd is a socket connected to the ringer. Connecting it to a
// watcher is refused either way and changes nothing: ECONNREFUSED where nobody has the name,
// EPERM where somebody does, who takes datagrams from the ringer alone.
bool gone(int fd, const Watcher& w) {
  const sockaddr_un addr = address(w.name);
  return connect(fd, reinterpret_cast<const sockaddr*>(&addr), kNameLen) != 0 && errno == ECONNREFUSED;
}

void copy_in(Watcher& w, uint64_t at, const void* from, size_t n) {
  const size_t start = at % kQueueBytes, first = n < kQueueBytes - start ? n : kQueueBytes - start;
  memcpy(w.bytes + start, from, first);
  memcpy(w.bytes, static_cast<const uint8_t*>(from) + first, n - first);
}

void copy_from(const Watcher& w, uint64_t at, void* to, size_t n) {
  const size_t start = at % kQueueBytes, first = n < kQueueBytes - start ? n : kQueueBytes - start;
  memcpy(to, w.bytes + start, first);
  memcpy(static_cast<uint8_t*>(to) + first, w.bytes, n - first);
}

void append(Watcher& w, const Queued& q, const File& from, const File* to) {
  if (q.time > w.last) w.last = q.time;
  const size_t size = sizeof q + q.path_len[0] + q.path_len[1];
  const uint64_t head = w.head, tail = w.tail;
  if (head == tail) w.count = 0;
  if (w.count >= w.depth || tail - head + size > kQueueBytes) {
    if (!w.dropped) w.missed = 0;
    w.dropped = true;
    // Also finds a watcher that closed with events left, whose queue nobody will empty. Not at
    // every event lost: at the first, second, fourth and so on.
    ++w.missed;
    if (!w.quiet && (w.missed & (w.missed - 1))) return;
    if (ring(w) == Ring::kGone) release(w);
    return;
  }
  // Rung before the event is there: killed in between, this leaves a reader looking for
  // nothing, not an event nobody is told of. The reader waits for the lock.
  if ((head == tail || w.quiet) && ring(w) == Ring::kGone) return release(w);
  copy_in(w, tail, &q, sizeof q);
  copy_in(w, tail + sizeof q, from.path, q.path_len[0]);
  if (to) copy_in(w, tail + sizeof q + q.path_len[0], to->path, q.path_len[1]);
  w.tail.store(tail + size, std::memory_order_release);
  ++w.count;
}

// Writes records and says whether everything fitted.
struct Writer {
  uint8_t* out;
  size_t cap, n = 0;
  bool fits = true;

  void raw(const void* p, size_t len) {
    if (!fits || len > cap - n) {
      fits = false;
      return;
    }
    memcpy(out + n, p, len);
    n += len;
  }
  void arg(uint16_t type, const void* p, uint16_t len) {
    raw(&type, sizeof type);
    raw(&len, sizeof len);
    raw(p, len);
  }
  void begin(int32_t type, int32_t pid) {
    raw(&type, sizeof type);
    raw(&pid, sizeof pid);
  }
  void end() {
    const uint16_t done = 0xb33f;  // FSE_ARG_DONE
    raw(&done, sizeof done);
  }
};

void write_event(Writer& out, const Queued& q, const char* paths, bool compact, bool extended) {
  // FSE_CONTAINS_DROPPED_EVENTS, in the type's top four bits of 16, for a cut path.
  out.begin(q.type | (extended && q.cut ? 0x2000 : 0), q.pid);
  for (int i = 0; i < 2 && q.path_len[i]; ++i) {
    out.arg(0x0002, paths, q.path_len[i]);  // FSE_ARG_STRING
    paths += q.path_len[i];
    if (!q.has_info[i]) continue;
    const Queued::Info& f = q.info[i];
    if (compact) {
      out.arg(0x000c, &f, sizeof f);  // FSE_ARG_FINFO
    } else {
      out.arg(0x0009, &f.dev, sizeof f.dev);            // FSE_ARG_DEV
      out.arg(0x0007, &f.ino, sizeof f.ino);            // FSE_ARG_INO
      out.arg(0x000a, &f.mode, sizeof f.mode);          // FSE_ARG_MODE
      out.arg(0x0008, &f.uid, sizeof f.uid);            // FSE_ARG_UID
      out.arg(0x000b, &f.document, sizeof f.document);  // FSE_ARG_GID, but XNU gives the document ID
    }
  }
  out.arg(0x0005, &q.time, sizeof q.time);  // FSE_ARG_INT64
  out.end();
}

void drain(int fd) {
  const int saved = errno;
  char bell;
  while (recv(fd, &bell, sizeof bell, MSG_DONTWAIT) >= 0) {}
  errno = saved;
}

}  // namespace

void init() {
  g_shared = static_cast<Shared*>(proc::shared_slot("fsevents", sizeof(Shared)));
  int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  g_ringer_len = sizeof g_ringer_name;
  if (fd >= 0 && (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(sa_family_t)) != 0 ||
                  getsockname(fd, reinterpret_cast<sockaddr*>(&g_ringer_name), &g_ringer_len) != 0)) {
    close(fd);
    fd = -1;
  }
  g_ringer = fd < 0 ? -1 : fileport::add_endpoint(fd);
  if (!g_shared || g_ringer < 0) {
    logf("ikernel: no fsevents: %s", strerror(errno));
    return;
  }
  g_wanted = &g_shared->wanted;
}

void post(int32_t type, int32_t pid, uint64_t time, const File& from, const File* to) {
  if (!wanted(type)) return;
  Queued q{};
  q.time = time;
  q.type = type;
  q.pid = pid;
  int32_t dev = 0;
  for (int i = 0; i < 2; ++i) {
    const File* f = i ? to : &from;
    if (!f) break;
    q.path_len[i] = static_cast<uint16_t>(strnlen(f->path, kPathMax - 1) + 1);
    q.has_info[i] = f->info;
    q.cut |= f->cut;
    if (!f->info) continue;
    q.info[i] = {f->ino, f->dev, f->mode, f->uid, f->document};
    dev = f->dev;  // the filter goes by the last one, as in XNU
  }
  shm::Hold hold(g_shared->lock);
  for (Watcher& w : g_shared->watchers) {
    if (!w.used || !(w.types >> type & 1u)) continue;
    bool skip = false;
    for (uint32_t i = 0; i < w.ndevices && !skip; ++i) skip = w.devices[i] == dev;
    if (!skip) append(w, q, from, to);
  }
}

int clone(const int8_t* list, int32_t count, int32_t depth, int* error) {
  if (count <= 0 || count > kMaxListed) {
    *error = d::EINVAL_;
    return -1;
  }
  if (!g_wanted) {
    *error = d::ENOMEM_;
    return -1;
  }
  uint32_t types = 0;
  for (int i = 0; i < count && i < kTypes; ++i)
    if (list[i] == 1) types |= 1u << i;
  // On iOS a watcher is as idle as before: what its fseventsd does with events is untried.
  if (!d::g_macos_ssv) types = 0;

  // No fork while the descriptor is half made: the child would keep the watcher alive.
  Hold guard(trap::g_open_lock);
  // Not close-on-exec, as XNU's is not.
  int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
  uint64_t name = 0;
  if (getrandom(&name, sizeof name, 0) != sizeof name || !name) {
    if (fd >= 0) close(fd);
    *error = d::EAGAIN_;
    return -1;
  }
  const sockaddr_un addr = address(name);
  // Connected before it has a name to be sent to by, so nothing but a ring ever arrives.
  if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&g_ringer_name), g_ringer_len) != 0 ||
      bind(fd, reinterpret_cast<const sockaddr*>(&addr), kNameLen) != 0) {
    *error = d::err(errno);
    if (fd >= 0) close(fd);
    return -1;
  }
  auto* bytes = static_cast<uint8_t*>(shm::alloc_raw(kQueueBytes));
  if (!bytes) {
    close(fd);
    *error = d::ENOMEM_;
    return -1;
  }
  shm::Hold hold(g_shared->lock);
  Watcher* slot = nullptr;
  for (int look = 0; look < 2 && !slot; ++look) {
    for (Watcher& w : g_shared->watchers) {
      if (w.used && look && gone(fd, w)) release(w);
      if (!w.used) {
        slot = &w;
        break;
      }
    }
  }
  if (!slot) {
    shm::free(bytes);
    close(fd);
    *error = d::ENOSPC_;
    return -1;
  }
  if (depth <= 0 || depth > 100 * kDefaultDepth) depth = kDefaultDepth;
  slot->compact = slot->extended = slot->dropped = slot->quiet = false;
  slot->name = name;
  slot->types = types;
  slot->depth = static_cast<uint32_t>(depth) - 1;  // XNU's ring keeps one place free
  slot->count = slot->ndevices = 0;
  slot->last = 0;
  slot->head = slot->tail = 0;
  slot->bytes = bytes;
  slot->used.store(true, std::memory_order_release);
  update_wanted();
  g_have_watcher.store(true, std::memory_order_relaxed);
  return fd;
}

uint64_t watcher(int fd) {
  if (!g_have_watcher.load(std::memory_order_relaxed)) return 0;
  const int saved = errno;
  const uint64_t name = name_of(fd);
  errno = saved;
  if (!name) return 0;
  shm::Hold hold(g_shared->lock);
  return find(name) ? name : 0;
}

void fd_received(int fd) {
  const int saved = errno;
  if (name_of(fd)) g_have_watcher.store(true, std::memory_order_relaxed);
  errno = saved;
}

long take(uint64_t name, uint8_t* out, size_t cap) {
  shm::Hold hold(g_shared->lock);
  Watcher* w = find(name);
  if (!w) return 0;
  Writer writer{out, cap};
  size_t whole = 0;
  if (w->dropped) {
    writer.begin(kEventsDropped, 0);
    writer.end();
    if (!writer.fits) return -1;
    whole = writer.n;
    w->dropped = false;
  }
  for (uint64_t head; (head = w->head) != w->tail;) {
    Queued q;
    char paths[2 * kPathMax];
    copy_from(*w, head, &q, sizeof q);
    const size_t len = q.path_len[0] + q.path_len[1];
    copy_from(*w, head + sizeof q, paths, len);
    write_event(writer, q, paths, w->compact, w->extended);
    if (!writer.fits) return whole ? static_cast<long>(whole) : -1;
    whole = writer.n;
    w->head.store(head + sizeof q + len, std::memory_order_release);
    if (w->count) --w->count;
  }
  return static_cast<long>(whole);
}

void settle(uint64_t name, int fd, bool lost) {
  shm::Hold hold(g_shared->lock);
  // The number may be another file's by now, whose data is not to be taken.
  if (name_of(fd) == name) drain(fd);
  Watcher* w = find(name);
  if (!w) return;
  if (lost) w->dropped = true;
  // Rung again rather than left: a kqueue that reports each change once has reported that one.
  if (w->head != w->tail || w->dropped) ring(*w);
}

int want(uint64_t name, uint32_t request) {
  shm::Hold hold(g_shared->lock);
  Watcher* w = find(name);
  if (!w) return d::EBADF_;
  (request == kWantCompact ? w->compact : w->extended) = true;
  return 0;
}

int filter_devices(uint64_t name, const int32_t* devices, uint32_t count) {
  if (count > kMaxDevices) return d::EINVAL_;
  shm::Hold hold(g_shared->lock);
  Watcher* w = find(name);
  if (!w) return d::EBADF_;
  w->ndevices = 0;
  if (count) memcpy(w->devices, devices, count * sizeof *devices);
  w->ndevices = count;
  return 0;
}

int current_id(uint64_t name, uint64_t* id) {
  shm::Hold hold(g_shared->lock);
  const Watcher* w = find(name);
  if (!w) return d::EBADF_;
  *id = w->last;
  return 0;
}

}  // namespace idroid::fsevents
