// SPDX-License-Identifier: GPL-3.0-or-later

// Kernel memory shared by every guest process: one memfd mapped by the first ikernel
// process before anything else and inherited by fork at the same address, so pointers
// into it are valid in every process. Holds the IPC tables, messages and the process
// table. Locks and futexes in it are process-shared.
#pragma once
#include <cstddef>
#include <cstdint>

#include <atomic>

namespace idroid::shm {

// Maps the arena (call once, in the first process).
void init();

// Allocation from the arena (zeroed). Thread- and process-safe.
void* alloc(size_t size);
// Uninitialized arena allocation for callers that immediately overwrite all `size` bytes.
void* alloc_raw(size_t size);
void free(void* p);
// Zeroes [p, p+len) of arena memory, giving whole pages back to the system.
void zero(void* p, size_t len);
template <typename T>
T* make(size_t count = 1) { return static_cast<T*>(alloc(sizeof(T) * count)); }

// A futex lock that works across processes (shared, not private, futexes). The word
// holds the owner's thread id: if a process dies holding the lock (SIGKILL from launchd,
// a crash inside the kernel), a locker that has waited a while finds the owner gone and
// takes it. (Not Linux's robust futex list: Android's seccomp filter for app processes
// rejects set_robust_list.)
class Lock {
 public:
  void lock();
  void unlock();

  std::atomic<uint32_t> s_{0};
};

struct Hold {
  explicit Hold(Lock& l) : l_(l) { l_.lock(); }
  ~Hold() { l_.unlock(); }
  Hold(const Hold&) = delete;
  Hold& operator=(const Hold&) = delete;
  Lock& l_;
};

// Process-local exit coordination: blocks sibling threads in this host process from
// acquiring a new outermost shm::Lock and waits briefly for any sibling currently inside
// a shm::Lock to finish and park on unlock, so _exit() does not abandon shared locks
// mid-critical-section.
void quiesce_others();
// Clears process-local quiesce state in a forked child before it takes any shm::Lock.
void reset_after_fork();
// Invalidates the calling thread's cached TID (used around CLONE_VM|CLONE_VFORK helpers).
void clear_tid_cache();

// Retains process-local quiescence participation across post-unlock shared-state work
// (such as flushing deferred IPC futex wakes and handles after releasing ipc::g->lock).
struct QuiesceGuard {
  QuiesceGuard();
  ~QuiesceGuard();
  QuiesceGuard(const QuiesceGuard&) = delete;
  QuiesceGuard& operator=(const QuiesceGuard&) = delete;
};

// Shared futex helpers.
void wake_all(std::atomic<uint32_t>* word);
// Wakes waiters on *word without modifying *word (for unlock-before-wake after incrementing under lock).
void futex_wake_one(std::atomic<uint32_t>* word);
void futex_wake_all(std::atomic<uint32_t>* word);
// Waits while *word == expect; timeout_ns < 0: forever. Returns false on timeout.
// interrupted, when given, says a signal ended the wait (futex EINTR) rather than a
// wake: the caller decides whether to re-enter or report it, as XNU's abortable waits do.
bool wait(std::atomic<uint32_t>* word, uint32_t expect, int64_t timeout_ns,
          bool* interrupted = nullptr);
// Same futex wait without releasing the workqueue's constrained concurrency slot: safe to
// call from signal/fault handlers or other contexts that may already hold kernel locks.
bool wait_raw(std::atomic<uint32_t>* word, uint32_t expect, int64_t timeout_ns,
              bool* interrupted = nullptr);


// Watching a futex word before sleeping on it (ikernel --rcv-spin US). A thread about to wait
// for a message first watches the word: what comes meanwhile costs its sender no wake of a
// sleeping thread on another, often idle and slowly clocked, CPU, and the waiter no switch out
// and back in. The most a wait is watched, in microseconds; 0: never (nor with one online CPU).
extern uint32_t g_spin_cap_us;

// Whether a thread's waits on one object are watched, learned from how its recent watches
// went (as adaptive mutexes learn whether to spin). A watch is the full cap: watches cut to
// the waits' recent lengths found too little on the SM-X730. Once fewer than about one in 32
// watches find the change, only every 2nd, 4th ... 64th wait is watched, to notice when that
// changes, so a thread whose messages never come within the cap costs next to nothing.
struct SpinBudget {
  static constexpr uint16_t kWatchMin = 8;   // of 256
  static constexpr uint8_t kMaxBackoff = 6;  // a probe every 64 waits at least
  uint16_t found = kWatchMin;  // share of recent watches that saw the change, of 256 (1/16 each)
  uint8_t skip = 0, backoff = 0;
  bool watch();             // whether to watch this wait
  void watched(bool hit);   // how the watch went
};

// Bumped by the signal handler when a guest signal arrives while this thread is in the kernel:
// a watch ends there, as FUTEX_WAIT would have with EINTR.
inline thread_local std::atomic<uint32_t> t_signals{0};  // lock-free: safe in a handler

// Who waits, so one thread's different waits on the same index learn apart.
enum class SpinSite : uint32_t { kMachRcv = 1, kWorker = 2 };

// Nanoseconds as ticks of a timer counting freq a second (rounded up, so that many ticks last
// at least ns), and ticks back as nanoseconds (rounded down); in 128 bits and held at
// UINT64_MAX, so exact to the tick whatever freq is. A whole ticks-per-microsecond factor is
// not: CNTFRQ need not be a whole number of MHz (19.2 MHz on many Qualcomm parts).
constexpr uint64_t ns_to_ticks(uint64_t ns, uint64_t freq) {
  const __uint128_t t = (static_cast<__uint128_t>(ns) * freq + 999999999) / 1000000000;
  return t > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(t);
}
constexpr uint64_t ticks_to_ns(uint64_t ticks, uint64_t freq) {
  if (!freq) return 0;
  const __uint128_t ns = static_cast<__uint128_t>(ticks) * 1000000000 / freq;
  return ns > UINT64_MAX ? UINT64_MAX : static_cast<uint64_t>(ns);
}

// Before sleeping on *word (while it holds expect): watches it, if this thread's waits on
// (site, key) are worth it, for up to g_spin_cap_us and never past *timeout_ns (null or
// negative: none), which is shortened by the time spent. True: the word changed or a signal
// came, so the caller looks again instead of sleeping.
bool spin_for_change(SpinSite site, uint32_t key, std::atomic<uint32_t>* word, uint32_t expect,
                     int64_t* timeout_ns);

}  // namespace idroid::shm
