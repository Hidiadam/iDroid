// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of shm::wait (built for Android, run on the device): a wait ends at its
// timeout, at a wake from another process, or at a signal, which is reported so that an
// abortable wait is not re-entered as if it had been woken. The watch before a wait
// (shm::spin_for_change) ends at the change, a signal or the timeout, never under an
// shm::Lock, and stops for waits whose watches keep missing.
//   scripts/test-host.sh
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <new>
#include <thread>

#include "../../kernel/commpage.h"
#include "../../kernel/shm.h"

namespace idroid {
void logf(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  fputc(10, stderr);
}
[[noreturn]] void fatal(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vfprintf(stderr, fmt, ap);
  va_end(ap);
  abort();
}
}  // namespace idroid

using namespace idroid;

static int failures;

static double now() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void check(bool ok, const char* what) {
  if (ok) {
    printf("ok %s\n", what);
  } else {
    fprintf(stderr, "FAIL %s\n", what);
    ++failures;
  }
}

static volatile sig_atomic_t got_alarm;

static void on_alarm(int) { got_alarm = 1; }

// As ikernel's handler does for a guest signal that arrives in the kernel.
static void on_usr1(int) { shm::t_signals.fetch_add(1, std::memory_order_relaxed); }

static void spin_budget_tests() {
  // A fresh object is watched; a miss stops that, but every 2nd, 4th ... 64th wait is still
  // watched to notice a change, and a hit makes every wait watched again.
  shm::SpinBudget b;
  check(b.watch(), "a fresh object is watched");
  b.watched(false);
  int gaps[8], n = 0, since = 0;
  for (int i = 0; i < 400 && n < 8; ++i) {
    ++since;
    if (b.watch()) {
      gaps[n++] = since;
      since = 0;
      b.watched(false);
    }
  }
  check(n == 8 && gaps[0] == 2 && gaps[1] == 4 && gaps[4] == 32 && gaps[5] == 64 && gaps[6] == 64 &&
            gaps[7] == 64,
        "missing watches back off to one in 64 waits");
  b.watched(true);
  bool all = true;
  for (int i = 0; i < 10; ++i) all = all && b.watch();
  check(all, "a hit makes every wait watched again");
  // One that has been hitting keeps watching through a run of misses, then stops.
  shm::SpinBudget h;
  for (int i = 0; i < 100; ++i) h.watched(true);
  int misses = 0;
  while (h.watch() && misses < 1000) {
    h.watched(false);
    ++misses;
  }
  check(misses >= 30 && misses <= 80, "a hitting object stops watching after some 50 misses");
}

// A watch's length in timer ticks: exact for a CNTFRQ that is no whole number of MHz.
static void tick_conversion_tests() {
  check(shm::ns_to_ticks(200000, 24000000) == 4800, "200 us at 24 MHz");
  check(shm::ns_to_ticks(200000, 19200000) == 3840, "200 us at 19.2 MHz");
  check(shm::ticks_to_ns(3840, 19200000) == 200000, "3840 ticks at 19.2 MHz");
  check(shm::ns_to_ticks(200000, 32768) == 7 && shm::ticks_to_ns(7, 32768) == 213623,
        "a timer under 1 MHz still bounds a watch");
  check(shm::ns_to_ticks(4000000000000ull, 1000000000) == 4000000000000ull &&
            shm::ticks_to_ns(4000000000000ull, 1000000000) == 4000000000000ull,
        "no 64-bit overflow at 1 GHz");
  check(shm::ns_to_ticks(UINT64_MAX, 2000000000) == UINT64_MAX &&
            shm::ticks_to_ns(UINT64_MAX, 1) == UINT64_MAX,
        "conversions saturate");
  check(shm::ns_to_ticks(1000, 0) == 0 && shm::ticks_to_ns(1000, 0) == 0, "no timer: no ticks");
  // A watch run out to its limit has spent at least the timeout, so shortens it to 0.
  bool exact = true;
  for (uint64_t f : {32768ull, 1000000ull, 19200000ull, 24000000ull, 25000000ull, 1000000000ull})
    for (uint64_t ns : {1ull, 999ull, 3000000ull, 200000000ull, 123456789ull}) {
      const uint64_t t = shm::ns_to_ticks(ns, f);
      if (shm::ticks_to_ns(t, f) < ns || (t && shm::ticks_to_ns(t - 1, f) >= ns)) exact = false;
    }
  check(exact, "the fewest ticks lasting the limit");
}

