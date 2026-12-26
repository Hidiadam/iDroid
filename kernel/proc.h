// SPDX-License-Identifier: GPL-3.0-or-later

// Guest processes: one host process each. The process table lives in the shared arena;
// guest pids are this kernel's own (launchd is 1), mapped to host pids.
#pragma once
#include <cstddef>
#include <cstdint>

#include <atomic>
#include <vector>

#include "cred.h"
#include "trap.h"

struct rusage;

namespace idroid::proc {

// Sets up the process table with the first process (pid 1, task 0).
void init_first(int32_t pid);
int32_t self_pid();

// Private file-table helpers have no guest PID. Pair every successful
// clone_helper with wait_helper so pid 1 can collect abandoned helpers.
int clone_helper(int (*fn)(void*), void* stack, int flags, void* arg);
int wait_helper(int pid, int* status, bool nohang = false);

// A kernel object shared by every process, created in the first one (names are fixed in
// proc.cpp: "personas").
void* shared_slot(const char* name, size_t size);
// The owner of a pseudo-terminal's far end (/dev/ttysNNN, the host's /dev/pts/N): XNU's
// grantpt (TIOCPTYGRANT) gives it to the caller's real user, with the group tty. Terminals
// numbered kMaxPtys and above, and one not granted, are the caller's own.
inline constexpr unsigned kMaxPtys = 1024;
void set_pty_owner(unsigned n, uint32_t uid);
// A new pair took number n (an open of /dev/ptmx): the grant of the pair that had it before
// is gone with that pair.
void forget_pty_owner(unsigned n);
uint32_t pty_owner(unsigned n);

// The shared word this process's watcher (kevent's proc_main) sleeps on, bumped and
// futex-woken after the events it follows: exec, fork and exit of the processes it has
// EVFILT_PROC knotes on (watch_proc), and the signals posted to it while it has a signal
// watch. Its own word, not one every process shares, so an event wakes only those it
// concerns. Pid 1's is the table's word, which every process event bumps. Null before init.
std::atomic<uint32_t>* events_word();
struct ExitWatch;
void unwatch_exit(ExitWatch* watch);
// EVFILT_PROC: a process's counters. False if there is no such process.
// A knote passes a null handle at registration and keeps the resulting
// handle until detach. After collection, false still returns its exit status.
bool event_state(int32_t pid, uint32_t* execs, uint32_t* forks, bool* exited, int32_t* status,
                 ExitWatch** watch = nullptr);
// event_state for an EVFILT_PROC registration: also subscribes this process's watcher to
// `pid`'s exec, fork and exit, in the same lock hold, so an event cannot slip between the
// read and the subscription. Nothing is subscribed when it returns false.
bool watch_proc(int32_t pid, uint32_t* execs, uint32_t* forks, bool* exited, int32_t* status,
                ExitWatch** watch);
// This process has no EVFILT_PROC knote on `pid` any more: stop waking its watcher for it.
// (A subscription left behind only costs spurious wakeups; it goes with either process's slot.)
void unwatch_proc(int32_t pid);
// event_state for a batch of knotes in one hold of the process table lock, so a watcher
// scanning its EVFILT_PROC knotes after a process event takes that lock once, not once a
// knote. `pid`, `watch` and `status` are event_state's arguments (status kept when nothing
// is known); the rest are its results, `found` its return value.
struct EventState {
  int32_t pid;
  ExitWatch* watch;
  uint32_t execs, forks;
  int32_t status;
  bool found, exited;
};
void event_states(EventState* st, int n);

// EVFILT_SIGNAL: a signal posted to guest process `pid`, counted per signal number so a
// watching kevent gets it whether the signal is masked, ignored or handled. Only counted
// while that process has a signal watch. All of them take the process table lock, so none may
// be called while it is held: post after releasing it.
void post_signal(int32_t pid, int dsig);
uint32_t signal_posts(int32_t pid, int dsig);
// signal_posts of every signal number to `pid` in one lock hold (out[0] is 0).
void signal_posts_all(int32_t pid, uint32_t (&out)[32]);
// Whether this process has an EVFILT_SIGNAL watch (a posted signal then wakes its watcher).
void set_signal_watched(bool on);
// Sets the watch and returns its post count for `dsig` in one lock hold, so a post cannot
// slip between the two steps of registering a watch.
uint32_t watch_signal(int32_t dsig);

// Resolves `guest_path` to its canonical guest path (falling back to `guest_path` if resolution
// fails), opens and holds the executable for csops, and stores path, comm, and image under the
// process table lock, with the exec's arguments (argv, argc of them: see exec_of). Writes the
// stored path to `canonical_out` when non-null.
void record_exec_image(const char* guest_path, char* canonical_out, size_t canonical_cap,
                       int argc = 0, const char* const* argv = nullptr);

// Read the 16-byte _posix_spawnattr prefix, plus process type (+36) and jetsam flags/priority
// (+64/+68) when present. A zero size ignores attr; absent fields are zero.
int read_spawn_attr(uint64_t attr, uint64_t attr_size, uint8_t out[16], uint32_t& proc_type,
                    uint16_t* jetsam_flags = nullptr, int32_t* jetsam_priority = nullptr);

// Resolves the executable path for posix_spawn, copying and validating guest
// _posix_spawn_file_actions via trap::copy_in and applying PSFA_CHDIR sequentially.
// When `actions_out` is non-null, writes the validated action snapshot into it so the
// caller can execute file actions without re-reading guest memory.
// Returns 0 or a Darwin errno.
int resolve_spawn_path(const char* gpath, uint64_t fa, uint64_t fa_size,
                       char* host_out, char* canonical_out,
                       std::vector<uint8_t>* actions_out = nullptr,
                       char* base_out = nullptr);

// Replaces this process's guest image with `path` and enters it (dyld). The strings are
// copied before the old image goes. Used by the first process, posix_spawn's child and
// execve.
[[noreturn]] void exec_image(const char* path, const char* invoked_path, const char* const* argv,
                             const char* const* envp);

// Reports exit; the parent releases kernel objects after confirming host process death.
void on_exit(int status);
// Records a suspected culprit tweak .dylib from a SpringBoard crash backtrace (or loaded list)
// so the safe-mode fallback notice can report which tweak to remove in Sileo.
void note_tweak_culprit(const char* dylib_name, bool from_backtrace);

// Safe to check while holding a shared lock. Never park a thread with a lock held.
bool ending();
// Does not return on a thread of a process that another of its threads is ending.
void stay_if_ending();

trap::Sys posix_spawn(trap::Ctx& c, const uint64_t* a);
// Whether this process was spawned as an app: the process type of its spawn attributes
// (psa_apptype, POSIX_SPAWN_PROC_TYPE_APP_DEFAULT or _APP_TAL), which a spawn that names none
// keeps from the process before it, as XNU keeps a task's. XNU starts such a process's main
// thread at user-interactive QoS; a daemon's at the legacy class.
bool spawned_as_app();
// True once exec_image_impl has already registered the launching app's main thread with gpu-host.
bool frame_thread_sent();
trap::Sys execve(trap::Ctx& c, const uint64_t* a);
// execve() of `path` (a guest path) with `argv` from the kernel, from within any trap: the
// process becomes that program, with a plain environment (PATH) and the added strings
// guest_env gives it.
[[noreturn]] void exec_replace(const char* path, const char* const* argv);
trap::Sys fork();
trap::Sys wait4(trap::Ctx& c, const uint64_t* a);
trap::Sys wait_id(trap::Ctx& c, const uint64_t* a);
trap::Sys kill(trap::Ctx& c, const uint64_t* a);
// Whether the calling process may send Darwin signal `dsig` to `pid` (false: no such
// process), by XNU's permission rule.
bool may_signal(int32_t pid, int dsig);
// proc_info(PROC_INFO_CALL_TERMINATE)'s action: send SIGKILL to a guest process (the
// memorystatus clean-process path) and wake its parent's child-event waiters.
// Returns 0 or a Darwin errno.
int terminate_process(int32_t pid);
// What a process says of its work through proc_info(PROC_INFO_CALL_DIRTYCONTROL), libproc's
// proc_track_dirty and proc_set_dirty: libxpc marks a daemon dirty while it has a transaction
// open (a request it has not answered) and clean after, so that jetsam takes idle daemons
// first. Zero for a new process, and again at each exec, as in XNU. The values are
// bsd/sys/proc_info_private.h's.
struct DirtyState {
  // PROC_DIRTYCONTROL_*
  enum Flavor : int { kTrack = 1, kSet = 2, kGet = 3, kClear = 4 };
  // PROC_DIRTY_*, the argument of kTrack and kClear. SHUTDOWN_ON_CLEAN (0x20), with which XNU
  // ends the process once it is clean, is accepted and does nothing here: in a whole boot of
  // the firmware no daemon asked for it.
  static constexpr uint32_t kTracked = 1, kIdleExit = 2, kDefer = 4, kLaunching = 8, kDeferAlways = 0x10;
  // PROC_DIRTY_*, the answer of kGet: these, with kTracked and kIdleExit.
  static constexpr uint32_t kIsDirty = 4, kIsLaunching = 8;
  // XNU's longest stay in the aging band, for the daemons launchd starts again at once.
  static constexpr int64_t kIdleAfterNs = 10000000000LL;

