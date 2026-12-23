// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of kernel/fsevents.cpp: the bytes of a record in each form, the queue at its ends
// and past them, watchers that come, go and are killed, what is refused, and posts from many
// processes at once, some of them killed in the middle. tests/guest/fsevents.c tests the
// system calls that make the events.
//   scripts/test-host.sh
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "../../kernel/darwin.h"
#include "../../kernel/fileport.h"
#include "../../kernel/fsevents.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"

namespace idroid {
bool thread_ending() { return false; }
namespace proc {
void* shared_slot(const char*, size_t size) {
  static void* slot = shm::alloc(size);
  return slot;
}
}  // namespace proc
namespace fileport {
int add_endpoint(int fd) {
  int high = fcntl(fd, F_DUPFD_CLOEXEC, 900);
  close(fd);
  return high;
}
}  // namespace fileport
}  // namespace idroid

// The host refusing to ring, as it may when it is short of memory.
static bool refuse_rings = false;
extern "C" ssize_t __real_sendto(int, const void*, size_t, int, const sockaddr*, socklen_t);
extern "C" ssize_t __wrap_sendto(int fd, const void* p, size_t n, int flags, const sockaddr* to, socklen_t len) {
  if (!refuse_rings) return __real_sendto(fd, p, n, flags, to, len);
  errno = ENOBUFS;
  return -1;
}

namespace {

namespace d = idroid::darwin;
namespace f = idroid::fsevents;

int failures = 0;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  failures += !ok;
}

f::File file(const char* path, bool info = true) {
  f::File out;
  if (info) out.ino = 7, out.dev = 3, out.mode = 0100644, out.uid = 501, out.document = 9, out.info = true;
  snprintf(out.path, sizeof out.path, "%s", path);
  return out;
}

int open_watcher(int depth = 0, int32_t only = -1) {
  int8_t list[f::kTypes];
  memset(list, only < 0, sizeof list);
  if (only >= 0) list[only] = 1;
  int e = 0;
  const int fd = f::clone(list, f::kTypes, depth, &e);
  errno = e;
  return fd;
}

bool rung(int fd) {
  pollfd p{fd, POLLIN, 0};
  return poll(&p, 1, 0) == 1;
}

// Reads what fd has: the number of events, or -1 for bytes that are no records.
struct Got { int events = 0, dropped = 0; bool broken = false; };
Got read_all(int fd, size_t len = 4096) {
  Got got;
  const uint64_t w = f::watcher(fd);
  static uint8_t buf[65536];
  while (rung(fd) && !got.broken) {
    int e;
    const long n = f::read_events(w, fd, reinterpret_cast<uint64_t>(buf), len, &e, [](int) { return EAGAIN; },
                                  [](uint64_t to, const void* from, size_t size) {
                                    memcpy(reinterpret_cast<void*>(to), from, size);
                                    return true;
                                  }, f::settle);
    if (n <= 0) return got;
    for (long at = 0; at < n && !got.broken;) {
      int32_t type;
      memcpy(&type, buf + at, 4);
      at += 8;
      ++(type == f::kEventsDropped ? got.dropped : got.events);
      for (;;) {
        uint16_t arg, size;
        memcpy(&arg, buf + at, 2);
        at += 2;
        if (arg == 0xb33f) break;
        memcpy(&size, buf + at, 2);
        at += 2;
        if (at + size > n || (arg == 2 && (buf[at] != '/' || strnlen(reinterpret_cast<char*>(buf + at), size) != size - 1u))) {
          got.broken = true;
          break;
        }
        at += size;
      }
    }
  }
  return got;
}

// Runs fn in a child, which ends with this process: its pid, or -1 where none could be made,
// which is a failure here. Such a pid must not reach kill, for which -1 is every process.
template <typename Fn>
pid_t child(Fn&& fn) {
  fflush(stdout);
  const pid_t parent = getpid(), pid = fork();
  if (!pid) {
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent) _exit(1);
    idroid::shm::reset_after_fork();
    fn();
    _exit(0);
  }
  if (pid < 0) check(false, "a child process");
  return pid;
}

// Kills and reaps a child, if it was made.
void end_child(pid_t pid) {
  if (pid <= 0) return;
  kill(pid, SIGKILL);
  while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
}