static void spin_wait_tests(std::atomic<uint32_t>* word) {
  word->store(0);
  shm::g_spin_cap_us = 0;
  double t0 = now();
  check(!shm::spin_for_change(shm::SpinSite::kMachRcv, 1, word, 0, nullptr) && now() - t0 < 0.01,
        "no watch with a zero cap");

  // A change within the cap is found without sleeping. Measure the counter's rate first: the
  // first watch would otherwise spend its 20 ms calibration before polling, by when the change
  // has already come, and pass with a loop that looks at the word once.
  check(commpage::host_frequency() != 0, "the counter has a rate");
  shm::g_spin_cap_us = 200000;
  std::thread changer([word] {
    struct timespec ts = {0, 2 * 1000 * 1000};
    nanosleep(&ts, nullptr);
    word->fetch_add(1);
  });
  t0 = now();
  bool r = shm::spin_for_change(shm::SpinSite::kMachRcv, 2, word, 0, nullptr);
  double took = now() - t0;
  changer.join();
  check(r && took < 0.15, "a change within the cap ends the watch");

  // The timeout bounds the watch and is shortened by it.
  int64_t left = 3 * 1000 * 1000;
  t0 = now();
  r = shm::spin_for_change(shm::SpinSite::kMachRcv, 3, word, 1, &left);
  took = now() - t0;
  check(!r && left == 0 && took >= 0.002 && took < 0.1, "a watch ends at the timeout");

  // A watch without a timeout ends at the cap and leaves the sleep to the caller.
  shm::g_spin_cap_us = 5000;
  t0 = now();
  r = shm::spin_for_change(shm::SpinSite::kMachRcv, 4, word, 1, nullptr);
  took = now() - t0;
  check(!r && took >= 0.004, "a watch with nothing to find ends at the cap");
  t0 = now();
  r = shm::spin_for_change(shm::SpinSite::kMachRcv, 4, word, 1, nullptr);
  check(!r && now() - t0 < 0.003, "a wait whose watch missed is not watched next");

  // A signal ends it, as it would FUTEX_WAIT.
  shm::g_spin_cap_us = 200000;
  struct sigaction sa {};
  sa.sa_handler = on_usr1;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGUSR1, &sa, nullptr);
  pthread_t self = pthread_self();
  std::thread signaler([self] {
    struct timespec ts = {0, 2 * 1000 * 1000};
    nanosleep(&ts, nullptr);
    pthread_kill(self, SIGUSR1);
  });
  t0 = now();
  r = shm::spin_for_change(shm::SpinSite::kWorker, 5, word, 1, nullptr);
  took = now() - t0;
  signaler.join();
  check(r && word->load() == 1 && took < 0.15, "a signal ends the watch");

  // Never under an shm::Lock: an exiting sibling waits for those.
  shm::Lock lock;
  lock.lock();
  t0 = now();
  r = shm::spin_for_change(shm::SpinSite::kMachRcv, 6, word, 1, nullptr);
  took = now() - t0;
  lock.unlock();
  check(!r && took < 0.01, "no watch under an shm::Lock");
  shm::g_spin_cap_us = 0;
}

int main() {
  auto* word = static_cast<std::atomic<uint32_t>*>(
      mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  if (word == MAP_FAILED) {
    perror("mmap");
    return 2;
  }
  new (word) std::atomic<uint32_t>(0);

  // A wait with nothing to wake it ends at its timeout, not as an interruption.
  bool interrupted = true;
  double t0 = now();
  bool woken = shm::wait(word, 0, 100 * 1000 * 1000, &interrupted);
  double took = now() - t0;
  check(!woken && !interrupted && took >= 0.09, "a timeout is not a wake");

  // A signal ends the wait early and is reported (no SA_RESTART: futex says EINTR).
  struct sigaction sa {};
  sa.sa_handler = on_alarm;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGALRM, &sa, nullptr);
  struct itimerval it {};
  it.it_value.tv_usec = 100 * 1000;
  setitimer(ITIMER_REAL, &it, nullptr);
  interrupted = false;
  t0 = now();
  shm::wait(word, 0, 5 * 1000 * 1000 * 1000ll, &interrupted);
  took = now() - t0;
  check(got_alarm && interrupted && took < 4.0, "a signal ends the wait");

  // A wake from another process ends it, and is not an interruption.
  pid_t pid = fork();
  if (pid == 0) {
    struct timespec ts = {0, 200 * 1000 * 1000};
    nanosleep(&ts, nullptr);
    shm::futex_wake_one(word);
    _exit(0);
  }
  interrupted = false;
  t0 = now();
  woken = shm::wait(word, 0, 5 * 1000 * 1000 * 1000ll, &interrupted);
  took = now() - t0;
  int status = 0;
  waitpid(pid, &status, 0);
  check(woken && !interrupted && took < 4.0, "a wake is not an interruption");
  check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the waker exited cleanly");

  spin_budget_tests();
  tick_conversion_tests();
  spin_wait_tests(word);

  if (failures) {
    fprintf(stderr, "waittest: %d failed\n", failures);
    return 1;
  }
  printf("waittest: all ok\n");
  return 0;
}