  uint32_t flags;       // kTrack's, as asked for so far
  bool by_self;         // dirty, as the process itself says
  bool by_other;        // and as another one said of it (launchd, shutting down)
  int64_t clean_at_ns;  // when it last went clean, or began to be tracked

  bool dirty() const { return by_self || by_other; }
  // In the middle of its work, or so shortly after it that more may follow: a daemon goes
  // clean between the requests of one sign-in, and many go dirty and clean several times a second.
  bool busy(int64_t now_ns) const {
    return (flags & kTracked) && (dirty() || now_ns - clean_at_ns < kIdleAfterNs);
  }
  // Each returns 0 or a Darwin errno; get, kGet's answer.
  int track(uint32_t want, int64_t now_ns);
  int set(bool self, bool on, int64_t now_ns);
  int clear(uint32_t what);
  uint32_t get() const;
};
// proc_info(PROC_INFO_CALL_DIRTYCONTROL).
trap::Sys dirty_control(int32_t pid, int flavor, uint32_t arg);
// Per-process jetsam / memorystatus state set by posix_spawnattr_setjetsam_ext /
// posix_spawnattr_set_jetsam_ttr_np and memorystatus_control() (XNU bsd/sys/kern_memorystatus.h
// and bsd/sys/spawn_internal.h).
struct MemoryStatus {
  // Priority bands (XNU bsd/sys/kern_memorystatus.h).
  static constexpr int32_t kPrioIdleHead = -2;
  static constexpr int32_t kPrioDefaultAlias = -1;
  static constexpr int32_t kPrioIdle = 0;
  static constexpr int32_t kPrioAgingBand2 = 20;
  static constexpr int32_t kPrioBackground = 30;
  static constexpr int32_t kPrioElevatedInactive = 40;
  static constexpr int32_t kPrioDriverApple = 150;
  static constexpr int32_t kPrioDefault = 180;
  static constexpr int32_t kPrioMax = 210;

