// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// /dev/fsevents: what the guest's file system calls tell fseventsd, which Finder and every
// FSEvents client hear it from.
//
// The interface is Darwin's <sys/fsevents.h>. FSEVENTS_CLONE on the device (root's alone to
// open) makes a watcher: the event types it wants, a queue, and a descriptor its events are
// read from. As in XNU (bsd/vfs/vfs_fsevents.c, read for its behavior only), a slow watcher
// never holds up a file system call: a full queue loses the event, and the next read starts
// with FSE_EVENTS_DROPPED, at which fseventsd has its clients scan again.
//
// Guest processes are host processes, so the watchers and their queues are in the shared arena
// (one per guest system), and a file system call puts its event there itself. The watcher's
// descriptor is a doorbell: a Unix datagram socket holding one byte while there is something
// to read, which is what a blocking read, select and kqueue wait for. No event goes through it.
//  - It has a random name in the host's abstract namespace. That name is the watcher: it is the
//    same through dup, fork and exec, and gone once the last descriptor closed, however that
//    came about. Ringing it then fails, and the watcher's slot is taken back.
//  - It is connected to the one socket every guest process inherits to ring with (init), so
//    the host refuses a datagram from anybody else, and no call makes a descriptor to notify.
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "darwin.h"

namespace idroid::fsevents {

// The ioctls: FSEVENTS_CLONE, _IOW('s', 1, 24 bytes), on the device, and a watcher's own,
// DEVICE_FILTER, _IOW('s', 100, 12 bytes: its struct is packed to 4), WANT_COMPACT_EVENTS and
// WANT_EXTENDED_INFO, _IO('s', 101 and 102), and GET_CURRENT_ID, _IOR('s', 103, uint64_t).
inline constexpr uint32_t kClone = 0x80187301u;
inline constexpr uint32_t kDeviceFilter = 0x800c7364u;
inline constexpr uint32_t kWantCompact = 0x20007365u;
inline constexpr uint32_t kWantExtended = 0x20007366u;
inline constexpr uint32_t kGetCurrentId = 0x40087367u;

// The event types made here (FSE_*): changes of a directory's entries. Not made: changes of a
// file's contents, attributes, owner, mode and document ID, clone pairs, and exchanges.
inline constexpr int32_t kCreateFile = 0, kDelete = 1, kRename = 3, kCreateDir = 7;
inline constexpr int kTypes = 16;               // FSE_MAX_EVENTS
inline constexpr int32_t kEventsDropped = 999;  // FSE_EVENTS_DROPPED

inline constexpr uint32_t kModeHardLink = 1u << 31;  // FSE_MODE_HLINK, in an event's mode

// XNU's limits.
inline constexpr int kWatchers = 8, kMaxListed = 4096, kMaxDevices = 256, kDefaultDepth = 4096;
inline constexpr size_t kPathMax = 1024, kMinRead = 2048;

// What an event says of one file. Without info it has only the path, as a rename's destination
// that did not exist.
struct File {
  uint64_t ino = 0;
  int32_t dev = 0;
  uint32_t mode = 0, uid = 0, document = 0;
  bool info = false;
  bool cut = false;  // the path was too long: it is a parent's
  char path[kPathMax];
};

// The types some watcher wants, a bit each. In the arena; null before init.
extern std::atomic<uint32_t>* g_wanted;
// Whether to make an event of this type at all. Asked before anything is looked up for one.
inline bool wanted(int32_t type) {
  return g_wanted && (g_wanted->load(std::memory_order_relaxed) >> type & 1u);
}

// Before the first guest fork: the shared state, and the socket every process rings with.
void init();

// Gives the event to every watcher that wants it; to is a rename's destination. Never waits
// for a watcher.
void post(int32_t type, int32_t pid, uint64_t time, const File& from, const File* to = nullptr);

// A new watcher's descriptor, or -1 with a Darwin errno in *error. list has count dispositions
// by event type (FSE_REPORT is 1).
int clone(const int8_t* list, int32_t count, int32_t depth, int* error);

// Which watcher fd is, or 0. Costs nothing in a process that no watcher was made in, forked into
// or sent to.
uint64_t watcher(int fd);
// Tells of a descriptor another process sent, for watcher(): it may be one of a watcher.
void fd_received(int fd);

// The next events of a watcher, whole records up to cap bytes, into out: the bytes written, 0
// with none there, or -1 where the first does not fit.
long take(uint64_t watcher, uint8_t* out, size_t cap);
// After reading: leaves the doorbell rung only if there is more. lost says that events taken
// did not reach the guest. Called with fd kept from being closed or replaced meanwhile.
void settle(uint64_t watcher, int fd, bool lost = false);

// A watcher's ioctls: 0 or a Darwin errno.
int want(uint64_t watcher, uint32_t request);
int filter_devices(uint64_t watcher, const int32_t* devices, uint32_t count);  // those not to report
int current_id(uint64_t watcher, uint64_t* id);

// read(2) on a watcher. Waits while there is nothing (EAGAIN where fd is nonblocking, which
// XNU ignores). *error is a Darwin errno, wait(fd) a host one or 0 once the doorbell rang.
// fd has to stay the watcher's until this returns, as a number of the guest's own may not.
// As in XNU, 0 bytes where the next event is larger than len: it stays for a larger read.
template <typename Wait, typename CopyOut, typename Settle>
long read_events(uint64_t w, int fd, uint64_t addr, size_t len, int* error, Wait&& wait, CopyOut&& copy_out,
                 Settle&& settle) {
  *error = 0;
  if (len < kMinRead) {
    *error = darwin::EINVAL_;
    return -1;
  }
  for (;;) {
    uint8_t out[4096];
    size_t total = 0;
    long n = 0;
    bool lost = false;
    while (total < len && (n = take(w, out, len - total < sizeof out ? len - total : sizeof out)) > 0) {
      if (!copy_out(addr + total, out, static_cast<size_t>(n))) {
        lost = true;
        break;
      }
      total += static_cast<size_t>(n);
    }
    settle(w, fd, lost);
    if (total || n < 0) return static_cast<long>(total);
    if (lost) {
      *error = darwin::EFAULT_;
      return -1;
    }
    if (int e = wait(fd)) {
      *error = darwin::err(e);
      return -1;
    }
  }
}

// The numbers /dev/fsevents is open at in this process, which FSEVENTS_CLONE is taken on. The
// device is /dev/null on the host, so nothing in the descriptor tells. A number leaves when its
// descriptor is closed, and a duplicate joins. Entries are claimed and dropped by
// compare-exchange, so an open racing a close takes or frees no other's.
inline constexpr int kFree = -1;  // an entry with none
inline constexpr size_t kMaxDevicesOpen = 64;

struct Devices {
  std::atomic<int> fd[kMaxDevicesOpen];

  Devices() {
    for (std::atomic<int>& f : fd) f.store(kFree, std::memory_order_relaxed);
  }

  bool has(int f) const {
    if (f < 0) return false;  // a free entry reads as kFree, which no descriptor number is
    for (const std::atomic<int>& e : fd)
      if (e.load(std::memory_order_relaxed) == f) return true;
    return false;
  }

  bool note(int f) {
    if (f < 0) return false;
    if (has(f)) return true;
    for (std::atomic<int>& e : fd) {
      int free = kFree;
      if (e.compare_exchange_strong(free, f, std::memory_order_relaxed)) return true;
    }
    return false;
  }

  void forget(int f) {
    for (std::atomic<int>& e : fd) {
      int held = f;
      e.compare_exchange_strong(held, kFree, std::memory_order_relaxed);
    }
  }
};

inline Devices& devices() {
  static Devices d;
  return d;
}

inline bool note(int fd) { return devices().note(fd); }
inline void forget(int fd) { devices().forget(fd); }
inline bool is_device(int fd) { return devices().has(fd); }

inline void fd_duplicated(int from, int to) {
  if (from == to) return;
  forget(to);
  if (is_device(from)) note(to);
}

}  // namespace idroid::fsevents
