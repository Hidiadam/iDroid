// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the kernel's locks (built for Android, run on the device): shm::Lock,
// mutual exclusion across processes and recovery of a lock whose owner was killed while
// holding it, and fcntl's advisory locks, whose owner a query reports as a guest pid.
//   scripts/test-host.sh
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include <sys/mman.h>

#include "../../kernel/bsd_lock.h"
#include "../../kernel/commpage.h"
#include "../../kernel/darwin.h"
#include "../../kernel/lock.h"
#include "../../kernel/proc.h"
#include "../../kernel/shm.h"
#include "../../kernel/vm.h"

static std::atomic<int> g_recoveries{0};

namespace idroid {
void logf(const char* fmt, ...) {
  if (fmt && strstr(fmt, "recovered a lock")) g_recoveries.fetch_add(1, std::memory_order_relaxed);
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc('\n', stderr);
  abort();
}
namespace trap {
bool copy_in(void* dst, uint64_t src, size_t n) {
  if (!vm::range_in_guest(src, n)) return false;
  iovec local{dst, n}, remote{reinterpret_cast<void*>(src), n};
  return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}
bool copy_out(uint64_t dst, const void* src, size_t n) {
  if (!vm::range_in_guest(dst, n)) return false;
  iovec local{const_cast<void*>(src), n}, remote{reinterpret_cast<void*>(dst), n};
  return process_vm_writev(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(n);
}
}  // namespace trap
}  // namespace idroid

using namespace idroid;

struct Shared {
  shm::Lock lock;
  uint64_t counter;
  std::atomic<uint32_t> held;
};

static double now() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

// Darwin's struct flock, as a guest passes it: the ABI the kernel converts.
struct DFlock {
  int64_t start, len;
  int32_t pid;
  int16_t type, whence;
};
enum : int16_t { kRead = 1, kUnlock = 2, kWrite = 3 };
enum : int { kGetlk = 7, kSetlk = 8, kSetlkwTimeout = 10,
             kOfdSetlk = 90, kOfdGetlk = 92, kOfdSetlkwTimeout = 93 };

static DFlock* g_lock_buf;  // a page in the guest's address range

// Runs one of fcntl's lock commands on a Darwin struct flock in guest memory.
static trap::Sys guest_lock(int fd, int cmd, DFlock& df) {
  memcpy(g_lock_buf, &df, sizeof df);
  trap::Sys r = trap::do_fcntl_lock(fd, cmd, reinterpret_cast<uint64_t>(g_lock_buf));
  memcpy(&df, g_lock_buf, sizeof df);
  return r;
}

// A different open description holds an OFD write lock throughout this wait.
// Darwin's flocktimeout appends a timespec to the flock written by guest_lock.
static void check_timeout(int fd, int cmd, int& failures) {
  const timespec timeout{0, 750000};
  memcpy(g_lock_buf + 1, &timeout, sizeof timeout);
  DFlock df{120, 1, 0, kWrite, SEEK_SET};
  const double start = now();
  const auto r = guest_lock(fd, cmd, df);
  const double elapsed = now() - start;
  // Scheduling can lengthen a wait, but it must not expire early.
  const bool ok = r.err == darwin::ETIMEDOUT_ && elapsed >= timeout.tv_nsec / 1e9;
  printf("timed lock %d: %s (err %d, %.1f us)\n", cmd, ok ? "ok" : "FAILED", r.err, elapsed * 1e6);
  if (!ok) failures++;
}

// What a query found: type, owner pid and range. A query that finds nothing reports
// only F_UNLCK; the other fields are not defined then.
struct Found {
  int16_t type;
  int32_t pid;
  int64_t start, len;
};

// Asks a query in a child process - another guest process - and checks its answer.
// `path` opens the child its own descriptor (its own open file description), for an
// OFD lock, which a query from the holder's own description does not see.
static void check_query(const char* what, const char* path, int fd, int cmd, DFlock df,
                        Found want, int& failures) {
  fflush(stdout);  // a child's flush must not print the parent's buffered lines again
  pid_t c = fork();
  if (c == 0) {
    int qfd = path ? open(path, O_RDWR) : fd;
    trap::Sys r = guest_lock(qfd, cmd, df);
    bool ok = r.err == 0 && df.type == want.type;
    if (want.type != kUnlock)
      ok = ok && df.pid == want.pid && df.start == want.start && df.len == want.len;
    printf("%s: %s (err %d, type %d, pid %d, %lld+%lld)\n", what, ok ? "ok" : "FAILED", r.err,
           df.type, df.pid, (long long)df.start, (long long)df.len);
    fflush(stdout);
    _exit(ok ? 0 : 1);
  }
  int st = 0;
  waitpid(c, &st, 0);
  if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) failures++;
}

static std::atomic<int> g_lock_sigusr1_seen{0};
static_assert(std::atomic<int>::is_always_lock_free);

static void on_lock_sigusr1(int) {
  g_lock_sigusr1_seen.fetch_add(1, std::memory_order_release);
}

static bool thread_is_sleeping(int tid) {
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
  int fd = open(path, O_RDONLY);
  if (fd < 0) return false;
  char buf[512];
  ssize_t n = read(fd, buf, sizeof(buf) - 1);
  close(fd);
  if (n <= 0) return false;
  buf[n] = '\0';
  const char* rparen = strrchr(buf, ')');
  return rparen && rparen[1] == ' ' && rparen[2] == 'S';
}

static bool wait_thread_sleeping(int tid, double timeout_s) {
  const double deadline = now() + timeout_s;
  while (now() < deadline) {
    if (thread_is_sleeping(tid)) return true;
    struct timespec ts{0, 200 * 1000};
    nanosleep(&ts, nullptr);
  }
  return false;
}

static int wait_atomic_nonzero(const std::atomic<int>& v, double timeout_s) {
  const double deadline = now() + timeout_s;
  for (;;) {
    int cur = v.load(std::memory_order_acquire);
    if (cur != 0) return cur;
    if (now() >= deadline) return 0;
    struct timespec ts{0, 100 * 1000};
    nanosleep(&ts, nullptr);
  }
}

struct LockErrnoState {
  idroid::Lock lock;
  std::atomic<int> w1_tid{0};
  std::atomic<int> w1_acquired{0};
  std::atomic<int> w1_release_go{0};
  std::atomic<int> w2_tid{0};
  int w1_errno_after_lock = 0;
  int w1_errno_after_unlock = 0;
  int w2_errno_after_lock = 0;
  int w2_errno_after_unlock = 0;
};

static constexpr int kErrnoUncontendedLock = ENOENT;
static constexpr int kErrnoUncontendedHold = EAGAIN;
static constexpr int kErrnoMainUnlock = EPIPE;
static constexpr int kErrnoW1Acquire = ENOENT;
static constexpr int kErrnoW1Unlock = EACCES;
static constexpr int kErrnoW2 = ESRCH;

static void* lock_errno_worker1(void* arg) {
  auto* st = static_cast<LockErrnoState*>(arg);
  const int tid = static_cast<int>(gettid());
  errno = kErrnoW1Acquire;
  st->w1_tid.store(tid, std::memory_order_release);
  st->lock.lock();
  st->w1_errno_after_lock = errno;
  st->w1_acquired.store(1, std::memory_order_release);
  while (st->w1_release_go.load(std::memory_order_acquire) == 0) {
    futex_call(&st->w1_release_go, FUTEX_WAIT_PRIVATE, 0);
  }
  errno = kErrnoW1Unlock;
  st->lock.unlock();
  st->w1_errno_after_unlock = errno;
  return nullptr;
}

static void* lock_errno_worker2(void* arg) {
  auto* st = static_cast<LockErrnoState*>(arg);
  const int tid = static_cast<int>(gettid());
  errno = kErrnoW2;
  st->w2_tid.store(tid, std::memory_order_release);
  st->lock.lock();
  st->w2_errno_after_lock = errno;
  st->lock.unlock();
  st->w2_errno_after_unlock = errno;
  return nullptr;
}

static void test_kernel_lock_errno(int& failures) {
  bool ok = true;

  // Uncontended lock/unlock and Hold must not disturb errno.
  {
    idroid::Lock lock;
    errno = kErrnoUncontendedLock;
    lock.lock();
    if (errno != kErrnoUncontendedLock) ok = false;
    lock.unlock();
    if (errno != kErrnoUncontendedLock) ok = false;

    errno = kErrnoUncontendedHold;
    {
      idroid::Hold h(lock);
      if (errno != kErrnoUncontendedHold) ok = false;
    }
    if (errno != kErrnoUncontendedHold) ok = false;
  }

  // Install SIGUSR1 without SA_RESTART so FUTEX_WAIT_PRIVATE returns EINTR internally.
  g_lock_sigusr1_seen.store(0, std::memory_order_relaxed);
  struct sigaction sa {};
  struct sigaction old_sa {};
  sa.sa_handler = on_lock_sigusr1;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;
  sigset_t sigusr1_set;
  sigset_t old_mask;
  sigemptyset(&sigusr1_set);
  sigaddset(&sigusr1_set, SIGUSR1);
  const bool mask_changed = pthread_sigmask(SIG_UNBLOCK, &sigusr1_set, &old_mask) == 0;
  const bool sa_installed = sigaction(SIGUSR1, &sa, &old_sa) == 0;
  if (!mask_changed || !sa_installed) ok = false;

  LockErrnoState st;
  st.lock.lock();

  pthread_t th1{};
  pthread_t th2{};
  bool th1_started = false;
  bool th2_started = false;

  if (ok) {
    th1_started = pthread_create(&th1, nullptr, lock_errno_worker1, &st) == 0;
    if (!th1_started) ok = false;
  }

  if (th1_started) {
    const int tid1 = wait_atomic_nonzero(st.w1_tid, 2.0);
    if (tid1 == 0 || !wait_thread_sleeping(tid1, 2.0)) {
      ok = false;
    } else if (pthread_kill(th1, SIGUSR1) != 0) {
      ok = false;
    } else if (wait_atomic_nonzero(g_lock_sigusr1_seen, 2.0) == 0) {
      ok = false;
    } else if (!wait_thread_sleeping(tid1, 2.0)) {
      ok = false;
    } else if (st.w1_acquired.load(std::memory_order_acquire) != 0) {
      ok = false;
    }
  }

  // Release the lock while preserving main's sentinel errno across the contended wake.
  errno = kErrnoMainUnlock;
  st.lock.unlock();
  const int main_errno_after_unlock = errno;
  if (main_errno_after_unlock != kErrnoMainUnlock) ok = false;

  if (th1_started) {
    if (wait_atomic_nonzero(st.w1_acquired, 2.0) == 0) {
      ok = false;
    } else {
      // Queue a second contender before worker 1 unlocks so worker 1 also exercises
      // contended FUTEX_WAKE_PRIVATE while holding its sentinel errno.
      th2_started = pthread_create(&th2, nullptr, lock_errno_worker2, &st) == 0;
      if (!th2_started) {
        ok = false;
      } else {
        const int tid2 = wait_atomic_nonzero(st.w2_tid, 2.0);
        if (tid2 == 0 || !wait_thread_sleeping(tid2, 2.0)) ok = false;
      }
    }
    st.w1_release_go.store(1, std::memory_order_release);
    futex_call(&st.w1_release_go, FUTEX_WAKE_PRIVATE, 1);
    pthread_join(th1, nullptr);
  }
  if (th2_started) pthread_join(th2, nullptr);

  if (sa_installed) sigaction(SIGUSR1, &old_sa, nullptr);
  if (mask_changed) pthread_sigmask(SIG_SETMASK, &old_mask, nullptr);

  if (th1_started) {
    if (st.w1_errno_after_lock != kErrnoW1Acquire || st.w1_errno_after_unlock != kErrnoW1Unlock) {
      ok = false;
    }
  }
  if (th2_started) {
    if (st.w2_errno_after_lock != kErrnoW2 || st.w2_errno_after_unlock != kErrnoW2) {
      ok = false;
    }
  }

  // Verify the lock remains usable after contended/interrupted acquisition and release.
  {
    errno = kErrnoUncontendedLock;
    idroid::Hold h(st.lock);
    if (errno != kErrnoUncontendedLock) ok = false;
  }
  if (errno != kErrnoUncontendedLock) ok = false;

  printf("kernel lock errno: %s (sigusr1=%d, main=%d, w1=%d/%d, w2=%d/%d)\n", ok ? "ok" : "FAILED",
         g_lock_sigusr1_seen.load(std::memory_order_relaxed), main_errno_after_unlock,
         st.w1_errno_after_lock, st.w1_errno_after_unlock, st.w2_errno_after_lock,
         st.w2_errno_after_unlock);
  if (!ok) failures++;
}