  // Relaunch behavior (XNU bsd/sys/kern_memorystatus.h: P_MEMSTAT_RELAUNCH_*).
  static constexpr uint8_t kRelaunchUnknown = 0;
  static constexpr uint8_t kRelaunchLow = 1;
  static constexpr uint8_t kRelaunchMed = 2;
  static constexpr uint8_t kRelaunchHigh = 4;

  // State bits.
  static constexpr uint32_t kManaged = 1u << 0;            // P_MEMSTAT_MANAGED
  static constexpr uint32_t kPriorityUpdated = 1u << 1;    // P_MEMSTAT_PRIORITYUPDATED
  static constexpr uint32_t kPriorityAssertion = 1u << 2;  // P_MEMSTAT_PRIORITY_ASSERTION
  static constexpr uint32_t kElevatedInactive = 1u << 3;   // P_MEMSTAT_USE_ELEVATED_INACTIVE_BAND
  static constexpr uint32_t kEffectiveInit = 1u << 4;      // effective_priority initialized

  // posix_spawnattr psa_jetsam_flags bits (XNU bsd/sys/spawn_internal.h).
  static constexpr uint16_t kSpawnJetsamSet = 0x8000;
  static constexpr uint16_t kSpawnJetsamUseEffective = 0x0001;
  static constexpr uint16_t kSpawnRelaunchMask = 0x0030;
  static constexpr uint16_t kSpawnRelaunchLow = 0x0010;
  static constexpr uint16_t kSpawnRelaunchMed = 0x0020;
  static constexpr uint16_t kSpawnRelaunchHigh = 0x0030;

  // memorystatus_control() command and flag values (XNU bsd/sys/kern_memorystatus.h).
  static constexpr uint32_t kCmdGetPriorityList = 1;
  static constexpr uint32_t kCmdSetPriorityProperties = 2;
  static constexpr uint32_t kCmdGetJetsamSnapshot = 3;
  static constexpr uint32_t kCmdElevatedInactiveEnable = 14;
  static constexpr uint32_t kCmdElevatedInactiveDisable = 15;
  static constexpr uint32_t kCmdSetProcessIsManaged = 16;
  static constexpr uint32_t kCmdGetProcessIsManaged = 17;
  static constexpr uint32_t kCmdGrpSetProperties = 100;
  static constexpr uint32_t kFlagSetPriorityAssertion = 0x1;
  static constexpr uint32_t kFlagGrpSetPriority = 0x8;

  int32_t requested_priority;
  int32_t effective_priority;
  int32_t assertion_priority;
  int64_t idle_since_ns;  // steady_clock ns when effective_priority last entered kPrioIdle
  uint64_t user_data;
  uint32_t state;
  uint8_t relaunch_flags;

  bool managed() const { return (state & kManaged) != 0; }
  bool has_assertion() const {
    return (state & kPriorityAssertion) != 0 && assertion_priority > kPrioIdle;
  }
  bool elevated_inactive() const { return (state & kElevatedInactive) != 0; }
  int32_t effective_requested_priority() const {
    return (state & kPriorityUpdated) ? requested_priority : kPrioDefault;
  }
  int32_t current_effective_priority() const {
    return (state & kEffectiveInit) ? effective_priority : kPrioDefault;
  }
  bool in_idle_band() const {
    return !(state & kEffectiveInit) || effective_priority == kPrioIdle;
  }
  // XNU's long-idle reaper default mask is P_MEMSTAT_RELAUNCH_LOW | UNKNOWN
  // (kern_memorystatus.c: MEMORYSTATUS_REAPER_REAP_RELAUNCH_MASK_DEFAULT).
  bool relaunch_reapable() const {
    return relaunch_flags == kRelaunchUnknown || relaunch_flags == kRelaunchLow;
  }