void records() {
  const f::File a = file("/a"), b = file("/bb", false);
  const int fd = open_watcher();
  const uint64_t w = f::watcher(fd);
  uint8_t out[4096];
  check(fd >= 0 && w && !rung(fd), "a new watcher has nothing to read");
  f::post(f::kCreateFile, 42, 77, a);
  check(rung(fd), "an event rings");
  const uint8_t plain[] = {0, 0, 0, 0, 42, 0, 0, 0,              // type, pid
                           2, 0, 3, 0, '/', 'a', 0,              // FSE_ARG_STRING
                           9, 0, 4, 0, 3, 0, 0, 0,               // FSE_ARG_DEV
                           7, 0, 8, 0, 7, 0, 0, 0, 0, 0, 0, 0,   // FSE_ARG_INO
                           10, 0, 4, 0, 0xa4, 0x81, 0, 0,        // FSE_ARG_MODE
                           8, 0, 4, 0, 0xf5, 1, 0, 0,            // FSE_ARG_UID
                           11, 0, 4, 0, 9, 0, 0, 0,              // FSE_ARG_GID, the document ID
                           5, 0, 8, 0, 77, 0, 0, 0, 0, 0, 0, 0,  // FSE_ARG_INT64, the time
                           0x3f, 0xb3};                          // FSE_ARG_DONE
  check(f::take(w, out, sizeof out) == sizeof plain && !memcmp(out, plain, sizeof plain), "a plain record");
  // Queued before the watcher asks for the compact form, read in it.
  f::post(f::kRename, 42, 78, a, &b);
  check(!f::want(w, f::kWantCompact), "a watcher turns compact");
  const uint8_t compact[] = {3, 0, 0, 0, 42, 0, 0, 0, 2, 0, 3, 0, '/', 'a', 0,
                             12, 0, 24, 0, 7, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0,  // FSE_ARG_FINFO
                             0xa4, 0x81, 0, 0, 0xf5, 1, 0, 0, 9, 0, 0, 0,
                             2, 0, 4, 0, '/', 'b', 'b', 0,  // a destination that did not exist
                             5, 0, 8, 0, 78, 0, 0, 0, 0, 0, 0, 0, 0x3f, 0xb3};
  check(f::take(w, out, sizeof out) == sizeof compact && !memcmp(out, compact, sizeof compact),
        "a compact rename, of an event queued before");
  uint64_t id = 0;
  check(!f::current_id(w, &id) && id == 78, "the current id is the newest event's time");
  f::File cut = a;
  cut.cut = true;
  int32_t type;
  f::post(f::kDelete, 1, 79, cut);
  f::take(w, out, sizeof out);
  memcpy(&type, out, 4);
  check(type == f::kDelete, "a cut path is not told of unasked");
  f::want(w, f::kWantExtended);
  f::post(f::kDelete, 1, 80, cut);
  f::take(w, out, sizeof out);
  memcpy(&type, out, 4);
  check(type == (f::kDelete | 0x2000), "and is with extended information");
  f::post(f::kDelete, 1, 81, a);
  check(f::take(w, out, 20) == -1 && f::take(w, out, sizeof out) > 20, "an event that does not fit stays");
  f::settle(w, fd);
  check(!rung(fd) && f::take(w, out, sizeof out) == 0, "nothing is left");
  f::settle(w, fd, true);
  const uint8_t dropped[] = {0xe7, 3, 0, 0, 0, 0, 0, 0, 0x3f, 0xb3};
  check(rung(fd) && f::take(w, out, sizeof out) == sizeof dropped && !memcmp(out, dropped, sizeof dropped),
        "events that did not reach the guest are told of as dropped");
  close(fd);
}

void refusals() {
  int e = 0;
  int8_t list[1] = {1};
  check(f::clone(list, 0, 0, &e) < 0 && e == d::EINVAL_, "no types");
  check(f::clone(list, f::kMaxListed + 1, 0, &e) < 0 && e == d::EINVAL_, "too many types");
  check(!f::watcher(0) && !f::watcher(-1), "other descriptors are no watchers");
  int fds[f::kWatchers + 1], n = 0;
  while (n <= f::kWatchers && (fds[n] = open_watcher()) >= 0) ++n;
  check(n == f::kWatchers && errno == d::ENOSPC_, "as many watchers as XNU has");
  bool quiet = true;
  for (int i = 0; i < n; ++i) quiet &= !rung(fds[i]);
  check(quiet, "and one too many leaves the others with nothing to read");
  while (n) close(fds[--n]);
  rlimit was, none;
  getrlimit(RLIMIT_NOFILE, &was);
  none = was;
  none.rlim_cur = 3;
  setrlimit(RLIMIT_NOFILE, &none);
  check(open_watcher() < 0 && errno == d::EMFILE_, "no descriptor to be had");
  setrlimit(RLIMIT_NOFILE, &was);

  const int fd = open_watcher();
  sockaddr_un addr{};
  socklen_t len = sizeof addr;
  getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
  const int other = socket(AF_UNIX, SOCK_DGRAM, 0);
  check(sendto(other, "x", 1, MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&addr), len) < 0 && errno == EPERM && !rung(fd),
        "nobody else rings a watcher");
  close(other);
  const int32_t devices[2] = {5, 3};
  const uint64_t w = f::watcher(fd);
  check(f::filter_devices(w, devices, f::kMaxDevices + 1) == d::EINVAL_ && !f::filter_devices(w, devices, 2), "a filter");
  f::post(f::kDelete, 1, 1, file("/a"));
  check(!rung(fd), "a device left out");
  f::filter_devices(w, nullptr, 0);
  f::post(f::kDelete, 1, 1, file("/a"));
  check(read_all(fd).events == 1, "and let in again");
  close(fd);
}