int main() {
  shm::init();
  Shared* s = shm::make<Shared>();
  int failures = 0;

  // A bad counter rate stretches both the lock spin window and guest deadlines.
  timespec before, after;
  clock_gettime(CLOCK_MONOTONIC_RAW, &before);
  const auto start = commpage::absolute_time();
  usleep(100000);
  const auto elapsed = commpage::absolute_time() - start;
  clock_gettime(CLOCK_MONOTONIC_RAW, &after);
  const double wall = after.tv_sec - before.tv_sec + (after.tv_nsec - before.tv_nsec) / 1e9;
  const double guest = double(elapsed) / commpage::frequency();
  printf("clock: reported %llu Hz, selected %llu Hz, guest %.6f s, host %.6f s\n",
         (unsigned long long)commpage::reported_frequency(),
         (unsigned long long)commpage::host_frequency(), guest, wall);
  if (guest < wall * 0.98 || guest > wall * 1.02) failures++;

  // 1. Eight processes add to a counter under the lock.
  constexpr int kProcs = 8, kRounds = 200000;
  for (int p = 0; p < kProcs; ++p)
    if (fork() == 0) {
      for (int i = 0; i < kRounds; ++i) {
        shm::Hold h(s->lock);
        s->counter++;
      }
      _exit(0);
    }
  while (wait(nullptr) > 0) {}
  printf("exclusion: counter %llu of %d\n", (unsigned long long)s->counter, kProcs * kRounds);
  failures += s->counter != static_cast<uint64_t>(kProcs) * kRounds;

  // 2. The owner is killed holding the lock; three lockers wait for it.
  pid_t owner = fork();
  if (owner == 0) {
    s->lock.lock();
    s->held.store(1);
    pause();
    _exit(0);
  }
  while (!s->held.load()) usleep(1000);
  s->counter = 0;
  pid_t waiters[3];
  for (pid_t& w : waiters)
    if ((w = fork()) == 0) {
      {
        shm::Hold h(s->lock);
        s->counter++;
      }
      _exit(0);
    }
  usleep(300 * 1000);
  printf("while the owner lives: %llu lockers got in\n", (unsigned long long)s->counter);
  failures += s->counter != 0;
  double t = now();
  kill(owner, SIGKILL);  // not reaped yet: a zombie holds nothing either
  for (pid_t w : waiters) {
    int st;
    waitpid(w, &st, 0);
  }
  printf("after the owner is killed: %llu of 3 lockers got in, %.2f s\n", (unsigned long long)s->counter, now() - t);
  failures += s->counter != 3;
  waitpid(owner, nullptr, 0);

  // 3. fcntl's advisory locks: another guest process sees a lock's type, range and
  //    its owner's guest pid, not the host process id Linux reports.
  proc::init_first(1);  // this process is guest pid 1
  void* buf = mmap(reinterpret_cast<void*>(vm::kGuestLo), vm::kPage, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  g_lock_buf = static_cast<DFlock*>(buf);
  if (buf == MAP_FAILED || !vm::range_in_guest(reinterpret_cast<uint64_t>(buf), sizeof(DFlock))) {
    printf("no guest memory at %p: FAILED\n", buf);
    failures++;
  } else {
    char name[64] = "/tmp/locktestXXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) {  // a phone's shell has no /tmp
      snprintf(name, sizeof name, "/data/local/tmp/locktestXXXXXX");
      fd = mkstemp(name);
    }
    DFlock held{10, 20, 0, kWrite, SEEK_SET};
    if (fd < 0 || guest_lock(fd, kSetlk, held).err) {
      printf("F_SETLK: FAILED\n");
      failures++;
    } else {
      check_query("F_GETLK: a held lock's type, range and owner's guest pid", nullptr, fd,
                  kGetlk, DFlock{0, 0, 0, kRead, SEEK_SET}, {kWrite, 1, 10, 20}, failures);
      // Unlock: the OFD query below must find only its lock.
      DFlock unlocked{0, 0, 0, kUnlock, SEEK_SET};
      guest_lock(fd, kSetlk, unlocked);
      int ofd = open(name, O_RDWR);
      DFlock ofd_held{0, 0, 0, kWrite, SEEK_SET};
      if (guest_lock(ofd, kOfdSetlk, ofd_held).err) {
        printf("F_OFD_SETLK: FAILED\n");
        failures++;
      } else {
        check_query("F_OFD_GETLK: no process named for an OFD lock", name, ofd, kOfdGetlk,
                    DFlock{0, 0, 0, kRead, SEEK_SET}, {kWrite, -1, 0, 0}, failures);
        check_timeout(fd, kSetlkwTimeout, failures);
        check_timeout(fd, kOfdSetlkwTimeout, failures);
        guest_lock(ofd, kOfdSetlk, unlocked);
      }
      check_query("F_GETLK: no lock when nothing holds one", nullptr, fd, kGetlk,
                  DFlock{0, 0, 0, kRead, SEEK_SET}, {kUnlock, 0, 0, 0}, failures);
      void* bad_page = mmap(reinterpret_cast<void*>(vm::kGuestLo + vm::kPage), vm::kPage, PROT_NONE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      void* ro_page = mmap(reinterpret_cast<void*>(vm::kGuestLo + 2 * vm::kPage), vm::kPage,
                           PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
      bool efault_ok = bad_page != MAP_FAILED && ro_page != MAP_FAILED &&
                       vm::range_in_guest(reinterpret_cast<uint64_t>(bad_page), sizeof(DFlock)) &&
                       vm::range_in_guest(reinterpret_cast<uint64_t>(ro_page), sizeof(DFlock));
      if (efault_ok) {
        DFlock valid_q{0, 0, 0, kRead, SEEK_SET};
        memcpy(ro_page, &valid_q, sizeof valid_q);
        efault_ok = mprotect(ro_page, vm::kPage, PROT_READ) == 0 &&
                    trap::do_fcntl_lock(fd, kSetlk, reinterpret_cast<uint64_t>(bad_page)).err == darwin::EFAULT_ &&
                    trap::do_fcntl_lock(fd, kGetlk, reinterpret_cast<uint64_t>(bad_page)).err == darwin::EFAULT_ &&
                    trap::do_fcntl_lock(fd, kGetlk, reinterpret_cast<uint64_t>(ro_page)).err == darwin::EFAULT_;
      }
      if (bad_page != MAP_FAILED) munmap(bad_page, vm::kPage);
      if (ro_page != MAP_FAILED) munmap(ro_page, vm::kPage);
      printf("F_GETLK/F_SETLK EFAULT on bad/ro guest pages: %s\n", efault_ok ? "ok" : "FAILED");
      if (!efault_ok) failures++;
      close(ofd);
    }
    if (fd >= 0) {
      close(fd);
      unlink(name);
    }
  }

  // 4. Concurrent near-capacity refills must see spares published by sibling refills
  //    rather than falsely declaring arena exhaustion.
  bool refill_ok = true;
  for (int trial = 0; trial < 8; ++trial) {
    fflush(stdout);
    pid_t runner = fork();
    if (runner == 0) {
      shm::init();
      auto* go = static_cast<std::atomic<uint32_t>*>(
          mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
      if (go == MAP_FAILED) _exit(2);
      go->store(0, std::memory_order_relaxed);
      // Reserve all but 4096 bytes (4 x 1024-byte blocks) of the 8 GiB virtual arena.
      void* pad = shm::alloc((8ull << 30) - 8192 - 16);
      if (!pad) _exit(2);
      pid_t racers[4];
      for (int i = 0; i < 4; ++i) {
        if ((racers[i] = fork()) == 0) {
          while (!go->load(std::memory_order_acquire)) {}
          void* p = shm::alloc(512);  // 1024-byte class (batch=4)
          if (!p) _exit(1);
          static_cast<volatile uint8_t*>(p)[0] = 0x5a;
          _exit(0);
        }
      }
      go->store(1, std::memory_order_release);
      int ok_children = 0;
      for (pid_t r : racers) {
        int st = 0;
        waitpid(r, &st, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0) ok_children++;
      }
      munmap(go, 4096);
      _exit(ok_children == 4 ? 0 : 1);
    }
    int st = 0;
    waitpid(runner, &st, 0);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) refill_ok = false;
  }
  if (!refill_ok) failures++;
  printf("near-capacity concurrent refill: %s\n", refill_ok ? "ok" : "FAILED");

  // 5. And the lock works afterwards.
  s->lock.lock();
  s->lock.unlock();

  // Missing counters must never request a severe pressure scan. Healthy
  // samples remain independent of extension counts and swap usage.
  const proc::MemoryPressure prior{80, false};
  if (!prior.sample(0, 0).incomplete || !prior.sample(100, -1).incomplete ||
      !prior.sample(100, 101).incomplete || prior.sample(10000, 0).level != 0 ||
      prior.sample(10000, 599).level != 5 || prior.sample(10000, 600).level != 6 ||
      prior.sample(10000, 1199).level != 11 || prior.sample(10000, 1200).level != 12 ||
      prior.sample(10000, 2500).level != 25 || prior.sample(10000, 3499).level != 34 ||
      prior.sample(10000, 10000).level != 100) {
    printf("host memory samples: FAILED\n");
    failures++;
  }

  // 6. Core macOS and iOS daemons are protected from memory-pressure shedding.
  const char* must_protect[] = {
      "/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/WindowServer",
      "/usr/libexec/hidd",
      "/usr/libexec/opendirectoryd",
      "/usr/libexec/diskarbitrationd",
      "/System/Library/CoreServices/logind",
      "/System/Library/CoreServices/iconservicesd",
      "/System/Library/CoreServices/launchservicesd",
      "/System/Library/Frameworks/CoreServices.framework/Versions/A/Frameworks/CarbonCore.framework/Versions/A/Support/coreservicesd",
      "/usr/libexec/secinitd",
      "/System/Library/Frameworks/LocalAuthentication.framework/Support/coreauthd",
      "/usr/libexec/amfid",
      "/usr/libexec/pboard",
      "/usr/libexec/xpcproxy",
      "/usr/sbin/coreaudiod",
      "/usr/libexec/idroid-dns",
  };
  for (const char* p : must_protect) {
    if (!proc::is_protected_daemon(p)) {
      printf("protected_daemon(%s): FAILED (expected true)\n", p);
      failures++;
    }
  }
  const char* may_shed[] = {
      nullptr,
      "",
      "/usr/libexec/some_noncore_helper",
      "/System/Library/PrivateFrameworks/Foo.framework/XPCServices/bar",
  };
  for (const char* p : may_shed) {
    if (proc::is_protected_daemon(p)) {
      printf("protected_daemon(%s): FAILED (expected false)\n", p ? p : "null");
      failures++;
    }
  }
  // ZRAM-aware early-shed .appex eligibility (interactive extensions spared above 12%):
  if (!proc::is_early_shed_appex("/Applications/Weather.app/PlugIns/WeatherWidget.appex/WeatherWidget") ||
      !proc::is_early_shed_appex("/System/Library/ExtensionKit/Extensions/CollectionsPoster.appex/CollectionsPoster") ||
      !proc::is_early_shed_appex("/System/Library/PrivateFrameworks/Wallpaper.framework/PlugIns/WallpaperExtension.appex/WallpaperExtension") ||
      !proc::is_early_shed_appex("/Applications/Clock.app/PlugIns/ClockComplication.appex/ClockComplication")) {
    printf("is_early_shed_appex(widget/poster/wallpaper/complication): FAILED (expected true)\n");
    failures++;
  }
  if (proc::is_early_shed_appex(nullptr) ||
      proc::is_early_shed_appex("") ||
      proc::is_early_shed_appex("/System/Library/ExtensionKit/Extensions/Wallpaper.appex/Contents/MacOS/Wallpaper") ||
      proc::is_early_shed_appex("/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex/PhotosPosterProvider") ||
      proc::is_early_shed_appex("/Applications/iDroidAssistant.app/PlugIns/Share.appex/Share") ||
      proc::is_early_shed_appex("/Applications/iDroidAssistant.app/PlugIns/Folder.appex/Folder") ||
      proc::is_early_shed_appex("/System/Library/Frameworks/WebKit.framework/XPCServices/com.apple.WebKit.WebContent.appex/com.apple.WebKit.WebContent") ||
      proc::is_early_shed_appex("/Applications/MobileSafari.app/MobileSafari")) {
    printf("is_early_shed_appex(interactive/webkit/app): FAILED (expected false)\n");
    failures++;
  }
  // Early shedding stops at the live extension threshold. Under low memory
  // the full batch is available even when no extensions were counted.
  auto check_budget = [&](long total, long available, long swap, long free_swap, int live, int want) {
    const int got = proc::shed_budget(total, available, swap, free_swap, live);
    if (got != want) {
      printf("shed_budget(%ld, %ld, %ld, %ld, %d): FAILED (got %d, expected %d)\n",
             total, available, swap, free_swap, live, got, want);
      failures++;
    }
  };
  check_budget(0, 0, 0, 0, 100, 0);
  check_budget(16000000, 1600000, 0, 0, 0, 8);
  check_budget(16000000, 960000, 0, 0, 0, 8);  // exactly 6%
  check_budget(16000000, 959999, 0, 0, 0, 16);
  check_budget(7594836, 1139225, 0, 0, 0, 8);  // 15% on an 8 GB host is below the 1.2 GB floor
  check_budget(15447572, 2317135, 0, 0, 0, 0);
  check_budget(16000000, 3520000, 16000000, 12000001, 17, 0);  // one KiB below 25% swap used
  check_budget(16000000, 3520000, 16000000, 12000000, 17, 1);
  check_budget(15447572, 3423420, 16777212, 4600000, 16, 0);
  check_budget(16000000, 3520000, 16000000, 12000000, 20, 4);
  check_budget(16000000, 3520000, 16000000, 12000000, 33, 8);
  check_budget(16000000, 3520000, 0, 0, 32, 0);
  check_budget(16000000, 3520000, 0, 0, 33, 1);
  check_budget(16000000, 3520000, 0, 0, 48, 8);
  check_budget(16000000, 5600000, 16000000, 8000000, 48, 0);  // 35% available
  // Levels by host memory: unchanged where it is ample, floored in bytes on an 8 GB phone.
  {
    const proc::ShedLevels big = proc::shed_levels(15447572);  // a 16 GB phone
    const proc::ShedLevels mid = proc::shed_levels(11300000);  // a 12 GB phone
    if (big.ondemand_pct != 12 || big.interactive_pct != 12 || big.severe_pct != 6 ||
        mid.ondemand_pct != 12 || mid.interactive_pct != 12 || mid.severe_pct != 6) {
      printf("shed_levels(16 GB, 12 GB): FAILED (expected the original 12/12/6)\n");
      failures++;
    }
    const proc::ShedLevels small = proc::shed_levels(7594836);  // a Galaxy A56 (8 GB)
    if (small.ondemand_pct != 17 || small.interactive_pct != 12 || small.severe_pct != 9) {
      printf("shed_levels(8 GB): FAILED (got %ld/%ld/%ld, expected 17/12/9)\n", small.ondemand_pct,
             small.interactive_pct, small.severe_pct);
      failures++;
    }
    const proc::ShedLevels tiny = proc::shed_levels(3700000);  // a 4 GB phone
    if (tiny.ondemand_pct != 34 || tiny.severe_pct != 11) {
      printf("shed_levels(4 GB): FAILED (got %ld/%ld, expected 34/11: severe stays under 12)\n",
             tiny.ondemand_pct, tiny.severe_pct);
      failures++;
    }
    // 8 GB at 15% (1.1 GB available): idle widgets go whatever their number, but an
    // interactive extension in use (a Share sheet confirming an IPA, Files reading an
    // Android folder) and the WebKit helper of the page in use stay, as on a larger host.
    const char* widget = "/private/var/containers/Bundle/Application/X/Weather.app/PlugIns/WeatherWidget.appex/WeatherWidget";
    const char* share = "/private/var/containers/Bundle/Application/X/iDroid.app/PlugIns/Share.appex/Share";
    const char* folder = "/Applications/Files.app/PlugIns/Folder.appex/Folder";
    const char* webkit = "/System/Library/ExtensionKit/Extensions/com.apple.WebKit.WebContent.appex/com.apple.WebKit.WebContent";
    const char* daemon = "/usr/libexec/duetexpertd";
    const char* settings = "/System/Library/ExtensionKit/Extensions/Wallpaper.appex/Contents/MacOS/Wallpaper";
    const char* image = "/System/Library/ExtensionKit/Extensions/WallpaperImageExtension.appex/Contents/MacOS/WallpaperImageExtension";
    const char* aerial = "/System/Library/ExtensionKit/Extensions/WallpaperAerialsExtension.appex/Contents/MacOS/WallpaperAerialsExtension";
    const char* photosPoster = "/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex/PhotosPosterProvider";
    const char* app = "/Applications/MobileSafari.app/MobileSafari";
    struct {
      const char* path;
      long pct;
      int want;
    } cases[] = {
        {widget, 15, 0}, {share, 15, -1}, {folder, 15, -1}, {webkit, 15, -1}, {daemon, 15, -1},
        {settings, 33, -1}, {settings, 14, -1}, {settings, 11, 0},
        {image, 33, -1}, {aerial, 33, -1}, {image, 11, 0}, {aerial, 11, 0},
        {photosPoster, 33, -1}, {photosPoster, 14, -1}, {photosPoster, 11, 0},
        {share, 11, 0},  {folder, 11, 0}, {webkit, 11, -1}, {daemon, 11, -1},
        {webkit, 8, 1},  {daemon, 8, 1},  {app, 8, -1},     {widget, 8, 0},
    };
    for (const auto& c : cases) {
      int got = proc::shed_tier(c.path, c.pct, small);
      if (got != c.want) {
        printf("shed_tier(8 GB, %ld%%, %s): FAILED (got %d, expected %d)\n", c.pct, c.path, got, c.want);
        failures++;
      }
    }
    // A 16 GB host still keeps WebKit until 6%.
    if (proc::shed_tier(webkit, 8, big) != -1 || proc::shed_tier(webkit, 5, big) != 1) {
      printf("shed_tier(16 GB, WebKit at 8%% and 5%%): FAILED\n");
      failures++;
    }
    // P1: swap-pressure & background jetsam policy (protects core processes from OEM swapout).
    {
      constexpr int64_t kSec = 1000000000LL;
      // Healthy foreground: 12 GB RAM, 30% avail, 15% swap used -> no swap shedding.
      const auto calm = proc::swap_pressure_policy(11274928, 3400000, 12582908, 10900000, 0, false);
      if (calm.keep_suspended_apps != -1 || calm.keep_suspended_helpers != -1 ||
          calm.shed_idle_daemons || calm.swap_budget != 0 || calm.elevated_pressure) {
        printf("swap_pressure_policy(calm): FAILED\n");
        failures++;
      }
      // Pudding foreground high swap: 12 GB RAM (ram_gb=11), 19% avail, 60% swap used -> keep 8
      // most-recent user apps (>=180s), at most 1 helper .app, shed clean idle daemons, tighten
      // early_appex_limit to 8, and report elevated pressure.
      const auto fg_swap = proc::swap_pressure_policy(11274928, 2136556, 12582908, 5754272, 0, false, 235);
      if (fg_swap.keep_suspended_apps != 8 || fg_swap.keep_suspended_helpers != 1 ||
          fg_swap.min_suspended_ns != 180 * kSec || !fg_swap.shed_idle_daemons ||
          fg_swap.early_appex_limit != 8 || fg_swap.swap_budget != 4 ||
          !fg_swap.elevated_pressure) {
        printf("swap_pressure_policy(pudding fg high swap): FAILED\n");
        failures++;
      }
      // Clean boot with system-wide swap used by other Android apps (26% avail, only 105 procs):
      // do not shed idle daemons yet.
      const auto boot_fg = proc::swap_pressure_policy(11274928, 2900000, 12582908, 5754272, 0, false, 105);
      if (boot_fg.shed_idle_daemons || boot_fg.elevated_pressure) {
        printf("swap_pressure_policy(clean boot): FAILED\n");
        failures++;
      }
      // Backgrounded >=30s with moderate swap (30% used, 28% avail >= 18%, 12 GB RAM, 150 procs):
      // keep 6 suspended user apps (>=60s), 0 helpers, shed clean idle daemons, raise pressure.
      const auto bg = proc::swap_pressure_policy(11274928, 3156980, 12582908, 9200000, 35 * kSec, false, 150);
      if (bg.keep_suspended_apps != 6 || bg.keep_suspended_helpers != 0 ||
          bg.min_suspended_ns != 60 * kSec || !bg.shed_idle_daemons ||
          bg.early_appex_limit != 8 || bg.swap_budget != 4 || !bg.elevated_pressure) {
        printf("swap_pressure_policy(background 35s): FAILED\n");
        failures++;
      }
      // Backgrounded >=30s with tighter RAM (15% avail < 18%, 12 GB RAM): drop to 4 user apps.
      const auto bg_tight = proc::swap_pressure_policy(11274928, 1700000, 12582908, 9200000, 35 * kSec, false, 150);
      if (bg_tight.keep_suspended_apps != 4 || bg_tight.keep_suspended_helpers != 0 ||
          bg_tight.min_suspended_ns != 60 * kSec) {
        printf("swap_pressure_policy(background tight): FAILED\n");
        failures++;
      }
      // Low memory (< ondemand_pct = 12% on 12 GB): drop to 4 user apps (>=45s), 0 helpers.
      const auto low12 = proc::swap_pressure_policy(11274928, 1100000, 12582908, 9200000, 0, false, 120);
      if (low12.keep_suspended_apps != 4 || low12.keep_suspended_helpers != 0 ||
          low12.min_suspended_ns != 45 * kSec) {
        printf("swap_pressure_policy(low 12GB): FAILED\n");
        failures++;
      }
      // Severe memory (< severe_pct = 6% on 12 GB): emergency floor keeps 1 app (>=15s), 0 helpers.
      const auto sev12 = proc::swap_pressure_policy(11274928, 500000, 12582908, 9200000, 0, false, 120);
      if (sev12.keep_suspended_apps != 1 || sev12.keep_suspended_helpers != 0 ||
          sev12.min_suspended_ns != 15 * kSec) {
        printf("swap_pressure_policy(severe 12GB): FAILED\n");
        failures++;
      }
      // Scaling across RAM tiers: 6 GB (5.7M kB, ram_gb=5) vs 8 GB (7.8M kB, ram_gb=7) vs 16 GB (15.5M kB, ram_gb=15).
      const auto fg6 = proc::swap_pressure_policy(5700000, 1500000, 6000000, 3000000, 0, false, 120);
      const auto bg6 = proc::swap_pressure_policy(5700000, 1500000, 6000000, 4000000, 35 * kSec, false, 120);
      const auto fg8 = proc::swap_pressure_policy(7800000, 2000000, 8000000, 4000000, 0, false, 120);
      const auto bg8 = proc::swap_pressure_policy(7800000, 2000000, 8000000, 5500000, 35 * kSec, false, 120);
      const auto fg16 = proc::swap_pressure_policy(15500000, 4000000, 16000000, 8000000, 0, false, 120);
      const auto bg16 = proc::swap_pressure_policy(15500000, 4000000, 16000000, 11000000, 35 * kSec, false, 120);
      if (fg6.keep_suspended_apps != 4 || bg6.keep_suspended_apps != 3 ||
          fg8.keep_suspended_apps != 5 || bg8.keep_suspended_apps != 4 ||
          fg16.keep_suspended_apps != 11 || bg16.keep_suspended_apps != 8) {
        printf("swap_pressure_policy(ram scaling): FAILED (6G=%d/%d 8G=%d/%d 16G=%d/%d)\n",
               fg6.keep_suspended_apps, bg6.keep_suspended_apps,
               fg8.keep_suspended_apps, bg8.keep_suspended_apps,
               fg16.keep_suspended_apps, bg16.keep_suspended_apps);
        failures++;
      }
      if (!proc::is_protected_daemon("/usr/libexec/idroid-location") ||
          !proc::is_protected_daemon("/usr/libexec/idroid-cellular") ||
          !proc::is_protected_daemon("/usr/libexec/idroid-anisette") ||
          !proc::is_protected_daemon("/usr/libexec/idroid-nacd")) {
        printf("is_protected_daemon(idroid bridges): FAILED\n");
        failures++;
      }
      if (!proc::is_resume_warm_shell("/System/Library/CoreServices/SpringBoard.app/SpringBoard") ||
          !proc::is_resume_warm_shell("/System/Library/CoreServices/Carousel.app/Carousel") ||
          !proc::is_resume_warm_shell("/Applications/PineBoard.app/PineBoard") ||
          !proc::is_resume_warm_shell("/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/Resources/WindowServer") ||
          proc::is_resume_warm_shell("/usr/libexec/backboardd") ||
          proc::is_resume_warm_shell("/Applications/MobileSafari.app/MobileSafari") ||
          proc::is_resume_warm_shell(nullptr)) {
        printf("is_resume_warm_shell: FAILED\n");
        failures++;
      }
      // Shell resume-warm gate: ignore spurious/unchanged wakes, hidden panel, and self-owned
      // panel listener (e.g. WindowServer running hostlink::changed locally).
      if (proc::should_run_shell_resume_warm(5, 5, false, 100, 200) ||
          proc::should_run_shell_resume_warm(5, 6, true, 100, 200) ||
          proc::should_run_shell_resume_warm(5, 6, false, 200, 200) ||
          !proc::should_run_shell_resume_warm(5, 6, false, 100, 200)) {
        printf("should_run_shell_resume_warm: FAILED\n");
        failures++;
      }
      // is_early_shed_idle_daemon: requires established kTracked, not kLaunching, not dirty,
      // and past kIdleAfterNs so freshly spawned/exec'd daemons are never killed during launch.
      {
        using D = proc::DirtyState;
        const int64_t now = 200 * kSec;
        D untracked{};
        D launching{};
        launching.track(D::kTracked | D::kIdleExit | D::kLaunching, 10 * kSec);
        D recent{};
        recent.track(D::kTracked | D::kIdleExit, now - 5 * kSec);
        D dirty_d{};
        dirty_d.track(D::kTracked | D::kIdleExit, 10 * kSec);
        dirty_d.set(true, true, 10 * kSec);
        D idle_d{};
        idle_d.track(D::kTracked | D::kIdleExit | D::kLaunching, 10 * kSec);
        idle_d.clear(D::kLaunching);
        if (proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", untracked, now) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", launching, now) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", recent, now) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", dirty_d, now) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/idroid-location", idle_d, now) ||
            proc::is_early_shed_idle_daemon("/Applications/Photos.app/Photos", idle_d, now) ||
            !proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", idle_d, now)) {
          printf("is_early_shed_idle_daemon: FAILED\n");
          failures++;
        }
      }
      // Proactive kIdleExit policy, XNU MemoryStatus signals, and eligibility:
      {
        using D = proc::DirtyState;
        using M = proc::MemoryStatus;
        const int64_t now = 500 * kSec;
        // macOS disables proactive idle-exit (matching XNU MEMORYSTATUS_REAPER_ENABLED_DEFAULT=FALSE).
        const auto mac_iep = proc::idle_exit_policy(200 * kSec, 30 * kSec, 150, true);
        // Boot grace (< 90 s): never reaps.
        const auto boot_iep = proc::idle_exit_policy(60 * kSec, 30 * kSec, 150, false);
        // Lean process count (<= 65): never reaps.
        const auto lean_iep = proc::idle_exit_policy(120 * kSec, 30 * kSec, 65, false);
        // Foreground with > 80 procs: 120 s clean window, budget 2.
        const auto fg_iep = proc::idle_exit_policy(120 * kSec, 0, 120, false);
        // Background >= 15 s with > 65 procs: 30 s clean window, budget 3.
        const auto bg_iep = proc::idle_exit_policy(120 * kSec, 20 * kSec, 90, false);
        if (mac_iep.budget != 0 || boot_iep.budget != 0 || lean_iep.budget != 0 ||
            fg_iep.budget != 2 || fg_iep.min_idle_ns != 120 * kSec ||
            bg_iep.budget != 3 || bg_iep.min_idle_ns != 30 * kSec) {
          printf("idle_exit_policy: FAILED\n");
          failures++;
        }
        // MemoryStatus spawn, effective priority, assertion aging reset, and deferred elevated-inactive.
        D ready_ie{};
        ready_ie.track(D::kTracked | D::kIdleExit | D::kLaunching, now - 130 * kSec);
        ready_ie.clear(D::kLaunching);
        D empty_dirty{};
        M ms_default{};
        M ms_low{};
        ms_low.apply_spawn(M::kSpawnJetsamSet | M::kSpawnRelaunchLow, 40, 0, empty_dirty, 10 * kSec);
        const bool low_spawn_not_idle = !ms_low.in_idle_band();
        ms_low.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        M ms_med{};
        ms_med.apply_spawn(M::kSpawnJetsamSet | M::kSpawnRelaunchMed, 90, 0, empty_dirty, 10 * kSec);
        ms_med.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        M ms_high{};
        ms_high.apply_spawn(M::kSpawnJetsamSet | M::kSpawnRelaunchHigh, -1, 0, empty_dirty, 10 * kSec);
        ms_high.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        M ms_promoted{};
        ms_promoted.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        ms_promoted.set_priority(90, 0, /*is_assertion=*/false, ready_ie, now - 50 * kSec);
        M ms_assert{};
        ms_assert.set_managed(true);
        ms_assert.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        ms_assert.set_priority(100, 0x42, /*is_assertion=*/true, ready_ie, now - 100 * kSec);
        // Relinquishing a long-held assertion at now - 50 s restarts idle aging at now - 50 s.
        M ms_assert_relinquished = ms_assert;
        ms_assert_relinquished.set_priority(M::kPrioIdle, 0, /*is_assertion=*/true, ready_ie,
                                            now - 50 * kSec);
        // Deferred elevated-inactive (effective_now=false) on an already-idle daemon does not
        // exempt it until the next transition; effective_now=true exempts it immediately.
        M ms_elev_deferred{};
        ms_elev_deferred.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        ms_elev_deferred.set_elevated_inactive(true, /*effective_now=*/false, ready_ie, now - 50 * kSec);
        const bool deferred_elev_still_idle = ms_elev_deferred.in_idle_band();
        ms_elev_deferred.on_dirty_transition(ready_ie, now - 40 * kSec);  // transition applies band 40
        M ms_elev_now{};
        ms_elev_now.on_dirty_transition(ready_ie, ready_ie.clean_at_ns);
        ms_elev_now.set_elevated_inactive(true, /*effective_now=*/true, ready_ie, now - 50 * kSec);
        M ms_elev_dis_deferred = ms_elev_now;
        ms_elev_dis_deferred.set_elevated_inactive(false, /*effective_now=*/false, ready_ie,
                                                   now - 20 * kSec);
        M ms_elev_dis_now = ms_elev_now;
        ms_elev_dis_now.set_elevated_inactive(false, /*effective_now=*/true, ready_ie,
                                              now - 20 * kSec);
        M ms_driver{};
        ms_driver.apply_spawn(M::kSpawnJetsamSet, 30, 0x0700, empty_dirty, 10 * kSec);
        if (ms_default.effective_requested_priority() != M::kPrioDefault || !low_spawn_not_idle ||
            ms_low.effective_requested_priority() != 40 || !ms_low.in_idle_band() ||
            !ms_low.relaunch_reapable() || ms_med.relaunch_reapable() ||
            ms_high.relaunch_reapable() ||
            ms_high.effective_requested_priority() != M::kPrioDefault ||
            ms_promoted.in_idle_band() || ms_promoted.current_effective_priority() != 90 ||
            !ms_assert.has_assertion() || ms_assert.assertion_priority != 100 ||
            ms_assert_relinquished.has_assertion() || !ms_assert_relinquished.in_idle_band() ||
            ms_assert_relinquished.idle_since_ns != now - 50 * kSec ||
            !deferred_elev_still_idle || ms_elev_deferred.in_idle_band() ||
            !ms_elev_now.elevated_inactive() || ms_elev_now.in_idle_band() ||
            ms_elev_dis_deferred.in_idle_band() || !ms_elev_dis_now.in_idle_band() ||
            ms_elev_dis_now.idle_since_ns != now - 20 * kSec ||
            ms_driver.effective_requested_priority() != M::kPrioDriverApple) {
          printf("MemoryStatus: FAILED\n");
          failures++;
        }
        D no_idle_exit{};
        no_idle_exit.track(D::kTracked, 10 * kSec);  // tracked, but no kIdleExit opt-in
        D deferred{};
        deferred.track(D::kTracked | D::kIdleExit | D::kDefer, now - 150 * kSec);  // needs 2*120s=240s
        D deferred_old{};
        deferred_old.track(D::kTracked | D::kIdleExit | D::kDefer, now - 250 * kSec);
        D launching_ie{};
        launching_ie.track(D::kTracked | D::kIdleExit | D::kLaunching, 10 * kSec);
        if (proc::is_reapable_idle_exit("/usr/libexec/passd", no_idle_exit, ms_default, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/passd", deferred, ms_default, now, 120 * kSec) ||
            !proc::is_reapable_idle_exit("/usr/libexec/passd", deferred_old, ms_default, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/passd", launching_ie, ms_default, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/idroid-dns", ready_ie, ms_default, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_promoted, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_assert, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_elev_now, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_elev_dis_deferred, now,
                                        120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_med, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/usr/libexec/chronod", ready_ie, ms_high, now, 120 * kSec) ||
            // Released assertion only 50 s ago -> must wait full 120 s idle window from release.
            proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_assert_relinquished, now,
                                        120 * kSec) ||
            !proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_assert_relinquished,
                                         now + 80 * kSec, 120 * kSec) ||
            // Immediate elevated-inactive disable only 20 s ago -> must age from disable.
            proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_elev_dis_now, now,
                                        120 * kSec) ||
            !proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_elev_dis_now,
                                         now + 110 * kSec, 120 * kSec) ||
            !proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_low, now, 120 * kSec) ||
            proc::is_reapable_idle_exit("/Applications/Photos.app/Photos", ready_ie, ms_default, now,
                                        120 * kSec) ||
            proc::is_reapable_idle_exit("/Applications/iDroidAssistant.app/PlugIns/Share.appex/Share",
                                        ready_ie, ms_default, now, 120 * kSec) ||
            proc::is_reapable_idle_exit(
                "/System/Library/ExtensionKit/Extensions/CollectionsPoster.appex/CollectionsPoster",
                ready_ie, ms_default, now, 120 * kSec, /*allow_early_appex=*/false) ||
            !proc::is_reapable_idle_exit(
                "/System/Library/ExtensionKit/Extensions/CollectionsPoster.appex/CollectionsPoster",
                ready_ie, ms_default, now, 120 * kSec, /*allow_early_appex=*/true) ||
            !proc::is_reapable_idle_exit("/usr/libexec/passd", ready_ie, ms_default, now, 120 * kSec) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", ready_ie, now, ms_assert) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", ready_ie, now, ms_promoted) ||
            proc::is_early_shed_idle_daemon("/usr/libexec/duetexpertd", ready_ie, now, ms_elev_now)) {
          printf("is_reapable_idle_exit: FAILED\n");
          failures++;
        }
        // RunningBoard-managed suspended .appex extensions (no DirtyState::kIdleExit):
        M ms_appex_idle{};
        ms_appex_idle.set_managed(true);
        ms_appex_idle.set_priority(M::kPrioIdle, 0, /*is_assertion=*/true, empty_dirty,
                                   now - 130 * kSec);
        M ms_appex_recent = ms_appex_idle;
        ms_appex_recent.set_priority(100, 0, /*is_assertion=*/true, empty_dirty, now - 60 * kSec);
        ms_appex_recent.set_priority(M::kPrioIdle, 0, /*is_assertion=*/true, empty_dirty,
                                     now - 50 * kSec);
        M ms_appex_uninit{};
        ms_appex_uninit.set_managed(true);
        M ms_appex_high = ms_appex_idle;
        ms_appex_high.relaunch_flags = M::kRelaunchHigh;
        const char* kPoster =
            "/System/Library/ExtensionKit/Extensions/CollectionsPoster.appex/CollectionsPoster";
        const char* kPhotosPoster =
            "/System/Library/ExtensionKit/Extensions/PhotosPosterProvider.appex/PhotosPosterProvider";
        const char* kWebContent =
            "/System/Library/Frameworks/WebKit.framework/XPCServices/"
            "com.apple.WebKit.WebContent.xpc/com.apple.WebKit.WebContent";
        const int64_t held_old = now - 140 * kSec;
        const int64_t held_recent = now - 40 * kSec;
        if (proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_idle, false,
                                                 held_old, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_idle, true,
                                                 held_recent, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_default, true, held_old,
                                                 now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_uninit, true,
                                                 held_old, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_assert, true, held_old,
                                                 now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_recent, true,
                                                 held_old, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_high, true,
                                                 held_old, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex("/Applications/Photos.app/Photos", empty_dirty,
                                                 ms_appex_idle, true, held_old, now, 120 * kSec) ||
            proc::is_reapable_idle_managed_appex(kWebContent, empty_dirty, ms_appex_idle, true,
                                                 held_old, now, 120 * kSec) ||
            !proc::is_reapable_idle_managed_appex(kPoster, empty_dirty, ms_appex_idle, true,
                                                  held_old, now, 120 * kSec) ||
            !proc::is_reapable_idle_managed_appex(kPhotosPoster, empty_dirty, ms_appex_idle, true,
                                                  held_old, now, 120 * kSec)) {
          printf("is_reapable_idle_managed_appex: FAILED\n");
          failures++;
        }
        // IdleExitHistory: fast respawn pins the daemon out of proactive reaping permanently;
        // a pre-existing sibling (clean_at <= last_reap) and a daemon only started again much
        // later (> 5 min) stay reapable.
        proc::IdleExitHistory ih;
        const int64_t t1 = 1000 * kSec;
        if (!ih.may_reap("/usr/libexec/passd", t1 - 70 * kSec)) {
          printf("IdleExitHistory(initial): FAILED\n");
          failures++;
        }
        ih.reaped("/usr/libexec/passd", t1);
        // Fast respawn (went clean 12 s after reap) -> pinned!
        if (ih.may_reap("/usr/libexec/passd", t1 + 12 * kSec) ||
            ih.may_reap("/usr/libexec/passd", t1 + 900 * kSec)) {
          printf("IdleExitHistory(fast respawn pin): FAILED\n");
          failures++;
        }
        // Pre-existing sibling of a multi-instance XPC service (clean before reap) -> not pinned.
        if (!ih.may_reap("/usr/libexec/AudioConverterService", t1 - 80 * kSec)) {
          printf("IdleExitHistory(sibling initial): FAILED\n");
          failures++;
        }
        ih.reaped("/usr/libexec/AudioConverterService", t1);
        if (!ih.may_reap("/usr/libexec/AudioConverterService", t1 - 75 * kSec)) {
          printf("IdleExitHistory(pre-existing sibling): FAILED\n");
          failures++;
        }
        // One-shot daemon that stays dead and is only started again 10 min later -> reapable again.
        if (!ih.may_reap("/usr/libexec/assetsd", t1 - 70 * kSec)) {
          printf("IdleExitHistory(one-shot initial): FAILED\n");
          failures++;
        }
        ih.reaped("/usr/libexec/assetsd", t1);
        if (!ih.may_reap("/usr/libexec/assetsd", t1 + 600 * kSec)) {
          printf("IdleExitHistory(one-shot later reap): FAILED\n");
          failures++;
        }
      }
      // macOS never sheds suspended apps or helpers.
      const auto mac_p = proc::swap_pressure_policy(11274928, 2136556, 12582908, 5754272, 60 * kSec, true);
      if (mac_p.keep_suspended_apps != -1 || mac_p.keep_suspended_helpers != -1) {
        printf("swap_pressure_policy(mac): FAILED\n");
        failures++;
      }
      // is_sheddable_suspended_app: only pid_suspend'd user-facing .app past min_suspended_ns,
      // never active apps, never extensions, never /System/Library/*, never UI hosts, and never
      // non-user helper .apps (which go to is_sheddable_suspended_helper_app instead).
      const int64_t t0 = 1000 * kSec;
      const char* news = "/Applications/News.app/News";
      const char* prefs = "/Applications/Preferences.app/Preferences";
      const char* sileo = "/private/var/containers/Bundle/Application/UUID/Sileo.app/Sileo";
      const char* container_service = "/private/var/containers/Bundle/Application/UUID/CloudViewService.app/CloudViewService";
      const char* widget_renderer = "/Applications/WidgetRenderer_Default.app/WidgetRenderer_Default";
      const char* sticker_picker = "/Applications/StickerPickerService.app/StickerPickerService";
      const char* safari_vs = "/Applications/SafariViewService.app/SafariViewService";
      const char* pay_angel = "/Applications/ServicesPaymentAngel.app/ServicesPaymentAngel";
      const char* ids_app = "/System/Library/PrivateFrameworks/IDS.framework/identityservicesd.app/identityservicesd";
      if (!proc::is_sheddable_suspended_app(news, true, t0 - 65 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_app(prefs, true, t0 - 65 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_app(sileo, true, t0 - 60 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_app(container_service, true, t0 - 60 * kSec, t0, 60 * kSec)) {
        printf("is_sheddable_suspended_app(eligible): FAILED\n");
        failures++;
      }
      if (proc::is_sheddable_suspended_app(news, false, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(news, true, t0 - 59 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(news, true, 0, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app("/System/Library/CoreServices/SpringBoard.app/SpringBoard", true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(ids_app, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app("/Applications/PosterBoard.app/PosterBoard", true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app("/Applications/InputUI.app/InputUI", true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app("/Applications/Spotlight.app/Spotlight", true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(widget_renderer, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(sticker_picker, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(safari_vs, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(pay_angel, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(widget, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_app(daemon, true, t0 - 120 * kSec, t0, 60 * kSec)) {
        printf("is_sheddable_suspended_app(protected/ineligible): FAILED\n");
        failures++;
      }
      // Helper .apps match is_sheddable_suspended_helper_app exclusively.
      if (!proc::is_sheddable_suspended_helper_app(widget_renderer, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_helper_app(sticker_picker, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_helper_app(safari_vs, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          !proc::is_sheddable_suspended_helper_app(pay_angel, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(widget_renderer, false, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(widget_renderer, true, t0 - 59 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(prefs, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(sileo, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(container_service, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app(ids_app, true, t0 - 120 * kSec, t0, 60 * kSec) ||
          proc::is_sheddable_suspended_helper_app("/Applications/PosterBoard.app/PosterBoard", true, t0 - 120 * kSec, t0, 60 * kSec)) {
        printf("is_sheddable_suspended_helper_app: FAILED\n");
        failures++;
      }
    }
    // A daemon at work stays below the severe level, and goes last once memory is critical;
    // nothing else is spared for being busy.
    const char* akd = "/System/Library/PrivateFrameworks/AuthKit.framework/akd";
    struct {
      const char* path;
      long pct;
      const proc::ShedLevels& levels;
      int want;
    } busy_cases[] = {
        {akd, 8, small, -1}, {akd, 4, small, -1}, {akd, 3, small, 2},
        {akd, 5, big, -1},   {akd, 3, big, -1},   {akd, 2, big, 2},
        {akd, 5, tiny, -1},  {akd, 4, tiny, 2},   {daemon, 4, small, -1},
        {webkit, 8, small, 1}, {widget, 8, small, 0}, {share, 11, small, 0}, {app, 1, small, -1},
        {"/usr/libexec/securityd", 1, small, -1},
    };
    for (const auto& c : busy_cases) {
      int got = proc::shed_tier(c.path, c.pct, c.levels, true);
      if (got != c.want) {
        printf("shed_tier(busy, %ld%%, %s): FAILED (got %d, expected %d)\n", c.pct, c.path, got, c.want);
        failures++;
      }
    }
  }

  // DirtyState: what libxpc says of a daemon's transactions, with XNU's answers.
  {
    using S = proc::DirtyState;
    constexpr int64_t kSec = 1000000000LL;
    constexpr int kInval = darwin::EINVAL_, kAlready = darwin::EALREADY_;
    auto check = [&](const char* what, int64_t got, int64_t want) {
      if (got == want) return;
      printf("DirtyState(%s): FAILED (got %lld, expected %lld)\n", what, static_cast<long long>(got),
             static_cast<long long>(want));
      failures++;
    };
    S s{};
    check("untracked is never busy", s.busy(0), 0);
    check("untracked set", s.set(true, true, 0), kInval);
    check("untracked clear", s.clear(S::kDefer), kInval);
    check("untracked get", s.get(), 0);
    check("idle exit without track", s.track(S::kIdleExit, 0), kInval);
    check("launching without track", s.track(S::kLaunching, 0), kInval);
    check("defer without idle exit", s.track(S::kTracked | S::kDefer, 0), kInval);
    check("both defers", s.track(S::kTracked | S::kIdleExit | S::kDefer | S::kDeferAlways, 0), kInval);
    check("a refused track keeps nothing", s.flags, 0);
    // What libxpc asks for in a daemon (EnablePressuredExit), then a request.
    check("track", s.track(S::kTracked | S::kIdleExit | S::kDefer, 100 * kSec), 0);
    check("get, tracked", s.get(), S::kTracked | S::kIdleExit);
    check("just launched", s.busy(109 * kSec), 1);
    check("idle since its launch", s.busy(110 * kSec), 0);
    check("clean already", s.set(true, false, 110 * kSec), kAlready);
    check("dirty", s.set(true, true, 200 * kSec), 0);
    check("dirty already", s.set(true, true, 201 * kSec), kAlready);
    check("get, dirty", s.get(), S::kTracked | S::kIdleExit | S::kIsDirty);
    check("busy however long", s.busy(100000 * kSec), 1);
    check("clean", s.set(true, false, 300 * kSec), 0);
    check("busy between requests", s.busy(309 * kSec), 1);
    check("idle", s.busy(310 * kSec), 0);
    // A later track adds to the first and does not start the wait again.
    check("track again", s.track(S::kTracked | S::kIdleExit | S::kLaunching, 400 * kSec), 0);
    check("still idle", s.busy(400 * kSec), 0);
    check("get, launching", s.get(), S::kTracked | S::kIdleExit | S::kIsLaunching);
    check("clear nothing", s.clear(0), kInval);
    check("clear track", s.clear(S::kTracked), kInval);
    check("clear launching", s.clear(S::kLaunching), 0);
    check("get, launched", s.get(), S::kTracked | S::kIdleExit);
    // Another process's mark is apart from its own: busy with either, told of only its own.
    check("dirty for another", s.set(false, true, 500 * kSec), 0);
    check("get, dirty for another", s.get(), S::kTracked | S::kIdleExit);
    check("own mark too", s.set(true, true, 501 * kSec), 0);
    check("own mark gone", s.set(true, false, 502 * kSec), 0);
    check("busy for another", s.busy(600 * kSec), 1);
    check("clean for another", s.set(false, false, 600 * kSec), 0);
    check("idle again", s.busy(610 * kSec), 0);
  }

  // ShedHistory: per-path exponential backoff (20 s -> 640 s), reset after another full
  // wait spared, 20 s override under severe pressure, path independence, and 512-slot
  // oldest-entry eviction.
  {
    constexpr int64_t kSec = 1000000000LL;
    proc::ShedHistory hist;
    int shed_failures = 0;

    auto check_boundary = [&](const char* label, const char* path, int64_t since, int64_t wait,
                              bool severe) {
      if (hist.may_shed(path, since, severe) && wait > 0) {
        printf("ShedHistory(%s): FAILED (may_shed at t0)\n", label);
        shed_failures++;
      }
      if (hist.may_shed(path, since + wait - 1, severe)) {
        printf("ShedHistory(%s): FAILED (allowed 1 ns before %lld s)\n", label,
               static_cast<long long>(wait / kSec));
        shed_failures++;
      }
      if (!hist.may_shed(path, since + wait, severe)) {
        printf("ShedHistory(%s): FAILED (blocked at exact %lld s)\n", label,
               static_cast<long long>(wait / kSec));
        shed_failures++;
      }
    };

    // 6a. Doubling sequence (20, 40, 80, 160, 320, 640 s) and cap at 640 s, starting at t = 0.
    const char* wallpaper =
        "/System/Library/ExtensionKit/Extensions/Wallpaper.appex/Wallpaper";
    if (!hist.may_shed(wallpaper, 0, false) || !hist.may_shed(wallpaper, 0, true)) {
      printf("ShedHistory(initial): FAILED (fresh path blocked)\n");
      shed_failures++;
    }
    const int64_t ladder_s[] = {20, 40, 80, 160, 320, 640, 640, 640};
    int64_t t = 0;
    for (int step = 0; step < 8; ++step) {
      const int64_t wait = ladder_s[step] * kSec;
      hist.shed(wallpaper, t);
      char lbl[32];
      snprintf(lbl, sizeof lbl, "ladder_%d_%llds", step, static_cast<long long>(ladder_s[step]));
      check_boundary(lbl, wallpaper, t, wait, false);
      // Verify severe sees 20 s at every step of the ladder.
      check_boundary("ladder_severe", wallpaper, t, 20 * kSec, true);
      t += wait;
    }

    // 6b. Boundary between doubling and reset at 2 * wait_ns on the exact nanosecond.
    hist = proc::ShedHistory{};
    const char* poster =
        "/System/Library/ExtensionKit/Extensions/Poster.appex/Poster";
    t = 100 * kSec;
    hist.shed(poster, t);  // wait = 20 s
    // Spared 2*20 s - 1 ns -> still doubles to 40 s.
    t += 2 * 20 * kSec - 1;
    hist.shed(poster, t);
    check_boundary("doubling_before_2w_40s", poster, t, 40 * kSec, false);
    // Spared 2*40 s - 1 ns -> still doubles to 80 s.
    t += 2 * 40 * kSec - 1;
    hist.shed(poster, t);
    check_boundary("doubling_before_2w_80s", poster, t, 80 * kSec, false);
    // Spared exact 2*80 s -> resets to 20 s.
    t += 2 * 80 * kSec;
    hist.shed(poster, t);
    check_boundary("reset_at_exact_2w", poster, t, 20 * kSec, false);
    // Re-shedding right after reset doubles again (20 -> 40 s).
    t += 20 * kSec;
    hist.shed(poster, t);
    check_boundary("redouble_after_reset", poster, t, 40 * kSec, false);
    // At 20 s base wait, shed at +25 s (5 s after expiry) still doubles to 40 s.
    hist = proc::ShedHistory{};
    t = 400 * kSec;
    hist.shed(poster, t);
    t += 25 * kSec;
    hist.shed(poster, t);
    check_boundary("doubling_mid_window_40s", poster, t, 40 * kSec, false);
    // At 20 s base wait, spared exact 2*20 s stays at 20 s (does not double).
    hist = proc::ShedHistory{};
    t = 500 * kSec;
    hist.shed(poster, t);
    t += 2 * 20 * kSec;
    hist.shed(poster, t);
    check_boundary("base_reset_at_2w", poster, t, 20 * kSec, false);
    // At 640 s cap: 2*640 s - 1 ns stays 640 s; exact 2*640 s resets to 20 s.
    hist = proc::ShedHistory{};
    t = 1000 * kSec;
    for (int i = 0; i < 6; ++i) {
      hist.shed(poster, t);
      t += ladder_s[i] * kSec;
    }
    hist.shed(poster, t);  // wait = 640 s
    t += 2 * 640 * kSec - 1;
    hist.shed(poster, t);
    check_boundary("cap_before_2w_640s", poster, t, 640 * kSec, false);
    t += 2 * 640 * kSec;
    hist.shed(poster, t);
    check_boundary("cap_reset_at_exact_2w", poster, t, 20 * kSec, false);

    // 6c. Switching between normal and severe pressure.
    hist = proc::ShedHistory{};
    t = 2000 * kSec;
    for (int i = 0; i < 5; ++i) {
      hist.shed(wallpaper, t);
      t += ladder_s[i] * kSec;
    }
    hist.shed(wallpaper, t);  // escalated to 640 s
    // Querying severe overrides to 20 s without erasing the 640 s normal history.
    check_boundary("normal_to_severe_query", wallpaper, t, 20 * kSec, true);
    if (hist.may_shed(wallpaper, t + 20 * kSec, false)) {
      printf("ShedHistory(severe_to_normal_query): FAILED (normal wait lost)\n");
      shed_failures++;
    }
    check_boundary("severe_to_normal_preserved", wallpaper, t, 640 * kSec, false);
    // Shedding during severe restarts the 20 s severe wait and preserves the 640 s cap.
    const int64_t t_sev = t + 20 * kSec;
    hist.shed(wallpaper, t_sev);
    check_boundary("shed_during_severe_20s", wallpaper, t_sev, 20 * kSec, true);
    check_boundary("after_severe_shed_normal_640s", wallpaper, t_sev, 640 * kSec, false);
    // Repeated sheds under sustained severe still allow re-shedding every 20 s and must
    // not escalate the normal wait up to 640 s (at most one step to 40 s, then steady).
    hist = proc::ShedHistory{};
    t = 3000 * kSec;
    int64_t t_last_sev = t;
    for (int i = 0; i < 12; ++i) {
      if (!hist.may_shed(poster, t, true)) {
        printf("ShedHistory(sustained_severe_%d): FAILED (blocked at 20 s)\n", i);
        shed_failures++;
      }
      hist.shed(poster, t);
      check_boundary("sustained_severe", poster, t, 20 * kSec, true);
      t_last_sev = t;
      t += 20 * kSec;
    }
    check_boundary("sustained_severe_back_to_normal_40s", poster, t_last_sev, 40 * kSec, false);

    // Shedding before 1x normal wait expires (possible under severe) keeps the wait level
    // unchanged and restarts the timer; doubling only happens in [1x wait, 2x wait).
    hist = proc::ShedHistory{};
    t = 3500 * kSec;
    hist.shed(poster, t);          // 20 s
    t += 20 * kSec;
    hist.shed(poster, t);          // 40 s
    t += 40 * kSec - 1;            // 1 ns before 1x wait (40 s): keeps 40 s
    hist.shed(poster, t);
    check_boundary("early_shed_at_40s_minus_1ns", poster, t, 40 * kSec, false);
    t += 40 * kSec;                // exact 1x wait (40 s): doubles to 80 s
    hist.shed(poster, t);
    check_boundary("ontime_shed_at_40s_doubles_80s", poster, t, 80 * kSec, false);
    t += 20 * kSec;                // severe kill 60 s before 80 s expires: keeps 80 s
    hist.shed(poster, t);
    check_boundary("early_severe_keeps_80s", poster, t, 80 * kSec, false);
    t += 80 * kSec - 1;            // 1 ns before 1x wait (80 s): still keeps 80 s
    hist.shed(poster, t);
    check_boundary("early_shed_at_80s_minus_1ns", poster, t, 80 * kSec, false);
    t += 80 * kSec;                // exact 1x wait (80 s): doubles to 160 s
    hist.shed(poster, t);
    check_boundary("ontime_shed_at_80s_doubles_160s", poster, t, 160 * kSec, false);

    // 6d. Path independence (shared prefix, empty string vs "/").
    hist = proc::ShedHistory{};
    const char* p_a = "/Applications/Weather.app/PlugIns/WidgetA.appex/WidgetA";
    const char* p_b = "/Applications/Weather.app/PlugIns/WidgetB.appex/WidgetB";
    t = 4000 * kSec;
    for (int i = 0; i < 6; ++i) {
      hist.shed(p_a, t);
      t += ladder_s[i] * kSec;
    }
    if (!hist.may_shed(p_b, t, false)) {
      printf("ShedHistory(independent_fresh): FAILED\n");
      shed_failures++;
    }
    hist.shed(p_b, t);
    check_boundary("independent_b_20s", p_b, t, 20 * kSec, false);
    // Re-shedding p_b at +20 s must not disturb p_a's 640 s wait.
    hist.shed(p_a, t);
    hist.shed(p_b, t + 20 * kSec);
    if (hist.may_shed(p_a, t + 640 * kSec - 1, false) ||
        !hist.may_shed(p_a, t + 640 * kSec, false)) {
      printf("ShedHistory(independent_a_640s): FAILED\n");
      shed_failures++;
    }
    hist.shed("", t);
    if (hist.may_shed("", t + 20 * kSec - 1, false) || !hist.may_shed("", t + 20 * kSec, false) ||
        !hist.may_shed("/", t, false)) {
      printf("ShedHistory(empty_vs_slash): FAILED\n");
      shed_failures++;
    }

    // 6e. Capacity 512 and overflow eviction of the oldest entry.
    char paths[513][48];
    for (int i = 0; i < 513; ++i) snprintf(paths[i], sizeof paths[i], "/tmp/shed/appex_%d", i);
    hist = proc::ShedHistory{};
    t = 5000 * kSec;
    for (int i = 0; i < 512; ++i) hist.shed(paths[i], t + i * 1000LL);
    for (int i = 0; i < 512; ++i) {
      if (hist.may_shed(paths[i], t + 512000LL, false)) {
        printf("ShedHistory(capacity_512_%d): FAILED (evicted early)\n", i);
        shed_failures++;
        break;
      }
    }
    // 513th entry evicts paths[0] (oldest) while keeping paths[1..512].
    hist.shed(paths[512], t + 512000LL);
    if (!hist.may_shed(paths[0], t + 512000LL, false)) {
      printf("ShedHistory(overflow_evict_oldest): FAILED (paths[0] still blocked)\n");
      shed_failures++;
    }
    for (int i = 1; i <= 512; ++i) {
      if (hist.may_shed(paths[i], t + 512000LL, false)) {
        printf("ShedHistory(overflow_keep_%d): FAILED (wrong entry evicted)\n", i);
        shed_failures++;
        break;
      }
    }

    // Re-shedding an existing entry refreshes its age so the next-oldest is evicted, and
    // keeps its doubled wait; evicting an escalated entry resets its history to 20 s.
    hist = proc::ShedHistory{};
    const int64_t t_base = 6000 * kSec;
    hist.shed(paths[0], t_base);  // wait = 20 s
    const int64_t t_fill = t_base + 20 * kSec;
    for (int i = 1; i < 512; ++i) hist.shed(paths[i], t_fill + i);
    // Refresh paths[0] before paths[512] arrives: paths[0] gets at_ns = t_fill + 1000, wait 40 s.
    // Updating an existing entry on a full table must not evict paths[1..511].
    // Now paths[1] (at_ns = t_fill + 1) is the oldest entry and still within its 20 s wait.
    hist.shed(paths[0], t_fill + 1000);
    if (hist.may_shed(paths[1], t_fill + 1000, false)) {
      printf("ShedHistory(refresh_no_evict): FAILED (paths[1] evicted on update)\n");
      shed_failures++;
    }
    hist.shed(paths[512], t_fill + 2000);
    if (!hist.may_shed(paths[1], t_fill + 2000, false)) {
      printf("ShedHistory(refresh_evict_next): FAILED (paths[1] not evicted)\n");
      shed_failures++;
    }
    if (hist.may_shed(paths[0], t_fill + 1000 + 40 * kSec - 1, false) ||
        !hist.may_shed(paths[0], t_fill + 1000 + 40 * kSec, false)) {
      printf("ShedHistory(refresh_keep_40s): FAILED\n");
      shed_failures++;
    }
    for (int i = 2; i <= 512; ++i) {
      if (hist.may_shed(paths[i], t_fill + 2000, false)) {
        printf("ShedHistory(refresh_keep_%d): FAILED\n", i);
        shed_failures++;
        break;
      }
    }
    // Re-inserting evicted paths[1] starts fresh at 20 s; evicting escalated paths[0] resets it.
    hist.shed(paths[1], t_fill + 3000);
    if (!hist.may_shed(paths[2], t_fill + 3000, false)) {
      printf("ShedHistory(evict_chain): FAILED (paths[2] not evicted)\n");
      shed_failures++;
    }
    // Oldest entry in the middle of the table (non-monotonic timestamps) is evicted on overflow.
    hist = proc::ShedHistory{};
    t = 7000 * kSec;
    for (int i = 0; i < 512; ++i) {
      const int64_t ts = (i == 256) ? (t - 1) : (t + i);
      hist.shed(paths[i], ts);
    }
    hist.shed(paths[512], t + 1000);
    if (!hist.may_shed(paths[256], t + 1000, false) || hist.may_shed(paths[0], t + 1000, false)) {
      printf("ShedHistory(oldest_in_middle): FAILED\n");
      shed_failures++;
    }
    // Escalated path evicted by 512 newer entries restarts at 20 s.
    hist = proc::ShedHistory{};
    t = 8000 * kSec;
    hist.shed(paths[0], t);
    hist.shed(paths[0], t + 20 * kSec);  // escalated to 40 s
    for (int i = 1; i <= 512; ++i) hist.shed(paths[i], t + 20 * kSec + i);
    if (!hist.may_shed(paths[0], t + 20 * kSec + 1000, false)) {
      printf("ShedHistory(evicted_escalated_query): FAILED\n");
      shed_failures++;
    }
    hist.shed(paths[0], t + 20 * kSec + 1000);
    check_boundary("evicted_restarts_at_20s", paths[0], t + 20 * kSec + 1000, 20 * kSec, false);

    printf("ShedHistory: %s\n", shed_failures ? "FAILED" : "ok");
    failures += shed_failures;
  }

  // 7. shm::quiesce_others() drains active sibling shm::Lock holders (including nested
  //    locks and arena allocations) before _exit(), without stalling on a sibling blocked
  //    on a lock held by another process, and shm::reset_after_fork() clears it in a child.
  struct QuiesceShared {
    shm::Lock outer;
    shm::Lock inner;
    shm::Lock blocked;
    uint64_t a;
    uint64_t b;
    std::atomic<uint32_t> ready;
    std::atomic<uint32_t> waiter_started;
    std::atomic<uint32_t> wake_word;
  };
  QuiesceShared* qs = shm::make<QuiesceShared>();
  const int recoveries_before = g_recoveries.load(std::memory_order_relaxed);
  constexpr int kExitRounds = 40;
  int quiesce_ok = 0;
  bool torn_state = false;
  double qt0 = now();
  for (int round = 0; round < kExitRounds; ++round) {
    qs->ready.store(0, std::memory_order_relaxed);
    qs->waiter_started.store(0, std::memory_order_relaxed);
    const uint64_t prev_a = qs->a;
    qs->blocked.lock();
    fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
      shm::reset_after_fork();
      auto hammer = [](void* arg) -> void* {
        auto* st = static_cast<QuiesceShared*>(arg);
        bool signaled = false;
        while (true) {
          shm::Hold h1(st->outer);
          st->a++;
          {
            shm::Hold h2(st->inner);
            void* tmp = shm::alloc(64);
            shm::free(tmp);
            for (int k = 0; k < 256; ++k) asm volatile("yield");
          }
          st->b++;
          if (!signaled) {
            signaled = true;
            st->ready.fetch_add(1, std::memory_order_release);
          }
        }
        return nullptr;
      };
      auto waiter = [](void* arg) -> void* {
        auto* st = static_cast<QuiesceShared*>(arg);
        st->waiter_started.store(1, std::memory_order_release);
        shm::Hold hb(st->blocked);
        return nullptr;
      };
      pthread_t threads[4];
      for (int i = 0; i < 3; ++i) {
        if (pthread_create(&threads[i], nullptr, hammer, qs) != 0) _exit(2);
      }
      if (pthread_create(&threads[3], nullptr, waiter, qs) != 0) _exit(2);
      while (qs->ready.load(std::memory_order_acquire) < 3 ||
             qs->waiter_started.load(std::memory_order_acquire) == 0) {
        usleep(100);
      }
      usleep(500);
      shm::quiesce_others();
      _exit(0);
    }
    int st = 0;
    waitpid(child, &st, 0);
    qs->blocked.unlock();
    {
      shm::Hold h1(qs->outer);
      shm::Hold h2(qs->inner);
      void* p = shm::alloc(64);
      shm::free(p);
      if (qs->a != qs->b) torn_state = true;
      if (WIFEXITED(st) && WEXITSTATUS(st) == 0 && qs->a == qs->b && qs->a > prev_a) {
        quiesce_ok++;
      }
    }
  }
  const int quiesce_recoveries = g_recoveries.load(std::memory_order_relaxed) - recoveries_before;
  printf("quiesce_others: %d/%d rounds ok, %llu ops, torn=%d, recoveries=%d, %.2f s\n",
         quiesce_ok, kExitRounds, (unsigned long long)qs->a, torn_state ? 1 : 0,
         quiesce_recoveries, now() - qt0);
  if (quiesce_ok != kExitRounds || torn_state || quiesce_recoveries != 0) failures++;

  // Verify shm::QuiesceGuard lets deferred post-unlock wakeups reach a surviving process
  // before the sibling parks and the exiting process terminates.
  qs->ready.store(0, std::memory_order_relaxed);
  qs->wake_word.store(0, std::memory_order_relaxed);
  fflush(stdout);
  pid_t recv_proc = fork();
  if (recv_proc == 0) {
    while (qs->wake_word.load(std::memory_order_acquire) == 0) {
      if (!shm::wait(&qs->wake_word, 0, 2000000000LL)) _exit(1);
    }
    _exit(qs->wake_word.load(std::memory_order_acquire) == 1 ? 0 : 1);
  }
  pid_t send_proc = fork();
  if (send_proc == 0) {
    auto deferred_sender = [](void* arg) -> void* {
      auto* st = static_cast<QuiesceShared*>(arg);
      st->outer.lock();
      st->ready.store(1, std::memory_order_release);
      usleep(3000);  // hold outer while main thread enters quiesce_others()
      {
        shm::QuiesceGuard guard;
        st->outer.unlock();
        usleep(2000);  // post-unlock deferred work must complete before parking
        st->wake_word.store(1, std::memory_order_release);
        shm::futex_wake_all(&st->wake_word);
      }
      return nullptr;
    };
    pthread_t th;
    if (pthread_create(&th, nullptr, deferred_sender, qs) != 0) _exit(2);
    while (qs->ready.load(std::memory_order_acquire) == 0) usleep(100);
    shm::quiesce_others();
    _exit(0);
  }
  int send_st = 0, recv_st = 0;
  waitpid(send_proc, &send_st, 0);
  waitpid(recv_proc, &recv_st, 0);
  const bool deferred_ok = WIFEXITED(send_st) && WEXITSTATUS(send_st) == 0 &&
                           WIFEXITED(recv_st) && WEXITSTATUS(recv_st) == 0 &&
                           qs->wake_word.load(std::memory_order_acquire) == 1;
  printf("quiesce_guard deferred wake: %s\n", deferred_ok ? "ok" : "FAILED");
  if (!deferred_ok) failures++;

  // Verify wake relay when an exiting process's blocked waiter competes with a surviving
  // process waiting on the same contended shm::Lock.
  const int relay_recoveries_before = g_recoveries.load(std::memory_order_relaxed);
  constexpr int kRelayRounds = 12;
  int relay_ok = 0;
  for (int round = 0; round < kRelayRounds; ++round) {
    qs->waiter_started.store(0, std::memory_order_relaxed);
    qs->ready.store(0, std::memory_order_relaxed);
    qs->blocked.lock();
    fflush(stdout);
    pid_t exiting = fork();
    if (exiting == 0) {
      shm::reset_after_fork();
      auto blocked_sib = [](void* arg) -> void* {
        auto* st = static_cast<QuiesceShared*>(arg);
        st->waiter_started.store(1, std::memory_order_release);
        shm::Hold hb(st->blocked);
        return nullptr;
      };
      pthread_t th;
      if (pthread_create(&th, nullptr, blocked_sib, qs) != 0) _exit(2);
      while (qs->waiter_started.load(std::memory_order_acquire) == 0) usleep(100);
      usleep(2000);
      shm::quiesce_others();
      usleep(3000);  // keep exiting process briefly alive so sibling can consume & relay wake
      _exit(0);
    }
    pid_t survivor = fork();
    if (survivor == 0) {
      shm::reset_after_fork();
      const int child_rec_before = g_recoveries.load(std::memory_order_relaxed);
      qs->ready.store(1, std::memory_order_release);
      {
        shm::Hold hb(qs->blocked);
        qs->a++;
        qs->b++;
      }
      _exit(g_recoveries.load(std::memory_order_relaxed) == child_rec_before ? 0 : 3);
    }
    while (qs->waiter_started.load(std::memory_order_acquire) == 0 ||
           qs->ready.load(std::memory_order_acquire) == 0) {
      usleep(100);
    }
    usleep(3000);
    qs->blocked.unlock();
    int est = 0, sst = 0;
    waitpid(exiting, &est, 0);
    waitpid(survivor, &sst, 0);
    {
      shm::Hold hb(qs->blocked);
    }
    if (WIFEXITED(est) && WEXITSTATUS(est) == 0 && WIFEXITED(sst) && WEXITSTATUS(sst) == 0) {
      relay_ok++;
    }
  }
  const int relay_recoveries = g_recoveries.load(std::memory_order_relaxed) - relay_recoveries_before;
  printf("quiesce wake relay: %d/%d rounds ok, recoveries=%d\n",
         relay_ok, kRelayRounds, relay_recoveries);
  if (relay_ok != kRelayRounds || relay_recoveries != 0 || qs->a != qs->b) failures++;

  // Verify shm::reset_after_fork() lets a child forked from an exiting parent acquire locks.
  const uint64_t before_reset = qs->a;
  bool reset_ok = false;
  fflush(stdout);
  pid_t mid = fork();
  if (mid == 0) {
    shm::quiesce_others();
    pid_t grand = fork();
    if (grand == 0) {
      shm::reset_after_fork();
      {
        shm::Hold h(qs->outer);
        qs->a++;
        qs->b++;
      }
      _exit(0);
    }
    int gst = 0;
    waitpid(grand, &gst, 0);
    _exit(WIFEXITED(gst) && WEXITSTATUS(gst) == 0 ? 0 : 1);
  }
  int mst = 0;
  waitpid(mid, &mst, 0);
  const int reset_rec_before = g_recoveries.load(std::memory_order_relaxed);
  {
    shm::Hold h(qs->outer);
  }
  reset_ok = WIFEXITED(mst) && WEXITSTATUS(mst) == 0 &&
             qs->a == before_reset + 1 && qs->a == qs->b &&
             g_recoveries.load(std::memory_order_relaxed) == reset_rec_before;
  printf("reset_after_fork: %s\n", reset_ok ? "ok" : "FAILED");
  if (!reset_ok) failures++;

  // 8. idroid::Lock preserves host errno across uncontended and contended/interrupted waits.
  test_kernel_lock_errno(failures);

  printf(failures ? "FAILED\n" : "done\n");
  return failures != 0;
}