  static bool normalize_priority(int32_t in, int32_t& out);
  void apply_effective(int32_t target, const DirtyState& dirty, int64_t now_ns,
                       bool allow_elevated = true);
  int set_priority(int32_t priority, uint64_t data, bool is_assertion, const DirtyState& dirty,
                   int64_t now_ns, bool is_effective = false);
  void on_dirty_transition(const DirtyState& dirty, int64_t now_ns);
  void set_managed(bool on);
  void set_elevated_inactive(bool on, bool effective_now, const DirtyState& dirty, int64_t now_ns);
  void apply_spawn(uint16_t jetsam_flags, int32_t priority, uint32_t proc_type,
                   const DirtyState& dirty, int64_t now_ns);
};
// memorystatus_control(command, pid, flags, buffer, buffersize).
trap::Sys memorystatus_control(uint32_t cmd, int32_t pid, uint32_t flags, uint64_t buffer,
                               uint64_t buffersize);
trap::Sys getppid();
// The canonical guest path of a process's executable (false: no such process).
bool path_of(int32_t pid, char* out, size_t cap);
// The executable's path (as path_of) and the arguments of the process's exec (the first
// ones, whole, NUL-ended; argc counts them), of the one exec: for KERN_PROCARGS2. len is 0
// where none were kept. false: no such process.
bool exec_of(int32_t pid, char* path, size_t path_cap, uint32_t* argc, char* out, size_t cap,
             size_t* len);
// The file a process's executable was mapped from at exec. XNU ties a process's code
// signature to that file (its vnode), not to whatever its path names later: an app
// reinstalled while it runs keeps the old build's signature until it exits. The process
// holds a host descriptor on the file (fd, in host process host_pid; -1: none), so another
// process can still read it once the path names another file. ino 0: not known (the
// process has not entered an image yet).
struct ExecImage {
  uint64_t dev, ino, size;
  int64_t mtime_ns;
  int32_t host_pid;
  int32_t fd;
};
// The guest path and the image of a process's executable (false: no such process).
bool image_of(int32_t pid, char* path, size_t cap, ExecImage* out);
// Whether fd is the descriptor this process holds on its executable: the guest's close,
// dup2 and spawn file actions leave it alone.
bool is_image_fd(int fd);
int32_t ppid_of(int32_t pid);
// Default process group for launchd (pid 1).
inline constexpr int32_t kProcessGroup = 1;
trap::Sys setsid();
trap::Sys getsid(int32_t pid);
trap::Sys setpgid(int32_t pid, int32_t pgid);
trap::Sys getpgid(int32_t pid);
int32_t pgid_of(int32_t pid);
int32_t host_pgid_of_guest(int32_t guest_pgid);
int32_t guest_pgid_of_host(int32_t host_pgid);
// The task index of a live process (-1: none or exited).
int task_of_pid(int32_t pid);  // -1: no such process
int32_t host_pid_of(int32_t pid);  // -1: no such process
int32_t guest_pid_of(int32_t host_pid);  // -1: not a guest process
int32_t guest_pid_of_signal_safe(int32_t host_pid);  // lock-free scan safe inside signal handlers
void reap_auto_reaped_children();  // reap zombies when guest sets SIGCHLD SIG_IGN/SA_NOCLDWAIT
bool take_child_exited();          // lock-free check-and-clear of child-exited flag for self
// The guest's memorystatus level under host memory pressure (see proc.cpp: shed_under_pressure).
// Publish the percentage and the validity of the latest poll together.
struct MemoryPressure {
  int16_t level;
  bool incomplete;