void lifetimes() {
  // The last test's watcher is closed, which the first event for it finds.
  f::post(f::kDelete, 1, 1, file("/a"));
  check(!f::wanted(f::kDelete), "with no watcher, no event is wanted");
  int fd = open_watcher(0, f::kDelete);
  check(f::wanted(f::kDelete) && !f::wanted(f::kCreateFile), "only the types asked for are");
  const int copy = dup(fd);
  close(fd);
  check(f::watcher(copy) != 0, "a duplicate is the same watcher");
  int ready[2];
  if (pipe(ready)) abort();
  const pid_t pid = child([&] { char c = 1; if (write(ready[1], &c, 1) == 1) pause(); });
  close(ready[1]);  // so that the read ends without the child too
  char c;
  const bool started = pid > 0 && read(ready[0], &c, 1) == 1;
  close(ready[0]);
  check(started, "a child holds it");
  close(copy);
  f::post(f::kDelete, 1, 1, file("/a"));
  check(!started || f::wanted(f::kDelete), "it lives on in a child");
  end_child(pid);
  // It had an event left, so only a full queue or a clone short of room looks.
  int fds[f::kWatchers], n = 0;
  while (n < f::kWatchers && (fds[n] = open_watcher(0, f::kRename)) >= 0) ++n;
  check(n == f::kWatchers && !f::wanted(f::kDelete), "a killed holder's place is taken back");
  while (n) close(fds[--n]);
  f::post(f::kRename, 1, 1, file("/a"));
  // One closed with its queue full.
  fd = open_watcher(4);
  for (int i = 0; i < 3; ++i) f::post(f::kDelete, 1, 1, file("/a"));
  close(fd);
  f::post(f::kDelete, 1, 1, file("/a"));
  check(!f::wanted(f::kDelete), "and a full queue's");
  // One that lost events before it closed.
  fd = open_watcher(4);
  for (int i = 0; i < 10; ++i) f::post(f::kDelete, 1, 1, file("/a"));
  close(fd);
  for (int i = 0; i < 10; ++i) f::post(f::kDelete, 1, 1, file("/a"));
  check(!f::wanted(f::kDelete), "and one's that had lost events, with no clone to look");
  // Its number is another socket's by the time a read settles.
  fd = open_watcher();
  const uint64_t w = f::watcher(fd);
  int other[2];
  if (socketpair(AF_UNIX, SOCK_DGRAM, 0, other) || dup2(other[0], fd) < 0 || write(other[1], "x", 1) != 1) abort();
  f::settle(w, fd);
  check(rung(fd), "another socket's data is left alone");
  close(fd), close(other[0]), close(other[1]);
  f::post(f::kDelete, 1, 1, file("/a"));
}

void overflow() {
  int fd = open_watcher(8);
  for (int i = 0; i < 20; ++i) f::post(f::kDelete, 1, i, file("/a"));
  Got got = read_all(fd);
  check(got.events == 7 && got.dropped == 1, "a queue of 8 holds 7, and says that it lost some once");
  f::post(f::kDelete, 1, 21, file("/a"));
  got = read_all(fd);
  check(got.events == 1 && !got.dropped, "then goes on");
  close(fd);

  fd = open_watcher();
  refuse_rings = true;
  for (int i = 0; i < 3; ++i) f::post(f::kDelete, 1, i, file("/a"));
  const bool silent = !rung(fd);
  refuse_rings = false;
  f::post(f::kDelete, 1, 3, file("/a"));
  check(silent && read_all(fd).events == 4, "a ring the host refused is made up for by the next event");
  close(fd);

  // By size: two longest paths an event, more than the queue has bytes for.
  char longest[f::kPathMax];
  memset(longest, 'x', sizeof longest);
  longest[0] = '/';
  longest[sizeof longest - 1] = 0;
  const f::File a = file(longest), b = file(longest);
  fd = open_watcher();
  for (int i = 0; i < 1000; ++i) f::post(f::kRename, 1, i, a, &b);
  got = read_all(fd, 60000);
  check(!got.broken && got.dropped == 1 && got.events > 400 && got.events < 1000, "a queue full by its bytes");
  // Round and round the queue's end, with records of many sizes.
  int bad = 0;
  for (int i = 0; i < 20000; ++i) {
    longest[1 + i % 900] = 0;
    const f::File one = file(longest);
    longest[1 + i % 900] = 'x';
    f::post(f::kRename, 1, i, one, i % 3 ? &b : nullptr);
    if (i % 50 == 49) {
      got = read_all(fd);
      bad += got.broken || got.events != 50 || got.dropped;
    }
  }
  check(!bad, "records stay whole around the queue's end");
  close(fd);
}

void crowd() {
  constexpr int kProcesses = 6, kEach = 5000;
  int fd = open_watcher(409600);
  pid_t pids[kProcesses];
  int made = 0;  // the children there are: pids up to it
  while (made < kProcesses) {
    const int p = made;
    const pid_t pid = child([&] {
      for (int i = 0; i < kEach; ++i) {
        char path[64];
        snprintf(path, sizeof path, "/%d/%d", p, i);
        f::post(f::kCreateFile, getpid(), i, file(path));
      }
    });
    if (pid < 0) break;
    pids[made++] = pid;
  }
  Got sum;
  auto add = [&](int from) {
    const Got g = read_all(from);
    sum.events += g.events, sum.dropped += g.dropped, sum.broken |= g.broken;
  };
  bool ended_well = true;
  for (int p = 0; p < made; ++p) {
    int status = 0;
    pid_t got;
    while ((got = waitpid(pids[p], &status, WNOHANG)) == 0 || (got < 0 && errno == EINTR)) add(fd);
    ended_well &= got == pids[p] && WIFEXITED(status) && !WEXITSTATUS(status);
  }
  add(fd);
  check(ended_well, "every process ends by itself");
  check(!sum.broken && (sum.dropped || sum.events == made * kEach), "every process's events, or word of a loss");
  printf("   %d events, %d losses\n", sum.events, sum.dropped);

  // Killed wherever they are, the lock and the queue included.
  sum = {};
  made = kProcesses;
  for (int round = 0; round < 60 && made == kProcesses; ++round) {
    for (made = 0; made < kProcesses; ++made) {
      pids[made] = child([&] { for (int i = 0;; ++i) f::post(f::kRename, 1, i, file("/some/path"), nullptr); });
      if (pids[made] < 0) break;
    }
    usleep(2000 + 137 * (round % 20));
    for (int p = 0; p < made; ++p) end_child(pids[p]);
    add(fd);
  }
  check(!sum.broken && sum.events > 0, "writers killed in the middle leave whole records");
  f::post(f::kDelete, 1, 1, file("/a"));
  check(read_all(fd).events == 1, "and a queue that works");
  close(fd);
}

void devices() {
  check(!f::is_device(30) && !f::is_device(-1) && !f::note(-1), "a number not noted is no device");
  check(f::note(30) && f::is_device(30), "one noted is");
  f::fd_duplicated(30, 31);
  f::forget(30);
  check(!f::is_device(30) && f::is_device(31), "its duplicate stays one when it closes");
  f::fd_duplicated(9, 31);
  check(!f::is_device(31), "and stops where another file takes its number");
  for (int i = 0; i < static_cast<int>(f::kMaxDevicesOpen); ++i) f::note(100 + i);
  check(!f::note(99) && f::note(100), "a full table says so");
}

}  // namespace

int main() {
  alarm(120);
  check(f::kDeviceFilter == ((2u << 30) | (12u << 16) | ('s' << 8) | 100) &&
            f::kGetCurrentId == ((1u << 30) | (8u << 16) | ('s' << 8) | 103), "the ioctls' numbers");
  f::post(f::kDelete, 1, 1, file("/a"));
  int e = 0;
  int8_t list[1] = {1};
  check(!f::wanted(f::kDelete) && f::clone(list, 1, 0, &e) < 0 && e == d::ENOMEM_, "nothing before init");
  idroid::shm::init();
  f::init();
  const int idle = open_watcher();
  f::post(f::kDelete, 1, 1, file("/a"));
  check(idle >= 0 && !rung(idle), "an iOS watcher is idle");
  close(idle);
  d::g_macos_ssv = true;
  // Its place is found free.
  records();
  refusals();
  lifetimes();
  overflow();
  crowd();
  devices();
  if (failures) return 1;
  printf("all fseventsidtest checks passed\n");
  return 0;
}