  MemoryPressure sample(long total_kb, long avail_kb) const {
    if (total_kb <= 0 || avail_kb < 0 || avail_kb > total_kb) return {level, true};
    return {static_cast<int16_t>(static_cast<__int128>(avail_kb) * 100 / total_kb), false};
  }
};
MemoryPressure memory_pressure();
inline int32_t memorystatus_level() { return memory_pressure().level; }
bool host_mem_available_bytes(uint64_t* out);
// True for core iOS/macOS system daemons that shed_under_pressure() must never kill.
bool is_protected_daemon(const char* path);
// True for restartable background widget/poster/wallpaper .appex extensions that may be
// shed early under ZRAM swap pressure (12-35% MemAvailable) without disrupting interactive
// extensions such as Share.appex or Folder.appex.
bool is_early_shed_appex(const char* path);
// When the guest sheds under host memory pressure, by how much memory the host has: below
// each level of MemAvailable (a share of MemTotal) a wider set of processes is shed. Each is
// floored at a size in bytes, so where memory is ample nothing changes, and on an 8 GB phone
// (about 7.5 GB of MemTotal, 12% being under 0.9 GB) the guest starts giving memory back
// while Android still has some. Interactive extensions keep their level whatever the host.
struct ShedLevels {
  long ondemand_pct;     // below it, idle on-demand extensions (widgets, posters) whatever
                         // their number (12% where memory is ample, 1.2 GB at least)
  long interactive_pct;  // below it, interactive extensions too (Share.appex, Folder.appex): 12%
  long severe_pct;       // below it, WebKit helpers and non-core daemons (6%, 600 MB at least,
                         // but always under interactive_pct: 11% at most)
  long critical_pct;     // below it, busy daemons too (DirtyState::busy): half of severe_pct
};
ShedLevels shed_levels(long total_kb);
// The tier a guest process at path is shed in with pct% of host memory available (0 first,
// then 1, then 2), or -1 when it is not shed at that level. busy: a daemon in the middle of
// its work, which goes last and only once memory is critical. Its client would lose the
// request (akd, a sign-in), and launchd starts it again for the client's next one.
int shed_tier(const char* path, long pct, const ShedLevels& levels, bool busy = false);
// Maximum processes to shed this tick given host memory and the live count of
// restartable widget, poster and wallpaper extensions. Zero leaves them alone.
int shed_budget(long total_kb, long avail_kb, long swap_total_kb, long swap_free_kb,
                int early_appex);
// Policy derived from host ZRAM/swap pressure and panel background duration:
// keeps memory footprint bounded before OEM reclaimers (e.g. HyperOS mimd) push core
// processes (gpu-host, backboardd, SpringBoard) into swap.
struct SwapPressurePolicy {
  int keep_suspended_apps = -1;     // -1: do not shed user apps; >=0: keep N most-recent LRU
  int keep_suspended_helpers = -1;  // -1: do not shed helper .apps; >=0: keep N most-recent LRU
  int64_t min_suspended_ns = 0;     // minimum continuous suspension age before shedding an app
  bool shed_idle_daemons = false;   // shed clean non-core idle daemons even above severe_pct
  int early_appex_limit = 16;       // tighter cap on early-shed extensions under swap/background pressure
  int swap_budget = 0;              // per-tick cap for swap/background shedding
  bool elevated_pressure = false;   // report vm.memory_pressure=1 so guest frameworks trim caches
};
SwapPressurePolicy swap_pressure_policy(long total_kb, long avail_kb, long swap_total_kb,
                                        long swap_free_kb, int64_t hidden_for_ns, bool is_mac,
                                        int live_procs = 0);
// True when a process is a user-facing .app suspended in the background via pid_suspend long
// enough to be safely jetsam'd (never foreground/active apps, never /System/Library/*, never
// PosterBoard/InputUI/Spotlight/SpringBoard/Carousel, and never non-user UI helper .apps).
bool is_sheddable_suspended_app(const char* path, bool held, int64_t held_since_ns,
                                int64_t now_ns, int64_t min_suspended_ns);
// True when a process is a non-user system helper .app (e.g. WidgetRenderer_*, *ViewService,
// *UIService, StickerPickerService, *Angel) suspended via pid_suspend long enough to shed
// independently without consuming user-app LRU retention slots.
bool is_sheddable_suspended_helper_app(const char* path, bool held, int64_t held_since_ns,
                                       int64_t now_ns, int64_t min_suspended_ns);
// True when a non-core daemon is eligible for early (above-severe) swap-pressure shedding:
// requires established dirty tracking, completed launch, the clean-idle aging window, and no
// RunningBoard priority assertion or elevated inactive band.
bool is_early_shed_idle_daemon(const char* path, const DirtyState& dirty, int64_t now_ns,
                               const MemoryStatus& memstat = {});
// Proactive XNU-style idle-exit policy for daemons and restartable extensions that opted into
// PROC_DIRTY_ALLOWS_IDLE_EXIT (DirtyState::kIdleExit): reaps clean, long-idle processes even
// before host memory drops to severe levels, keeping resident process count and ZRAM growth
// bounded while preserving on-demand XPC respawn via launchd. Disabled on macOS (matching XNU).
struct IdleExitPolicy {
  int64_t min_idle_ns = 0;  // minimum clean-idle age (doubled when kDefer/kDeferAlways)
  int budget = 0;           // per-tick cap, independent of orig_budget and swap_budget
};
IdleExitPolicy idle_exit_policy(int64_t uptime_ns, int64_t hidden_for_ns, int live_procs,
                                bool is_mac);
bool is_reapable_idle_exit(const char* path, const DirtyState& dirty, const MemoryStatus& memstat,
                           int64_t now_ns, int64_t min_idle_ns, bool allow_early_appex = true);
// True when a RunningBoard-managed .appex extension (which does not use DirtyState::kIdleExit)
// has been suspended via pid_suspend and explicitly demoted into JETSAM_PRIORITY_IDLE with no
// active assertion for at least min_idle_ns.
bool is_reapable_idle_managed_appex(const char* path, const DirtyState& dirty,
                                    const MemoryStatus& memstat, bool held, int64_t held_since_ns,
                                    int64_t now_ns, int64_t min_idle_ns);
// Tracks paths reaped by proactive kIdleExit so daemons immediately respawned by a live XPC
// client are detected as client-pinned and never churned in a respawn loop, while truly
// one-shot daemons remain reapable if started again much later.
class IdleExitHistory {
 public:
  static constexpr int64_t kFastRespawnNs = 300000000000LL;  // 5 minutes
  bool may_reap(const char* path, int64_t clean_at_ns);
  void reaped(const char* path, int64_t now_ns);

 private:
  static constexpr int kCap = 256;
  struct Entry {
    uint64_t hash;  // 0: free
    int64_t last_reap_ns;
    bool pinned;
  };
  static uint64_t hash(const char* path);
  Entry entries_[kCap] = {};
};
// Notify jetsam whether the Android panel is currently attached/visible.
void set_panel_visible(bool visible);
// Notify resident shell UI processes (e.g. SpringBoard) that the display panel resumed after
// being hidden in the background so they can asynchronously warm their swapped-out pages.
// `skip_host_pid` excludes the calling process when it already runs a local panel warm pass.
void notify_panel_resume(pid_t skip_host_pid = 0);
// Whether `path` is a persistent system UI shell that runs a sleeping resume-warm watcher.
bool is_resume_warm_shell(const char* path);
// Pure gate for the sleeping shell resume-warm watcher after shm::wait_raw returns.
bool should_run_shell_resume_warm(uint32_t seen_gen, uint32_t cur_gen, bool hidden,
                                  pid_t skip_host_pid, pid_t self_host_pid);
// What was shed, by path, so that one iOS starts again at once is not killed in a loop. The
// extension that draws the wallpaper is in use while it shows: shed, it comes straight back, and
// killing it every 20 s for as long as memory stays low costs its whole launch each time and
// gives nothing back. Each time a path is shed again soon after its wait ended, the wait doubles
// (20 s up to 640 s); one that stayed away as long again starts over. Idle ones, which do not
// come back, are shed as before, and below severe_pct the wait is 20 s whatever the history.
// For one thread (pid 1's).
class ShedHistory {
 public:
  static constexpr int64_t kBaseNs = 20000000000LL;
  static constexpr int kMaxDoublings = 5;
  // How long a path shed `again` times in a row is left alone.
  static constexpr int64_t wait_ns(int again) {
    return kBaseNs << (again < 0 ? 0 : again > kMaxDoublings ? kMaxDoublings : again);
  }
  // Whether path may be shed at now_ns.
  bool may_shed(const char* path, int64_t now_ns, bool severe) const;
  // path was shed at now_ns.
  void shed(const char* path, int64_t now_ns);

 private:
  static constexpr int kCap = 512;  // more than the 320 a severe shortage sheds in 20 s
  struct Entry {
    uint64_t hash;  // 0: free
    int64_t at_ns;
    int again;
  };
  static uint64_t hash(const char* path);
  Entry entries_[kCap] = {};
};
// The host pids of the guest processes that run (up to cap). Returns how many.
int host_pids(int32_t* out, int cap);
inline constexpr int kMaxProcs = 512;
// Snapshot the live guest PIDs for proc_listpids(PROC_ALL_PIDS).
int guest_pids(int32_t (&out)[kMaxProcs]);
// Snapshot live guest PIDs matching a proc_listpids filter (ALL/PGRP/UID/RUID/PPID).
int filter_pids(int type, uint32_t arg, int32_t (&out)[kMaxProcs]);

struct Memory {
  uint64_t size, resident, peak, anon, file, swap, locked, csw;
  uint64_t footprint() const { return anon + swap; }
};
// Sum of non-PROT_NONE mappings within the guest address range (excludes ikernel's reservation).
uint64_t guest_vsize(int host_pid);
bool memory(int host_pid, Memory& out, bool want_vsize = false);
struct DiskIO {
  uint64_t read, written;
};
DiskIO disk_io(int host_pid);

// Track the process-wide virtual working directory in the shared process table for cross-process queries.
void set_cwd(const char* guest_cwd);
bool cwd_of(int32_t pid, char* out, size_t cap);

bool coalition_of_pid(int32_t pid, uint64_t (&ids)[2]);
struct CoalitionEntry {
  uint64_t id;
  uint32_t type;
  uint32_t tasks;
};
int list_coalitions(int type, bool own_only, uint32_t euid, CoalitionEntry* out, int max_out);
int coalition_pids(uint64_t cid, bool own_only, uint32_t euid, int32_t* out, int max_out, bool* exists_any = nullptr);

// Coalition types and the Darwin-background policy numbers, named as XNU names them
// (osfmk/mach/coalition.h, bsd/sys/coalition_private.h). SUPPRESS_NONE leaves the coalition's
// tasks unthrottled and SUPPRESS_DARWIN_BG throttles them as background tasks.
enum : uint32_t {
  kCoalitionResource = 0,
  kCoalitionJetsam = 1,
  kCoalitionPolicySuppress = 1,
  kCoalitionPolicySuppressNone = 0,
  kCoalitionPolicySuppressDarwinBg = 1,
};
// The type of the coalition a live process belongs to: kCoalitionResource, kCoalitionJetsam, or
// -1 where no live process carries that id.
int coalition_type_of(uint64_t cid);
// Set a coalition's Darwin-background policy. Returns 0, ESRCH, ENOTSUP or EINVAL.
int coalition_policy_set(uint64_t cid, uint32_t flavor, uint32_t value);

struct Transfers {
  std::atomic<uint64_t> reads, writes, read_bytes, written_bytes;
  std::atomic<uint64_t> received, sent, packets_in, packets_out;
  std::atomic<uint64_t> lo_received, lo_sent, lo_packets_in, lo_packets_out;
};
Transfers& transfers();

// Record a guest TCP/UDP socket transfer for interface counters (en0 vs lo0) and per-process stats.
void record_net(bool tcp, bool send, bool loopback, uint64_t bytes, uint64_t packets);

struct NetSnapshot {
  int32_t pid;
  uint32_t uid;
  char comm[17];
  uint64_t tcp_rx_bytes, tcp_tx_bytes, tcp_rx_packets, tcp_tx_packets;
  uint64_t udp_rx_bytes, udp_tx_bytes, udp_rx_packets, udp_tx_packets;
};
int snapshot_net(NetSnapshot* out, int max_out);
uint64_t start_abstime_of(int32_t pid);
// When a process started, on the wall clock (XNU's p_start: kinfo_proc's p_starttime and
// proc_bsdinfo's pbi_start_tvsec/usec, from which ps reckons ELAPSED and STARTED).
// false: no such process.
bool start_time_of(int32_t pid, int64_t* sec, int32_t* usec);

// This process's credentials (XNU keeps them per process, across fork and exec).
struct Cred {
  uint32_t ruid, euid, svuid, rgid, egid, svgid;
  bool sugid = false;  // issetugid(): a set-ID exec or inherited tainted process
  // The groups setgroups/initgroups gave besides egid (login and loginwindow give the user's,
  // admin among them), which a file's group is checked against too. Inherited as the rest.
  uint32_t ngroups = 0;
  uint32_t groups[16] = {};
  // Odd while set_groups changes the list (under the process lock): a reader without the lock
  // (group_list) reads again until it has read the list whole.
  uint32_t groups_seq = 0;
};
// The groups getgroups answers and membership counts, as XNU's credential holds them: egid
// first, then the groups set that differ from it, each once, 16 (NGROUPS) in all at most.
// Read without the lock, and whole. Returns how many.
inline uint32_t group_list(const Cred& cr, uint32_t out[16]) {
  for (;;) {
    const uint32_t seq = __atomic_load_n(&cr.groups_seq, __ATOMIC_ACQUIRE);
    if (seq & 1) continue;
    uint32_t stored[16];
    uint32_t n = __atomic_load_n(&cr.ngroups, __ATOMIC_RELAXED);
    if (n > 16) n = 16;
    for (uint32_t i = 0; i < n; ++i) stored[i] = __atomic_load_n(&cr.groups[i], __ATOMIC_RELAXED);
    const uint32_t egid = __atomic_load_n(&cr.egid, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&cr.groups_seq, __ATOMIC_RELAXED) != seq) continue;
    out[0] = egid;
    uint32_t k = 1;
    for (uint32_t i = 0; i < n && k < 16; ++i) {
      bool seen = false;
      for (uint32_t j = 0; j < k; ++j) seen |= out[j] == stored[i];
      if (!seen) out[k++] = stored[i];
    }
    return k;
  }
}
// Whether cr is a member of gid: primary (the egid, or the rgid for access()) or one of the
// groups group_list gives besides the egid.
inline bool in_group(const Cred& cr, uint32_t gid, uint32_t primary) {
  if (gid == primary) return true;
  uint32_t list[16];
  const uint32_t n = group_list(cr, list);
  for (uint32_t i = 1; i < n; ++i)
    if (list[i] == gid) return true;
  return false;
}
// The calling thread's: the process's, unless the thread has assumed another identity
// (settid, pthread_setugid_np), which then is what it acts as.
Cred& cred();
// setgroups/initgroups: root's list replaces the groups, each kept once, under the process
// lock (as set_ids), so fork and spawn copy the old list or the new one whole, and
// groups_seq around the change, so group_list reads one or the other. 0 or an errno.
int set_groups(const uint32_t* gids, uint32_t n);
// Decide and commit under the process lock; result is the selected credential after commit.
bool set_ids(bool gid, idroid::cred::Which which, uint32_t a, uint32_t b, Cred* result);
inline constexpr uint32_t kAuthIdNone = UINT32_MAX - 100;  // Darwin KAUTH_UID_NONE / KAUTH_GID_NONE
// settid: the calling thread takes uid/gid as its identity, or goes back to the
// process's when uid is kAuthIdNone. Returns 0 or a Darwin errno.
int assume_identity(uint32_t uid, uint32_t gid);
// Whether the calling thread acts as an identity it assumed (settid), not as its process.
bool assumed_identity();
// --guest-env KEY=VALUE: added to the environment of every program spawned or exec'd that
// --only names (debugging: OS_ACTIVITY_DT_MODE=1 sends os_log to stderr, which the trap log
// shows); --system-env KEY=VALUE: added to every program's, whatever --only names (what the
// system needs to run, such as the GPU's settings). g_guest_env_all marks the second kind.
extern const char* g_guest_env[16];
extern bool g_guest_env_all[16];
extern int g_nguest_env;
// Optional comma-separated executable names for cluster affinity.
extern const char* g_p_core_programs;
extern const char* g_e_core_programs;
extern bool g_sileo_enabled;  // read-only boot decision for the installer
extern bool g_tweaks_enabled;
// --refresh HZ, as the variable Core Animation reads its display's beat from (null: none):
// added to the environment of every program.
extern const char* g_panel_env;
// The persona a process runs in (kNoPersona: none, or no such process): the one it was
// spawned into, or its parent's. A process no spawn put into one is in none on the phone's
// root, as this kernel has always answered there, and in the system persona on any other
// (the watch's): its containermanagerd refuses a client that is in no persona. The one answer
// for every caller, persona(2) and the task's bank voucher alike.
inline constexpr uint32_t kNoPersona = 0xffffffffu;
inline constexpr uint32_t kSystemPersona = 99;  // PERSONA_SYSTEM_UID
uint32_t persona_of_pid(int32_t pid);
// The audit session id (au_asid_t) of this process or another (default 100000).
int32_t asid();
void set_asid(int32_t id);
int32_t asid_of_pid(int32_t pid);
// A process member or a live session port (including a right in transit).
bool audit_session_in_use(int32_t asid);
// Whether a sandbox profile has been applied to a process (at spawn, or by itself).
void set_sandboxed();
bool sandboxed(int32_t pid);
// Whether the running executable image carries a container-bypass entitlement (published at
// exec in shared process state so remote sandbox_check queries use the running image's policy
// even if the executable on disk is later replaced).
void set_sandbox_bypass(bool bypass);
bool sandbox_bypass_of_pid(int32_t pid);
// Whether the managed opt-in ElleKit tweak injector was applied to this process by ikernel.
bool tweak_injected(int32_t pid);
// Once, in the first process and after init_first: reads the daemons tweaks ask to be loaded
// into (with --tweaks; /System/Library/Caches/idroid/tweak-daemons, which fwprep writes).
void load_tweak_daemons();
// The sandbox data container path of a process (empty if uncontainerized).
bool set_container(int32_t pid, const char* path);
bool container_of_pid(int32_t pid, char* out, size_t cap);
// Directly indexed, per-Proc-locked snapshot of the calling process's own container path
// (avoids taking the global process-table lock or scanning PIDs).
bool self_container(char* out, size_t cap);
// Lock-free check for whether the calling process currently has a non-empty container.
bool has_container();
// Whether that container is one the process was given, not one only guessed from HOME or
// CFFIXED_USER_HOME at spawn: what Sandbox call 0x43 answers. No for the bootstrap's tools.
bool container_expected();
// Whether `path`, canonical, is one of the rootless bootstrap's programs and not one of its apps.
bool is_bootstrap_tool(const char* path);
// Per-task dyld_all_image_infos for SET_DYLD_IMAGES and TASK_DYLD_INFO.
bool update_dyld_info(uint64_t addr, uint64_t size);
bool dyld_info_of_pid(int32_t pid, uint64_t* addr, uint64_t* size);
// A targeted sandbox container extension takes effect only when the recipient consumes it.
void issue_container(int32_t pid, const char* path);
// True if it is the process's own container now (or it has none); false if it keeps another.
bool consume_container(const char* path);
// Another process's credentials (false: no such process).
bool cred_of_pid(int32_t pid, Cred* out);
// RUSAGE_CHILDREN: the usage of the guest children this process's wait4 collected (Linux
// layout). ikernel's own helper processes are not among them.
void children_usage(struct rusage* out);
// What sysctl's KERN_PROC reports of a process, read at once (false: no such process).
// An exited one stays in the table until its parent reaps it.
struct Info {
  int32_t pid;
  char comm[17];  // the executable's name (p_comm)
  int32_t ppid;
  int32_t pgid;
  Cred cred;
  bool exited;
};
bool info_of_pid(int32_t pid, Info* out);
// KERN_PROC's list: each process that matches a selection (filter_pids' types: 1 all, 2 a
// process group, 4 an effective uid, 5 a real uid), unreaped ones included, selected and read
// under one hold of the table lock, so what is given is what was selected. Returns how many
// (at most cap).
int procs_matching(int type, uint32_t arg, Info* out, int cap);
// A process's task role, set by RunningBoard (PRIO_DARWIN_ROLE) and read by task_policy_get.
trap::Sys set_darwin_role(int32_t pid, int32_t darwin_role);
trap::Sys get_darwin_role(int32_t pid);
bool task_role_of_pid(int32_t pid, int32_t* role);
bool set_task_role_of_pid(int32_t pid, int32_t role);
struct TaskSuppressionPolicy {
  int32_t active;
  int32_t lowpri_cpu;
  int32_t timer_throttle;
  int32_t disk_throttle;
  int32_t throughput_qos;
  int32_t suppressed_cpu;
  int32_t background_sockets;
};
bool task_suppression_of_pid(int32_t pid, TaskSuppressionPolicy* out);
bool set_task_suppression_of_pid(int32_t pid, const TaskSuppressionPolicy& policy);
trap::Sys suspend_resume(int32_t pid, bool suspend);
trap::Sys pid_suspend_resume(int32_t pid, bool suspend);
// task_suspend/task_resume on a task port (MIG), by task index.
int task_suspend_resume(int task, bool suspend);

int darwin_signal_to_linux(int sig);
int linux_signal_to_darwin(int sig);

}  // namespace idroid::proc
