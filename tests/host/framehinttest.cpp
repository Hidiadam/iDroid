// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of the frame hint's timing, thread selection and fallback on service refusal.
//   scripts/test-host.sh
#include <pthread.h>

#include <algorithm>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "../../gpu/host/frame_hint.hpp"

static int failures;

static void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

namespace {

// What the test's hint service is: its cap, the sessions it takes, and this process's threads.
struct Fake {
  std::vector<int32_t> threads;
  std::vector<int32_t> workers;  // the library's background threads among them
  std::vector<int32_t> window;   // the library's window thread among them
  std::vector<int32_t> frame;    // the core translation/display threads among them
  std::vector<int32_t> vgpu;     // the frame-critical vGPU control/queue/lane/surface threads
  int32_t self = 0;
  int64_t now = 0;
  int cap = 0;                                        // 0: no advertised limit
  int64_t rate = 16666666;                            // the preferred update rate (-1: no HAL)
  size_t refuse_above = static_cast<size_t>(-1);      // sessions over more threads are refused
  int32_t refuse_tid = 0;                             // if present in tids, refuse create/setThreads
  bool drop_refused_tid_on_next_scan = false;         // remove refuse_tid after first refusal
  int creates = 0, sets = 0, closes = 0, scans = 0;
  std::vector<int64_t> targets, reports;
  struct WorkloadIncrease {
    bool cpu;
    bool gpu;
    std::string name;
  };
  std::vector<WorkloadIncrease> workload_increases;
  std::vector<size_t> asked;                        // each session's threads, as asked for
  std::vector<std::vector<int32_t>> made;           // each create attempt
  std::vector<int64_t> made_targets;                // target passed to each create attempt
  std::vector<std::vector<int32_t>> set_to;         // each setThreads'
  std::vector<std::string> log;
  std::map<int32_t, std::string> guests;  // iOS's threads that stand, by id, with their names
  bool refuse_guests = false;             // a session with any of them in it is refused
  int guest_reads = 0;                    // names of iOS's threads read
  std::map<int32_t, uint64_t> runtime;
  std::vector<int32_t> runtime_reads;
};

Fake* g;

std::vector<int32_t> seam_threads() { ++g->scans; return g->threads; }
int64_t seam_now() { return g->now; }
int32_t seam_self() { return g->self; }
FrameHint::ThreadKind seam_thread_kind(int32_t tid) {
  for (int32_t window : g->window)
    if (window == tid) return FrameHint::ThreadKind::kWindow;
  for (int32_t frame : g->frame)
    if (frame == tid) return FrameHint::ThreadKind::kFrame;
  for (int32_t vgpu : g->vgpu)
    if (vgpu == tid) return FrameHint::ThreadKind::kVgpu;
  for (int32_t worker : g->workers)
    if (worker == tid) return FrameHint::ThreadKind::kLibrary;
  return FrameHint::ThreadKind::kHost;
}
bool has_refused_tid(const int32_t* tids, size_t size) {
  for (size_t i = 0; i < size; ++i)
    if (g->refuse_guests && g->guests.count(tids[i])) return true;
  if (!g->refuse_tid) return false;
  for (size_t i = 0; i < size; ++i)
    if (tids[i] == g->refuse_tid) return true;
  return false;
}
bool seam_runtime(int32_t tid, uint64_t* ns, int*) {
  g->runtime_reads.push_back(tid);
  auto it = g->runtime.find(tid);
  if (it == g->runtime.end()) return false;
  *ns = it->second;
  return true;
}
bool seam_guest_comm(int32_t tid, char (&comm)[64]) {
  ++g->guest_reads;
  auto it = g->guests.find(tid);
  if (it == g->guests.end()) return false;
  snprintf(comm, sizeof comm, "%s\n", it->second.c_str());
  return true;
}
void* seam_create(void*, const int32_t* tids, size_t size, int64_t target) {
  ++g->creates;
  g->asked.push_back(size);
  g->made.emplace_back(tids, tids + size);
  g->made_targets.push_back(target);
  if (has_refused_tid(tids, size)) {
    if (g->drop_refused_tid_on_next_scan) {
      g->threads.erase(std::remove(g->threads.begin(), g->threads.end(), g->refuse_tid),
                       g->threads.end());
      g->drop_refused_tid_on_next_scan = false;
    }
    return nullptr;
  }
  return size > g->refuse_above ? nullptr : static_cast<void*>(g);
}
int seam_update_target(void*, int64_t target) { g->targets.push_back(target); return 0; }
int seam_report(void*, int64_t actual) { g->reports.push_back(actual); return 0; }
void seam_close(void*) { ++g->closes; }
int seam_set_threads(void*, const pid_t* tids, size_t size) {
  ++g->sets;
  g->set_to.emplace_back(tids, tids + size);
  if (has_refused_tid(tids, size)) {
    if (g->drop_refused_tid_on_next_scan) {
      g->threads.erase(std::remove(g->threads.begin(), g->threads.end(), g->refuse_tid),
                       g->threads.end());
      g->drop_refused_tid_on_next_scan = false;
    }
    return -1;
  }
  return size > g->refuse_above ? -1 : 0;
}
int seam_max_threads(void*) { return g->cap; }
int seam_notify_workload_increase(void*, bool cpu, bool gpu, const char* name) {
  g->workload_increases.push_back({cpu, gpu, name ? name : ""});
  return 0;
}
int64_t seam_preferred_rate(void*) { return g->rate; }

void seam_say(const char* fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  g->log.push_back(line);
}

FrameHint::Seams test_seams() {
  FrameHint::Seams seams;
  seams.threads = seam_threads;
  seams.now = seam_now;
  seams.self = seam_self;
  seams.thread_kind = seam_thread_kind;
  seams.guest_comm = seam_guest_comm;
  seams.create = seam_create;
  seams.update_target = seam_update_target;
  seams.report = seam_report;
  seams.close = seam_close;
  seams.set_threads = seam_set_threads;
  seams.max_threads = seam_max_threads;
  seams.notify_workload_increase = seam_notify_workload_increase;
  seams.preferred_rate = seam_preferred_rate;
  return seams;
}

size_t logged(const char* text) {
  size_t n = 0;
  for (const std::string& line : g->log)
    if (line.find(text) != std::string::npos) ++n;
  return n;
}

// A second of a frame stream: a 5 ms frame against 120 Hz's target.
void second(FrameHint& hint) {
  g->now += 1000000000;
  hint.report(5000000, 8333333);
}

void test_frame_policy() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102, 103};
  fake.cap = 1;
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.report(5000000, 8000000);
  check(fake.asked == std::vector<size_t>({3}), "ordinary session takes all threads despite a smaller graphics cap");
  fake.now = 250000000;
  hint.report(4000000, 8000000);
  fake.now += 250000001;
  hint.report(3000000, 8000000);
  fake.now += 10000000;
  hint.report(3000000, 16000000);
  check(fake.targets == std::vector<int64_t>({6000000, 12000000}), "target follows 75% of the frame period");
  check(fake.reports == std::vector<int64_t>({5000000, 4000000, 12000000, 3000000}),
        "only the first frame after more than 250 ms idle gets a boost");
  fake.now = 1999999999;
  hint.report(5000000, 16000000);
  check(fake.scans == 1 && logged("longest 5.0") == 1, "scan immediately and log measured frame times");
  fake.now++;
  hint.report(5000000, 16000000);
  check(fake.scans == 2 && fake.sets == 0, "refresh at two seconds with no change to the session");
}

void test_reporter_moves() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102, 103, 104, 105};
  fake.window = {105};
  fake.self = 101;
  fake.refuse_above = fake.cap = 3;
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  fake.self = 104;
  second(hint);
  check(fake.sets == 0, "a reporter handoff respects the scan interval");
  second(hint);
  check(fake.sets == 1 && fake.set_to.back() == std::vector<int32_t>({104, 105, 101}),
        "a different reporter joins the capped set without changing the process roster");
  fake.refuse_above = 0;
  fake.self = 103;
  for (int i = 0; i < 6; ++i) second(hint);
  check(fake.sets == 2 && fake.closes == 0 && fake.reports.size() == 9,
        "a refused reporter update keeps reporting without retrying every scan");
}

void test_reporter_after_worker_rename() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102, 103, 104};
  fake.self = 101;
  fake.refuse_above = fake.cap = 3;
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  fake.workers = {102};
  fake.self = 104;
  second(hint);
  second(hint);
  check(fake.sets == 1 && fake.set_to.back() == std::vector<int32_t>({104, 101, 103}),
        "renaming a selected worker allows an equal-sized reporter handoff");
}

void test_cap_after_refusal() {
  Fake fake;
  g = &fake;
  fake.self = 130;
  fake.cap = 5;
  fake.refuse_above = 5;
  for (int32_t tid = 101; tid <= 146; ++tid) fake.threads.push_back(tid);
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({31, 5}),
        "try the advertised five after 31 of the 46 were refused");
  check(fake.made.size() == 2 && fake.made[1].size() == 5 && fake.made[1][0] == 130,
        "and takes the thread reporting the frame first");
  check(logged("refused") == 0, "no final refusal");
}

void test_thread_cap() {
  Fake fake;
  g = &fake;
  fake.self = 130;
  for (int32_t tid = 101; tid <= 145; ++tid) fake.threads.push_back(tid);  // 45 threads, none refused
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({31}), "never more than 31 ids are handed over");
  check(fake.made[0].size() == 31 && fake.made[0][0] == 130 && fake.made[0].back() == 131,
        "over the cap, the preferred threads truncated: the reporter's first, then the host's in order");
  check(logged("takes 31 of the 45 threads") == 1, "one line for the truncated session");
  for (int32_t tid = 146; tid <= 150; ++tid) fake.threads.push_back(tid);
  second(hint);
  second(hint);
  check(fake.sets == 0, "new background workers outside the cap do not renew the session");
  fake.window.push_back(150);
  fake.threads.push_back(151);
  second(hint);
  second(hint);
  check(fake.sets == 1 && fake.set_to[0].size() == 31 && fake.set_to[0][1] == 150,
        "a new window thread enters the capped session");

  // Exactly 32 eligible threads must also truncate to 31 (MediaTek PowerHAL rejects 32).
  Fake exact32;
  g = &exact32;
  exact32.self = 132;
  for (int32_t tid = 101; tid <= 132; ++tid) exact32.threads.push_back(tid);
  FrameHint exact32_hint(seam_say, test_seams(), &exact32);
  second(exact32_hint);
  check(exact32.asked == std::vector<size_t>({31}) && exact32.made[0].size() == 31 &&
            exact32.made[0][0] == 132,
        "32 eligible threads truncate to 31 with the reporter first");
}

void test_placement_snapshot() {
  Fake fake;
  g = &fake;
  fake.self = 10;
  fake.threads = {10, 11};
  FrameHint hint(seam_say, test_seams(), &fake);
  auto frame = [&] { hint.report(4000000, 8000000, true, true); };
  frame();
  fake.now += 1000000000;
  hint.offer_threads({{12, "worker"}, {10, "reporter"}});
  fake.now += 1100000000;
  frame();
  check(fake.scans == 1 && fake.sets == 0 && fake.reports.size() == 2,
        "resume reports immediately without a stale snapshot or a second scan");
  std::vector<FrameHint::Thread> workers;
  for (int tid = 50; tid >= 10; --tid)
    workers.push_back({tid, tid == 49 ? "reims-vgpu.wind" : "host"});
  hint.offer_threads(workers);
  frame();
  check(fake.scans == 1 && fake.sets == 1 && fake.set_to[0].size() == 31 &&
        fake.set_to[0][0] == 10 && fake.set_to[0][1] == 49 && fake.set_to[0][2] == 11,
        "a placement snapshot supplies the names and sorted IDs while keeping the reporter first");
  hint.offer_threads({{10, "reporter"}});
  frame();
  check(fake.sets == 1, "a new scan does not shorten the two second refresh interval");
  fake.now += 2000000000;
  hint.offer_threads({{10, "reporter"}, {70, "rvg-compile-1"}});
  frame();
  check(fake.scans == 1 && fake.sets == 2 && fake.set_to.back() == std::vector<int32_t>{10},
        "a fresh snapshot retires workers without re-reading proc");
}

void test_refused_then_smaller() {
  Fake fake;
  g = &fake;
  fake.refuse_above = 5;
  for (int32_t tid = 101; tid <= 110; ++tid) fake.threads.push_back(tid);
  auto seams = test_seams();
  seams.max_threads = nullptr;
  FrameHint hint(seam_say, seams, &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({10, 5}), "10 threads were refused and 5 taken");
  check(fake.made.size() == 2 && fake.made[1] == std::vector<int32_t>({101, 102, 103, 104, 105}),
        "the session's 5 are the first of the set");
  check(logged("was refused") == 0, "a refusal that was recovered from is not a line of its own");
  check(logged("takes 5 of the 10 threads") == 1, "one line for the session that was taken");
}

void test_no_retry_while_threads_stand() {
  Fake fake;
  g = &fake;
  fake.refuse_above = 5;
  for (int32_t tid = 101; tid <= 110; ++tid) fake.threads.push_back(tid);
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  const int creates = fake.creates;
  for (int i = 0; i < 20; ++i) second(hint);
  check(fake.creates == creates && fake.sets == 0, "the session is not asked for again");
  check(logged("takes 5 of the 10 threads") == 1, "and no line is written again");
}

void test_all_refused_is_not_retried() {
  Fake fake;
  g = &fake;
  fake.refuse_above = 0;
  for (int32_t tid = 101; tid <= 110; ++tid) fake.threads.push_back(tid);
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({10, 5, 3, 2, 1}), "down to one thread, then nothing");
  for (int i = 0; i < 20; ++i) second(hint);
  check(fake.creates == 5, "no session is asked for again while the threads stand");
  check(logged("was refused") == 1, "one refusal line");
  fake.threads.push_back(111);
  second(hint);
  check(fake.scans == 12 && fake.creates == 5, "a refusal also respects the two-second scan interval");
  second(hint);
  check(fake.creates == 10 && fake.asked.size() == 10 && fake.asked[5] == 11,
        "a changed set asks once more, from its size down");
  check(logged("was refused") == 1, "still one refusal line");
}

// A Galaxy S21 Ultra's service: no HAL, every session refused.
void test_no_hal_is_not_retried() {
  Fake fake;
  g = &fake;
  fake.rate = -1;
  fake.refuse_above = 0;
  for (int32_t tid = 101; tid <= 140; ++tid) fake.threads.push_back(tid);
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({31, 16, 8, 4, 2, 1}), "without a HAL, down to one thread once");
  check(logged("has no hint sessions") == 1 && logged("was refused") == 0, "one line naming the HAL");
  fake.threads.push_back(141);
  for (int i = 0; i < 10; ++i) second(hint);
  check(fake.creates == 6 && fake.scans == 2 && fake.reports.empty(),
        "and nothing more: no scan, no session, no report, even when the threads change");
}

// A negative rate alone does not stop a service that takes the session.
void test_no_rate_but_session_taken() {
  Fake fake;
  g = &fake;
  fake.rate = -1;
  fake.refuse_above = 5;
  for (int32_t tid = 101; tid <= 110; ++tid) fake.threads.push_back(tid);
  auto seams = test_seams();
  seams.max_threads = nullptr;
  FrameHint hint(seam_say, seams, &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({10, 5}) && fake.reports.size() == 1,
        "a negative rate still halves a refusal, and the smaller session is used");
  check(logged("has no hint sessions") == 0, "with no line naming the HAL");
  Fake taken;
  g = &taken;
  taken.rate = -1;
  for (int32_t tid = 101; tid <= 103; ++tid) taken.threads.push_back(tid);
  FrameHint other(seam_say, test_seams(), &taken);
  second(other);
  check(taken.creates == 1 && taken.reports.size() == 1 && logged("has no hint sessions") == 0,
        "a session taken despite a negative rate is used as usual");
}

void test_growth_after_a_session() {
  Fake fake;
  g = &fake;
  fake.cap = 5;
  fake.refuse_above = 5;
  fake.workers = {201, 202, 203, 301};
  fake.threads = {101, 102, 103, 201, 202, 203, 301};
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.made.size() == 1 && fake.made[0] == std::vector<int32_t>({101, 102, 103}),
        "library workers are excluded even when total threads are under the cap");
  fake.threads = {101, 102, 103, 104, 105, 106, 201, 202, 203, 301};
  second(hint);
  second(hint);
  check(fake.creates == 1 && fake.closes == 0, "the session is changed in place");
  check(fake.sets == 2 && fake.set_to[0] == std::vector<int32_t>({101, 102, 103, 104, 105, 106}) &&
            fake.set_to[1] == std::vector<int32_t>({101, 102, 103, 104, 105}),
        "and grows in place with non-library threads while respecting the cap");
  fake.refuse_above = 10;
  fake.threads.push_back(107);
  second(hint);
  second(hint);
  check(fake.sets == 3 &&
            fake.set_to.back() == std::vector<int32_t>({101, 102, 103, 104, 105, 106, 107}),
        "a changed set can grow past the old fallback without adding workers");
}

void test_recreate_without_set_threads() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102, 103, 104, 105, 106};
  fake.cap = 4;
  fake.refuse_above = 2;
  auto seams = test_seams();
  seams.set_threads = nullptr;
  FrameHint hint(seam_say, seams, &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({6, 4, 2}), "keep shrinking if the advertised count also fails");
  fake.threads.push_back(107);
  fake.refuse_above = 7;
  second(hint);
  second(hint);
  check(fake.closes == 1 && fake.sets == 0 && fake.made.back() == fake.threads,
        "without setThreads, recreate with the new full set");
}

void test_frame_threads_prioritized() {
  Fake fake;
  g = &fake;
  fake.self = 950;
  fake.cap = 5;
  fake.refuse_above = 5;
  fake.workers = {901, 902, 903, 904};  // the library's background (compile) threads
  fake.window = {915};                  // reims-vgpu.wind, last in TID order
  fake.frame = {911, 912, 913, 914};    // m2v-submit, m2v-complete, gpu-service, display-link
  fake.vgpu = {50, 51, 52};             // early-TID rvg-control, rvg-queue-, rvg-lane- threads
  fake.threads = {50, 51, 52, 950, 901, 911, 101, 902, 912, 102, 903, 913, 103, 904, 914, 104, 105, 915, 106};
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.asked == std::vector<size_t>({15, 5}),
        "a capped hint session excludes kLibrary workers first and falls back to five threads");
  check(fake.made.size() == 2 &&
            fake.made[1] == std::vector<int32_t>({950, 915, 911, 912, 913}),
        "the window thread is taken ahead of core frame threads, and early vGPU threads do not displace kFrame");
}

void test_vgpu_threads_above_host_and_workers() {
  Fake fake;
  g = &fake;
  fake.self = 950;
  fake.cap = 6;
  fake.refuse_above = 6;
  fake.workers = {901, 902};
  fake.window = {915};
  fake.frame = {911, 912};
  fake.vgpu = {801, 802, 803};
  fake.threads = {101, 102, 801, 802, 803, 901, 902, 911, 912, 915, 950};
  FrameHint hint(seam_say, test_seams(), &fake);
  second(hint);
  check(fake.made.size() == 2 &&
            fake.made[1] == std::vector<int32_t>({950, 915, 911, 912, 801, 802}),
        "kVgpu threads sit below kFrame and ahead of host and background library threads");
}

void test_sparse_resume() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102};
  FrameHint hint(seam_say, test_seams(), &fake);
  auto frame = [&](int gap_ms, int work_ms = 3) {
    fake.now += gap_ms * 1000000LL;
    hint.report(work_ms * 1000000LL, 8000000);
  };
  frame(0);
  for (int gap : {82, 115, 99, 99, 82}) frame(gap);
  check(fake.workload_increases.empty() && fake.reports.back() == 3000000,
        "idle Home Screen updates keep their measured duration");
  frame(33);
  check(fake.workload_increases.size() == 1 && fake.reports.back() == 12000000,
        "the first animation frame after sparse updates gets the resume hint");
  frame(16);
  frame(8);
  check(fake.workload_increases.size() == 1 && fake.reports.back() == 3000000,
        "ongoing animation does not repeat the hint");
  for (int i = 0; i < 4; ++i) frame(90, 80);
  frame(16);
  check(fake.workload_increases.size() == 1, "expensive frames do not count as idle time");
  frame(100);
  frame(100);
  frame(16);
  check(fake.workload_increases.size() == 1, "a short slowdown does not count as idle");
  for (int i = 0; i < 4; ++i) frame(100);
  frame(300);
  frame(16);
  check(fake.workload_increases.size() == 2, "a full idle gap consumes the sparse run");
}

void test_workload_increase_on_idle_resume() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102};
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.report(4000000, 8000000);
  fake.now += 250000000;
  hint.report(4000000, 8000000);
  check(fake.workload_increases.empty(), "no workload increase notification at or under idle gap threshold");
  fake.now += 250000001;
  hint.report(3000000, 8000000);
  check(fake.workload_increases.size() == 1 && fake.workload_increases[0].cpu &&
            fake.workload_increases[0].gpu,
        "idle resume notifies CPU and GPU workload increase");
  fake.now += 10000000;
  hint.report(3000000, 8000000);
  check(fake.workload_increases.size() == 1, "active follow-up frames do not repeat workload increase");

  Fake legacy;
  g = &legacy;
  legacy.threads = {101, 102};
  auto seams = test_seams();
  seams.notify_workload_increase = nullptr;
  FrameHint legacy_hint(seam_say, seams, &legacy);
  legacy_hint.report(4000000, 8000000);
  legacy.now += 250000001;
  legacy_hint.report(3000000, 8000000);
  check(legacy.reports == std::vector<int64_t>({4000000, 12000000}),
        "without API 36 workload increase, idle resume still keeps boosted duration fallback");
}

// Exercise the real /proc name reader. An ordinary host thread precedes the
// decoder helper in the list, but only one slot is left after the reporting thread.
void test_decoder_name() {
  Fake fake;
  g = &fake;
  const auto decoder = static_cast<int32_t>(syscall(SYS_gettid));
  fake.self = 10000001;
  fake.threads = {fake.self, 10000002, decoder};
  fake.refuse_above = 2;
  auto seams = test_seams();
  seams.thread_kind = nullptr;
  FrameHint hint(seam_say, seams, &fake);
  char saved[16] = {};
  pthread_getname_np(pthread_self(), saved, sizeof saved);
  pthread_setname_np(pthread_self(), "rvg-helper");
  second(hint);
  pthread_setname_np(pthread_self(), saved);
  check(fake.made.size() == 2 && fake.made.back() == std::vector<int32_t>({fake.self, decoder}),
        "a command buffer decoder helper precedes ordinary host threads");
}

void test_timeout_samples() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102};
  fake.now = 5000000000;
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.report(5000000, 8000000);
  fake.now += 50000000;
  hint.report(50000000, 8000000, false);
  check(fake.reports == std::vector<int64_t>({5000000, 50000000}),
        "a timed-out present still reports its elapsed time to the hint service");
  fake.now += 950000000;
  hint.report(6000000, 8000000);
  check(logged("2 frames in") == 1 && logged("longest 6.0") == 1 && logged("longest 50.0") == 0,
        "only confirmed draws enter swap-to-picture median and longest times");
  check(logged("1 presents timed out") == 1,
        "timed-out presents are counted separately");

  Fake only_timeouts;
  g = &only_timeouts;
  only_timeouts.threads = {101};
  only_timeouts.now = 1000000000;
  FrameHint timeout_hint(seam_say, test_seams(), &only_timeouts);
  timeout_hint.report(50000000, 8000000, false);
  only_timeouts.now += 1000000000;
  timeout_hint.report(50000000, 8000000, false);
  check(only_timeouts.reports.size() == 2 && logged("0 frames drawn") == 1 &&
            logged("2 presents timed out") == 1,
        "a second of only timeouts logs them without a swap-to-picture sample");
}

void test_library_threads_excluded_at_all_counts() {
  // <= 31 total threads: kLibrary workers never enter the session, and worker churn does not call setThreads.
  {
    Fake fake;
    g = &fake;
    fake.window = {101};
    fake.frame = {102, 103};
    fake.vgpu = {104};
    fake.workers = {201, 202, 203, 204};
    fake.threads = {101, 102, 103, 104, 201, 202, 203};
    FrameHint hint(seam_say, test_seams(), &fake);
    second(hint);
    check(fake.made.size() == 1 && fake.made[0] == std::vector<int32_t>({101, 102, 103, 104}),
          "kLibrary workers are excluded when total threads <= 31");
    fake.threads.push_back(204);
    second(hint);
    second(hint);
    check(fake.sets == 0, "spawning a kLibrary worker does not churn the ADPF session");
  }
  // > 31 total threads: kLibrary workers are excluded and 31-thread ceiling is preserved.
  {
    Fake fake;
    g = &fake;
    fake.self = 500;
    for (int32_t tid = 101; tid <= 135; ++tid) fake.threads.push_back(tid);
    for (int32_t tid = 201; tid <= 208; ++tid) {
      fake.workers.push_back(tid);
      fake.threads.push_back(tid);
    }
    fake.threads.push_back(500);
    FrameHint hint(seam_say, test_seams(), &fake);
    second(hint);
    bool has_worker = false;
    if (!fake.made.empty()) {
      for (int32_t tid : fake.made[0])
        if (tid >= 201 && tid <= 208) has_worker = true;
    }
    check(fake.made.size() == 1 && fake.made[0].size() == 31 && !has_worker,
          "over 31 threads, session preserves the 31-thread cap and excludes all kLibrary workers");
  }
}

void test_live_tid_retry_on_transient_exit() {
  // On create: a transient exited TID causes EINVAL, live refresh drops it and succeeds without shrinking.
  {
    Fake fake;
    g = &fake;
    fake.cap = 5;
    fake.refuse_tid = 999;
    fake.drop_refused_tid_on_next_scan = true;
    fake.threads = {101, 102, 103, 104, 105, 106, 107, 108, 109, 999};
    FrameHint hint(seam_say, test_seams(), &fake);
    second(hint);
    check(fake.asked == std::vector<size_t>({10, 9}),
          "transient exited TID triggers one live-TID refresh and retries without shrinking");
    check(fake.made.size() == 2 &&
              fake.made[1] == std::vector<int32_t>({101, 102, 103, 104, 105, 106, 107, 108, 109}),
          "retried session keeps all nine live threads");
    check(logged("was refused") == 0, "recovered transient-TID refusal is not logged as a refusal");
  }
  // On setThreads: same recovery without shrinking an existing session.
  {
    Fake fake;
    g = &fake;
    fake.cap = 5;
    fake.threads = {101, 102, 103, 104, 105, 106};
    FrameHint hint(seam_say, test_seams(), &fake);
    second(hint);
    fake.refuse_tid = 888;
    fake.drop_refused_tid_on_next_scan = true;
    fake.threads = {101, 102, 103, 104, 105, 106, 107, 888};
    second(hint);
    second(hint);
    check(fake.sets == 2 &&
              fake.set_to.back() == std::vector<int32_t>({101, 102, 103, 104, 105, 106, 107}),
          "setThreads failure from a transient exited TID recovers via live-TID retry without shrinking");
  }
}

void test_concurrent_rename_during_adpf_selection() {
  static int calls = 0;
  calls = 0;
  Fake fake;
  g = &fake;
  // 33 threads initially qualify (> kMaxSessionThreads = 31), triggering preferred() ranking.
  // If thread_kind were called twice, threads 1001..1005 would flip to kLibrary on the second pass
  // and shrink ranked below 31. Single-pass classification keeps 31 valid entries.
  for (int i = 0; i < 33; ++i) fake.threads.push_back(1000 + i);
  auto seams = test_seams();
  seams.thread_kind = [](int32_t tid) {
    ++calls;
    if (calls > 33 && tid >= 1001 && tid <= 1005) return FrameHint::ThreadKind::kLibrary;
    return FrameHint::ThreadKind::kHost;
  };
  FrameHint hint(seam_say, seams, &fake);
  second(hint);
  check(calls == 33, "thread_kind is queried once per thread per scan");
  check(fake.asked.size() == 1 && fake.asked[0] == 31 && fake.made[0].size() == 31,
        "ADPF session count matches ranked threads with no out-of-bounds read");
}

constexpr int64_t kGuestWorkTestPeriodNs = 1000000000 / 144;

void test_guest_work() {
  constexpr int64_t ms = 1000000, period = kGuestWorkTestPeriodNs;
  uint64_t ns = 0;
  auto parse = [&](const std::string& text) {
    return GuestWork::parse_runtime(text.data(), text.size(), &ns);
  };
  check(parse("12345678901 987654 10\n") && ns == 12345678901ULL &&
            parse("0 123 456\n") && ns == 0,
        "schedstat counts only the first field, in nanoseconds");
  check(!parse("") && !parse("123") && !parse("1x 0 0") && !parse("-1 0 0") &&
            !parse("18446744073709551616 0 0"),
        "a missing, truncated, signed or overflowing runtime is unavailable");
  Fake fake;
  g = &fake;
  fake.threads = {101, 102};
  fake.guests = {{500, "SpringBoard"}, {501, "backboardd"}, {502, "AppA"}, {503, "AppB"}};
  auto seams = test_seams();
  seams.guest_runtime = seam_runtime;
  FrameHint hint(seam_say, seams, &fake);
  for (int id : {500, 501, 502, 503}) hint.add_guest(id, id == 501);
  auto frame = [&](int64_t elapsed, int64_t cpu, bool drawn = true, int64_t p = kGuestWorkTestPeriodNs) {
    fake.now += elapsed;
    fake.runtime[502] += cpu;
    fake.runtime[503] += ms / 3;
    hint.report(700000, p, drawn);
    return fake.reports.back();
  };
  bool bounded = true;
  for (int i = 0; i < 80; ++i) {
    const size_t reads = fake.runtime_reads.size();
    frame(2 * period, 8 * ms);
    bounded &= fake.runtime_reads.size() - reads <= 2 &&
               fake.reports[fake.reports.size() - 2] == 700000;
  }
  check(bounded && fake.reports.back() == 8 * ms && logged("guest work:") == 1,
        "app CPU time raises only the guest report, reading at most two counters per picture");
  check(std::all_of(fake.runtime_reads.begin(), fake.runtime_reads.end(),
                    [](int32_t tid) { return tid == 502 || tid == 503; }),
        "neither the compositor nor the shell contributes app CPU time");
  check(frame(period, 300000) == 700000 && frame(3 * period, 12 * ms) == 12 * ms,
        "non-overlapping reports use the larger measurement without adding them");
  check(frame(2 * period, 7 * ms, false) == 700000 &&
            frame(5 * period, 21 * ms) == 700000 &&
            frame(2 * period, 20 * ms) == 700000,
        "failed copies, gaps and impossible deltas keep the original report");
  check(frame(2 * period, 7 * ms, true, 8333333) == 700000 &&
            frame(2 * period, 7 * ms, true, 8333333) == 7 * ms,
        "changing refresh needs a new pair of readings");
  fake.runtime.erase(502);
  fake.now += 2 * period;
  hint.report(700000, 8333333);
  check(fake.reports.back() == 700000 && frame(2 * period, 7 * ms, true, 8333333) == 700000,
        "missing and restarted counters cannot account for a prior interval");
  for (int i = 0; i < 90; ++i) frame(2 * period, 7 * ms, true, 8333333);
  check(fake.reports.back() == 7 * ms, "a recovered counter can supply a fresh interval");
  fake.guests[502] = "Replacement";
  hint.add_guest(502);
  check(frame(2 * period, 7 * ms, true, 8333333) == 700000, "a reused id loses its old CPU history");

  Fake capped;
  g = &capped;
  capped.threads = {101};
  capped.guests = {{510, "App"}, {511, "Compositor"}};
  capped.refuse_above = 1;
  FrameHint narrow(seam_say, seams, &capped);
  narrow.add_guest(510);
  narrow.add_guest(511, true);
  for (int i = 0; i < 100; ++i) {
    capped.now += 2 * period;
    narrow.report(ms, period);
  }
  check(capped.runtime_reads.empty() && capped.reports.back() == ms,
        "a thread outside the accepted session is never sampled");

  GuestWork selection;
  selection.members({520, 521});
  int64_t clock = 0;
  auto sample = [&](int64_t a, int64_t b) {
    capped.runtime[520] += a;
    capped.runtime[521] += b;
    clock += 2 * period;
    return selection.sample(clock, period, seam_runtime);
  };
  for (int i = 0; i < 90; ++i) sample(8 * ms, 2 * ms);
  check(sample(8 * ms, 2 * ms) == 8 * ms, "measure only the busiest main thread");
  for (int i = 0; i < 90; ++i) sample(0, 6 * ms);
  check(sample(0, 6 * ms) == 6 * ms, "an active app takes over from an idle one");
  selection.members({520});
  check(sample(0, 6 * ms) == 0, "a removed thread cannot keep a workload estimate alive");
  selection.members({});
  check(sample(0, 6 * ms) == 0, "an empty accepted list needs no counters");

  GuestWork unavailable;
  unavailable.members({530});
  capped.runtime_reads.clear();
  for (int i = 0; i < 144; ++i) {
    if (i < 100) capped.runtime[530] += 4 * ms;
    else capped.runtime.erase(530);
    unavailable.sample(i * period, period, seam_runtime);
    if (i == 100) capped.runtime_reads.clear();
  }
  check(capped.runtime_reads.size() <= 1, "a vanished active thread is not probed every frame");
}

void test_guest_work_scan() {
  constexpr int64_t ms = 1000000;
  Fake fake;
  g = &fake;
  fake.threads = {101};
  auto seams = test_seams();
  seams.guest_runtime = seam_runtime;
  FrameHint hint(seam_say, seams, &fake);
  fake.guests = {{500, "SpringBoard"}, {501, "backboardd"}};
  hint.add_guest(500);
  hint.add_guest(501, true);
  for (int tid = 502; tid <= 531; ++tid) {
    fake.guests[tid] = "App";
    fake.runtime[tid] = 0;
    hint.add_guest(tid);
  }
  // The roster refreshes every 48 reports (2.016 s), but a round takes 30
  // (1.26 s). Restarting at the first app would always age out the last.
  bool tracked = true;
  for (int i = 0; i < 192; ++i) {
    fake.now += 42 * ms;
    fake.runtime[531] += 21 * ms;
    hint.report(ms, 1000000000 / 60);
    if (i >= 60) tracked &= fake.reports.back() == 21 * ms;
  }
  check(tracked, "periodic roster refreshes keep sampling the busy last app at low frame rates");

  fake.runtime_reads.clear();
  GuestWork scan;
  scan.members({502, 503, 504, 505});
  scan.sample(0, 10 * ms, seam_runtime);
  scan.members({506, 502, 503, 504, 505});
  scan.sample(10 * ms, 10 * ms, seam_runtime);
  scan.members({506, 502, 503, 505});
  scan.sample(20 * ms, 10 * ms, seam_runtime);
  check(fake.runtime_reads == std::vector<int32_t>({502, 503, 505}),
        "a changed roster continues at the next surviving app");
}

void test_guest_session() {
  Fake fake;
  g = &fake;
  fake.threads = {101, 102};
  fake.guests = {{500, "SpringBoard"}, {501, "backboardd"}};
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.add_guest(500);
  hint.add_guest(501);
  hint.add_guest(777);  // no such thread
  hint.report(5000000, 8000000);
  check(fake.made.size() == 2 && fake.made[0] == std::vector<int32_t>({101, 102}) &&
            fake.made[1] == std::vector<int32_t>({500, 501}),
        "iOS's threads get a session of their own beside the host's");
  check(fake.reports == std::vector<int64_t>({5000000, 5000000}), "each frame is reported to both sessions");
  check(fake.targets == std::vector<int64_t>({6000000, 6000000}), "both sessions take the frame's target");

  fake.guests.erase(500);
  fake.now += 1000000000;
  hint.report(5000000, 8000000);
  check(fake.sets == 0, "a guest thread's end waits for the two-second scan");
  fake.now += 1000000000;
  hint.report(5000000, 8000000);
  check(fake.set_to.size() == 1 && fake.set_to[0] == std::vector<int32_t>({501}),
        "a guest thread that ended leaves the session");

  fake.guests[501] = "SpringBoard";  // the id is another thread's now
  fake.guests[502] = "MobileSafari";
  hint.add_guest(502);
  fake.now += 10000000;
  hint.report(5000000, 8000000);
  check(fake.set_to.size() == 2 && fake.set_to[1] == std::vector<int32_t>({502}),
        "a newly named thread joins at once, a renamed id leaves");

  fake.guests.clear();
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  check(fake.closes == 1, "with none of iOS's threads left, its session closes");
}

// Where placement scans bring this process's threads, those wait, once due, for the scan's
// snapshot, frame after frame. iOS's threads keep their own two-second clock all the same: one
// that ended still leaves the guest's session, and their names are not read at every frame.
void test_guest_with_placement_scans() {
  Fake fake;
  g = &fake;
  fake.self = 10;
  fake.threads = {10, 11};
  fake.guests = {{500, "SpringBoard"}, {501, "backboardd"}};
  FrameHint hint(seam_say, test_seams(), &fake);
  auto frame = [&] { hint.report(4000000, 8000000, true, true); };
  hint.add_guest(500);
  hint.add_guest(501);
  frame();
  check(fake.scans == 1 && fake.made.size() == 2 && fake.made[1] == std::vector<int32_t>({500, 501}),
        "with placement scans iOS's threads get their session at the first frame");
  const int reads = fake.guest_reads;
  fake.guests.erase(500);
  fake.now += 2100000000;
  for (int i = 0; i < 10; ++i) {
    frame();
    fake.now += 8000000;
  }
  check(fake.scans == 1 && fake.sets == 1, "this process's threads wait for a placement scan");
  check(fake.set_to.size() == 1 && fake.set_to[0] == std::vector<int32_t>({501}),
        "a guest thread that ended leaves the session with no placement scan");
  check(fake.guest_reads - reads == 2, "iOS's threads are read once in two seconds, not at every frame");
}

void test_guest_resume_and_refusal() {
  Fake fake;
  g = &fake;
  fake.threads = {101};
  fake.guests = {{500, "a"}, {501, "b"}, {502, "c"}, {503, "d"}};
  fake.refuse_above = 1;
  FrameHint hint(seam_say, test_seams(), &fake);
  for (int32_t tid : {500, 501, 502, 503}) hint.add_guest(tid);
  hint.report(5000000, 8000000);
  check(fake.made.size() == 4 && fake.made[3] == std::vector<int32_t>({503}),
        "a refused guest session is tried with the latest named half, down to one");
  fake.now += 300000000;
  hint.report(5000000, 8000000);
  check(fake.workload_increases.size() == 2, "idle resume notifies both sessions");
}

// A session the service holds to fewer threads than iOS named still follows them: the thread it
// has ends, another is named.
void test_guest_capped_session_follows() {
  Fake fake;
  g = &fake;
  fake.threads = {101};
  fake.guests = {{500, "a"}, {501, "b"}, {502, "c"}, {503, "d"}};
  fake.refuse_above = 1;
  FrameHint hint(seam_say, test_seams(), &fake);
  for (int32_t tid : {500, 501, 502, 503}) hint.add_guest(tid);
  hint.report(5000000, 8000000);
  check(logged("a session of 1 of iOS's 4 threads") == 1, "the log tells a session of part of iOS's threads");

  fake.guests.erase(503);
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  check(fake.set_to.size() == 3 && fake.set_to[0].size() == 3 && fake.set_to[1].size() == 2 &&
            fake.set_to[2] == std::vector<int32_t>({502}),
        "when the capped session's thread ends, a refused change is tried smaller, down to one that stands");

  fake.guests[504] = "e";
  hint.add_guest(504);
  fake.now += 10000000;
  hint.report(5000000, 8000000);
  check(fake.set_to.back() == std::vector<int32_t>({504}), "a newly named thread takes the capped session's place");

  // Without setThreads (API 33) the new session is made before the old one is closed.
  Fake old;
  g = &old;
  old.threads = {101};
  old.guests = {{500, "a"}, {501, "b"}};
  old.refuse_above = 1;
  auto seams = test_seams();
  seams.set_threads = nullptr;
  FrameHint recreated(seam_say, seams, &old);
  for (int32_t tid : {500, 501}) recreated.add_guest(tid);
  recreated.report(5000000, 8000000);
  check(old.made.back() == std::vector<int32_t>({501}) && old.closes == 0, "a capped session without setThreads");
  old.guests.erase(501);
  old.now += 2000000000;
  recreated.report(5000000, 8000000);
  check(old.made.back() == std::vector<int32_t>({500}) && old.closes == 1,
        "without setThreads a thread that stands takes the ended one's place in a new session");

  // A thread the capped session left out, named the compositor's after a frame was reported:
  // the same threads stand, in another rank, and the session is the compositor's.
  for (bool set_threads : {true, false}) {
    Fake late;
    g = &late;
    late.threads = {101};
    late.guests = {{600, "WindowServer"}, {601, "a"}};
    late.refuse_above = 1;
    auto late_seams = test_seams();
    if (!set_threads) late_seams.set_threads = nullptr;
    FrameHint promoted(seam_say, late_seams, &late);
    promoted.add_guest(600);
    promoted.add_guest(601);
    promoted.report(5000000, 8000000);
    check(late.made.back() == std::vector<int32_t>({601}), "of two apps under a limit of one, the one named last has the session");
    promoted.add_guest(600, true);
    late.now += 10000000;
    promoted.report(5000000, 8000000);
    check(set_threads ? !late.set_to.empty() && late.set_to.back() == std::vector<int32_t>({600})
                      : late.made.back() == std::vector<int32_t>({600}) && late.closes == 1,
          set_threads ? "an app's thread named the compositor's after a frame takes the capped session"
                      : "as it does in a new session where there is no setThreads");
    const int creates = late.creates, sets = late.sets, closes = late.closes;
    promoted.add_guest(600, true);
    promoted.add_guest(600);
    promoted.add_guest(601);
    for (int i = 0; i < 3; ++i) {
      late.now += 2000000000;
      promoted.report(5000000, 8000000);
    }
    check(late.creates == creates && late.sets == sets && late.closes == closes,
          "and nothing is asked for when they are named again as what they are");
  }

  // Where the session takes them all, a thread named the compositor's changes nothing to ask for.
  Fake all;
  g = &all;
  all.threads = {101};
  all.guests = {{600, "WindowServer"}, {601, "a"}};
  FrameHint whole(seam_say, test_seams(), &all);
  whole.add_guest(600);
  whole.add_guest(601);
  whole.report(5000000, 8000000);
  const int creates = all.creates, sets = all.sets;
  whole.add_guest(600, true);
  all.now += 10000000;
  whole.report(5000000, 8000000);
  check(all.creates == creates && all.sets == sets && all.closes == 0,
        "a session of all of iOS's threads is not asked for again when one is named the compositor's");
}

// What the service made of iOS's threads is not asked again while the same threads stand.
void test_guest_no_retry_while_threads_stand() {
  for (bool set_threads : {true, false}) {
    Fake fake;
    g = &fake;
    fake.threads = {101};
    fake.guests = {{500, "a"}, {501, "b"}, {502, "c"}, {503, "d"}};
    fake.refuse_above = 1;
    auto seams = test_seams();
    if (!set_threads) seams.set_threads = nullptr;
    FrameHint hint(seam_say, seams, &fake);
    for (int32_t tid : {500, 501, 502, 503}) hint.add_guest(tid);
    hint.report(5000000, 8000000);
    const int creates = fake.creates, sets = fake.sets, closes = fake.closes;
    for (int i = 0; i < 3; ++i) {
      fake.now += 2000000000;
      hint.report(5000000, 8000000);
    }
    check(fake.creates == creates && fake.sets == sets && fake.closes == closes,
          set_threads ? "a session of part of iOS's threads is not asked for again while they stand"
                      : "nor closed and made again where there is no setThreads");
  }

  Fake fake;
  g = &fake;
  fake.threads = {101};
  fake.guests = {{500, "a"}, {501, "b"}, {502, "c"}};
  fake.refuse_guests = true;
  FrameHint hint(seam_say, test_seams(), &fake);
  for (int32_t tid : {500, 501, 502}) hint.add_guest(tid);
  hint.report(5000000, 8000000);
  check(fake.asked == std::vector<size_t>({1, 3, 2, 1}), "a refused session of iOS's threads is tried down to one");
  for (int i = 0; i < 3; ++i) {
    fake.now += 2000000000;
    hint.report(5000000, 8000000);
  }
  check(fake.creates == 4 && logged("iOS's 3 threads were refused") == 1,
        "a session of iOS's threads refused down to one is not asked for again while they stand");
  hint.add_guest(501);  // named again: the same threads still
  fake.now += 10000000;
  hint.report(5000000, 8000000);
  check(fake.creates == 4, "nor when one of them is named again");
  fake.guests[503] = "d";
  hint.add_guest(503);
  fake.now += 10000000;
  hint.report(5000000, 8000000);
  check(fake.creates == 7 && logged("were refused") == 1, "it is asked for again once another is named");
  fake.refuse_guests = false;
  fake.guests.erase(500);
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  check(fake.made.back() == std::vector<int32_t>({501, 502, 503}), "and when one ends");
}

// The thread that gives the compositor's swaps is named once: it keeps its place however many
// apps are named after it.
void test_guest_compositor_stays() {
  Fake fake;
  g = &fake;
  fake.threads = {101};
  fake.guests[400] = "backboardd";
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.add_guest(400, true);
  for (int32_t tid = 500; tid < 540; ++tid) {
    fake.guests[tid] = "app";
    hint.add_guest(tid);
  }
  hint.report(5000000, 8000000);
  std::vector<int32_t> want = {400};
  for (int32_t tid = 510; tid < 540; ++tid) want.push_back(tid);
  check(fake.made.size() == 2 && fake.made[1] == want,
        "of more than 31 named, the session is the compositor's thread and the 30 apps named last");

  for (int32_t tid = 515; tid < 540; ++tid) fake.guests.erase(tid);
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  want = {400};
  for (int32_t tid = 500; tid < 515; ++tid) want.push_back(tid);
  check(fake.set_to.size() == 1 && fake.set_to[0] == want,
        "as apps end, those named before them have their place again beside the compositor's");

  // Far more named than are kept: those that are gone are forgotten first, then the apps named
  // longest ago, and never the compositor's.
  for (int32_t tid = 1000; tid < 1400; ++tid) {
    fake.guests[tid] = "app";
    hint.add_guest(tid);
    if (tid < 1390) fake.guests.erase(tid);
  }
  for (int32_t tid = 500; tid < 510; ++tid) fake.guests.erase(tid);
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  want = {400, 510, 511, 512, 513, 514};
  for (int32_t tid = 1390; tid < 1400; ++tid) want.push_back(tid);
  check(fake.set_to.back() == want, "named threads that ended make room for the ones that stand");
  for (int32_t tid = 2000; tid < 2400; ++tid) {
    fake.guests[tid] = "app";
    hint.add_guest(tid);
  }
  for (int32_t tid = 2000; tid < 2400; ++tid) fake.guests.erase(tid);
  fake.now += 2000000000;
  hint.report(5000000, 8000000);
  check(fake.set_to.back() == std::vector<int32_t>({400}),
        "the compositor's thread is still there after hundreds of apps were named and ended");

  // An app's thread named again as the compositor's is the compositor's from then on.
  Fake both;
  g = &both;
  both.threads = {101};
  both.guests = {{600, "WindowServer"}, {601, "a"}, {602, "b"}};
  both.refuse_above = 1;
  FrameHint second_hint(seam_say, test_seams(), &both);
  second_hint.add_guest(600);
  second_hint.add_guest(600, true);
  second_hint.add_guest(600);
  second_hint.add_guest(601);
  second_hint.add_guest(602);
  second_hint.report(5000000, 8000000);
  check(both.made.back() == std::vector<int32_t>({600}), "under a limit the compositor's thread comes before the apps'");
}

void test_driver_and_display_reader_classification() {
  for (const char* comm :
       {"mali-event-hand", "mali-event-hand\n", "ImageReader-117", "ImageReader-117\n"}) {
    check(FrameHint::classify_comm(comm) == FrameHint::ThreadKind::kVgpu, comm);
  }
  for (const char* comm : {"rvg-event-waits", "rvg-event-waits\n", "rvg-compile-0"}) {
    check(FrameHint::classify_comm(comm) == FrameHint::ThreadKind::kLibrary, comm);
  }
  for (const char* comm :
       {"ImageReader", "mali-event", "mali-utility-wo", "mali-mem-purge", "mali-cmar-backe"}) {
    check(FrameHint::classify_comm(comm) == FrameHint::ThreadKind::kHost, comm);
  }

  // On capped devices (e.g. OnePlus CPH2651), ImageReader-* and mali-event-hand spawn before
  // m2v-submit, m2v-complete, gpu-service, and display-link. Keeping them in kVgpu prevents early
  // TIDs from evicting any of the four kFrame threads while still ranking them ahead of kHost when
  // slots allow, and rvg-event-waits stays excluded in kLibrary.
  static const std::vector<FrameHint::Thread>* comm_table = nullptr;
  const std::vector<FrameHint::Thread> entries = {
      {101, "gpu-host"},
      {102, "Binder:gpu_1"},
      {110, "ImageReader-117"},
      {115, "mali-event-hand"},
      {120, "rvg-event-waits"},
      {125, "rvg-compile-0"},
      {500, "m2v-submit"},
      {501, "m2v-complete"},
      {502, "gpu-service"},
      {503, "display-link"},
      {600, "reims-vgpu.wind"},
      {950, "reporter"},
  };
  comm_table = &entries;
  auto comm_seams = [] {
    auto seams = test_seams();
    seams.thread_kind = [](int32_t tid) {
      for (const FrameHint::Thread& entry : *comm_table)
        if (entry.tid == tid) return FrameHint::classify_comm(entry.comm.c_str());
      return FrameHint::ThreadKind::kHost;
    };
    return seams;
  };

  {
    Fake fake;
    g = &fake;
    fake.self = 950;
    fake.cap = 5;
    fake.refuse_above = 5;
    for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
    FrameHint hint(seam_say, comm_seams(), &fake);
    second(hint);
    check(fake.asked == std::vector<size_t>({10, 5}),
          "5-cap session excludes rvg-event-waits and rvg-compile-0 first and falls back to five");
    check(fake.made.size() == 2 &&
              fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502}),
          "under cap 5, early-TID ImageReader-117 and mali-event-hand stay behind m2v-submit, m2v-complete, and gpu-service");
  }

  {
    Fake fake;
    g = &fake;
    fake.self = 950;
    fake.cap = 6;
    fake.refuse_above = 6;
    for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
    FrameHint hint(seam_say, comm_seams(), &fake);
    second(hint);
    check(fake.asked == std::vector<size_t>({10, 6}),
          "6-cap session excludes kLibrary threads first and falls back to six");
    check(fake.made.size() == 2 &&
              fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502, 503}),
          "under cap 6, all four kFrame threads (m2v-submit, m2v-complete, gpu-service, display-link) stay ahead of ImageReader-117 and mali-event-hand");
  }

  {
    Fake fake;
    g = &fake;
    fake.self = 950;
    fake.cap = 8;
    fake.refuse_above = 8;
    for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
    FrameHint hint(seam_say, comm_seams(), &fake);
    second(hint);
    check(fake.made.size() == 2 &&
              fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502, 503, 110, 115}),
          "with slots past kFrame, ImageReader-117 and mali-event-hand outrank earlier kHost threads while rvg-event-waits remains excluded");
  }

  // Under the 31-thread cap with 30 sleeping rvg-queue-* daemons, ImageReader-* and
  // mali-event-hand must not lose slots to sleeping queues on initial fill or when new
  // foreground lanes arrive.
  {
    Fake fake;
    g = &fake;
    fake.self = 10;
    fake.threads = {10, 11};
    FrameHint hint(seam_say, test_seams(), &fake);
    auto has_tid = [](const std::vector<int32_t>& tids, int32_t want) {
      return std::find(tids.begin(), tids.end(), want) != tids.end();
    };
    fake.now = 1000000000;
    hint.report(5000000, 8333333, true, true);
    std::vector<FrameHint::Thread> snap = {
        {10, "display-link-rx", 4}, {11, "reims-vgpu.wind", 6}, {12, "m2v-submit", 8},
        {13, "m2v-complete", 7},    {14, "gpu-service", 5},     {15, "display-link", 3},
        {16, "rvg-control", 9},     {110, "ImageReader-117", 4}, {115, "mali-event-hand", 5},
    };
    for (int32_t tid = 200; tid < 230; ++tid)
      snap.push_back({tid, "rvg-queue-" + std::to_string(tid - 200), 10});
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
    check(fake.sets == 1 && fake.set_to.back().size() == 31 &&
              has_tid(fake.set_to.back(), 110) && has_tid(fake.set_to.back(), 115),
          "ImageReader-117 and mali-event-hand rank ahead of sleeping rvg-queue-* on 31-thread fill");
    snap.push_back({4201, "rvg-lane-0x1000", 0});
    snap.push_back({4202, "rvg-lane-0x2000", 0});
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
    check(fake.sets == 2 && fake.set_to.back().size() == 31 &&
              has_tid(fake.set_to.back(), 110) && has_tid(fake.set_to.back(), 115) &&
              has_tid(fake.set_to.back(), 4201) && has_tid(fake.set_to.back(), 4202),
          "fresh foreground lanes evict sleeping rvg-queue-* before ImageReader-117 and mali-event-hand");
  }
}

void test_parse_proc_stat() {
  std::string comm;
  uint64_t ticks = 0;
  check(FrameHint::parse_proc_stat(
            "4201 (rvg-lane-0x1000) S 100 100 100 0 -1 4194560 12 0 0 0 18 7 0 0 20 0 60 0 100\n",
            &comm, &ticks) && comm == "rvg-lane-0x1000" && ticks == 25,
        "proc stat extracts comm and utime + stime ticks");
  check(FrameHint::parse_proc_stat(
            "4202 (rvg (lane) )x() R 100 100 100 0 -1 4194560 0 0 0 0 40 2 0 0 20 0 60 0\n",
            &comm, &ticks) && comm == "rvg (lane) )x(" && ticks == 42,
        "proc stat handles spaces and parentheses inside comm via strrchr");
  check(FrameHint::parse_proc_stat("9 (x) S 1 1 1 0 -1 0 0 0 0 0 18446744073709551612 10 0 0\n",
                                   &comm, &ticks) && ticks == UINT64_MAX,
        "proc stat saturates 64-bit utime + stime overflow");
  bool accepted_bad = false;
  for (const char* bad : {static_cast<const char*>(nullptr), "10 no-parens S 1 1 1 0 -1 0 0 0 0 0 1 2\n",
                          "10 )flipped( S 1 1 1 0 -1 0 0 0 0 0 1 2\n", "10 (nospace)S 1 1 1 0 -1 0 0 0 0 0 1 2\n",
                          "10 (short) S 1 1 1 0 -1 0 0 0 0 0 1\n", "10 (short) S 1 1 1 0 -1\r\n18 7\n",
                          "10 (neg) S 1 1 1 0 -1 0 0 0 0 0 -1 2\n", "10 (ws) S 1 1 1 0 -1 0 0 0 0 0 \v1 2\n"})
    accepted_bad |= FrameHint::parse_proc_stat(bad, &comm, &ticks);
  check(!accepted_bad, "proc stat rejects malformed lines");
  check(FrameHint::classify_vgpu_role("rvg-control") == FrameHint::VgpuRole::kControl &&
            FrameHint::classify_vgpu_role("rvg-refresh") == FrameHint::VgpuRole::kControl &&
            FrameHint::classify_vgpu_role("rvg-ring0-2") == FrameHint::VgpuRole::kControl &&
            FrameHint::classify_vgpu_role("reims-vgpu.rt-h") == FrameHint::VgpuRole::kControl &&
            FrameHint::classify_vgpu_role("rvg-lane-0x1000") == FrameHint::VgpuRole::kLane &&
            FrameHint::classify_vgpu_role("rvg-queue-0") == FrameHint::VgpuRole::kQueue &&
            FrameHint::classify_vgpu_role("rvg-helper") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("rvg-surfaces-0") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("rvg-views-0") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("rvg-into-pages-") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("reims-vgpu.page") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("ImageReader-117") == FrameHint::VgpuRole::kOther &&
            FrameHint::classify_vgpu_role("mali-event-hand") == FrameHint::VgpuRole::kOther,
        "kVgpu sub-roles rank control/ring0/handoff, lanes, support/copy/driver workers and queues");
}

void test_active_vgpu_evicts_sleeping_queues_without_idle_churn() {
  Fake fake;
  g = &fake;
  fake.self = 10;
  fake.threads = {10, 11};
  FrameHint hint(seam_say, test_seams(), &fake);
  auto has_tid = [](const std::vector<int32_t>& tids, int32_t want) {
    return std::find(tids.begin(), tids.end(), want) != tids.end();
  };
  fake.now = 1000000000;
  hint.report(5000000, 8333333, true, true);

  // Boot settles with 6 core threads (10..15), rvg-control (16), 4 excluded compile workers
  // (90..93), and 30 low-TID daemon rvg-queue-* threads (100..129) that ran briefly during boot.
  std::vector<FrameHint::Thread> snap = {
      {10, "display-link-rx", 4}, {11, "reims-vgpu.wind", 6}, {12, "m2v-submit", 8},
      {13, "m2v-complete", 7},    {14, "gpu-service", 5},     {15, "display-link", 3},
      {16, "rvg-control", 9},
  };
  for (int32_t tid = 90; tid <= 93; ++tid)
    snap.push_back({tid, "rvg-compile-" + std::to_string(tid - 90), 50});
  for (int32_t tid = 100; tid < 130; ++tid)
    snap.push_back({tid, "rvg-queue-" + std::to_string(tid - 100), static_cast<uint64_t>(10 + tid - 100)});
  auto step = [&]() {
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
  };

  step();
  check(fake.sets == 1 && fake.set_to.back().size() == 31 &&
            has_tid(fake.set_to.back(), 16) && has_tid(fake.set_to.back(), 100) &&
            has_tid(fake.set_to.back(), 123) && !has_tid(fake.set_to.back(), 124) &&
            !has_tid(fake.set_to.back(), 90),
        "initial 31-thread session records baseline ticks and excludes kLibrary workers");

  // Two idle windows with 1-tick quantization rollover on unheld queues (124..129): zero churn.
  for (int window = 0; window < 2; ++window) {
    for (FrameHint::Thread& t : snap)
      if (t.tid >= 124 && t.tid < 130) t.ticks += 1;
    step();
  }
  check(fake.sets == 1, "single-tick idle rollover across windows does not churn setThreads");

  // 120 Hz drag: backboardd spawns high-TID rvg-lane-* and rvg-ring0-* workers (including a
  // brand-new 0-tick lane) and wakes its existing high-TID rvg-queue-28 (tid 128).
  for (FrameHint::Thread& t : snap)
    if (t.tid == 128) t.ticks += 12;
  for (const auto& w : {FrameHint::Thread{4201, "rvg-lane-0x1000", 18}, {4202, "rvg-lane-0x2000", 20},
                        {4203, "rvg-ring0-1", 7}, {4204, "rvg-lane-0x3000", 0}})
    snap.push_back(w);
  step();
  const auto& active_set = fake.set_to.back();
  bool core_intact = true;
  for (int32_t tid = 10; tid <= 16; ++tid)
    if (!has_tid(active_set, tid)) core_intact = false;
  check(fake.sets == 2 && active_set.size() == 31 && core_intact &&
            has_tid(active_set, 4201) && has_tid(active_set, 4202) &&
            has_tid(active_set, 4203) && has_tid(active_set, 4204) &&
            has_tid(active_set, 128) && !has_tid(active_set, 123),
        "active foreground lanes, ring0 and busy queue evict sleeping boot-time rvg-queue-* threads");

  // Drag ends: 0 new ticks on all threads, then 1-tick noise on evicted queues (119..123).
  step();
  for (FrameHint::Thread& t : snap)
    if (t.tid >= 119 && t.tid <= 123) t.ticks += 1;
  step();
  check(fake.sets == 2, "returning to idle keeps promoted foreground workers warm without setThreads churn");
}

void test_same_tid_activity_and_tier_precedence() {
  static std::unordered_map<int32_t, FrameHint::VgpuRole> roles;
  static std::unordered_map<int32_t, uint64_t> ticks;
  auto make_seams = []() {
    auto seams = test_seams();
    seams.vgpu_role = [](int32_t tid) { return roles[tid]; };
    seams.thread_ticks = [](int32_t tid, uint64_t* out) {
      auto it = ticks.find(tid);
      return it != ticks.end() && (*out = it->second, true);
    };
    return seams;
  };

  // 6-cap device with 5 core threads (self + window + 3 kFrame) leaves 1 kVgpu slot.
  {
    Fake fake;
    g = &fake;
    fake.self = 10, fake.window = {11}, fake.frame = {12, 13, 14};
    fake.vgpu = {150, 200, 3500, 3600, 3700};
    fake.threads = {10, 11, 12, 13, 14, 150, 200, 3500, 3600, 3700};
    fake.cap = fake.refuse_above = 6;
    roles = {{150, FrameHint::VgpuRole::kControl}, {200, FrameHint::VgpuRole::kQueue},
             {3500, FrameHint::VgpuRole::kQueue},  {3600, FrameHint::VgpuRole::kOther},
             {3700, FrameHint::VgpuRole::kLane}};
    ticks = {{150, 50}, {200, 50}, {3500, 50}, {3600, 0}, {3700, 0}};
    FrameHint hint(seam_say, make_seams(), &fake);
    second(hint);
    check(fake.asked == std::vector<size_t>({10, 6}) &&
              fake.made.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 150}),
          "6-cap fallback preserves all core threads and picks initial kControl first");

    // Busy kLane (3700) overtakes idle kControl (150) and is not evicted by old idle kControl at idle.
    ticks[3700] += 10;
    second(hint);
    second(hint);
    check(fake.sets == 1 && fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3700}),
          "active kLane overtakes sleeping kControl");
    second(hint);
    second(hint);
    check(fake.sets == 1, "held kLane is not evicted by an old idle kControl when returning to idle");

    // Busy kOther (3600) overtakes kLane (3700) and stays warm at idle despite unheld kControl/kLane.
    ticks[3600] += 15;
    second(hint);
    second(hint);
    check(fake.sets == 2 && fake.asked == std::vector<size_t>({10, 6}) &&
              fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3600}),
          "same-TID activity promotes busy kOther at the accepted cap without displacing core tiers");
    second(hint);
    second(hint);
    check(fake.sets == 2, "idle transition preserves held kOther without ping-ponging back to idle kControl");

    // While 3600 stays alive and held (delta = 0), recycle tid 200 (prev = 50) to 1 (< kPromoteTickDelta)
    // to prove no unsigned underflow, then recycle tid 3500 (prev = 50) to 3 (>= kPromoteTickDelta).
    ticks[200] = 1;
    second(hint);
    second(hint);
    check(fake.sets == 2, "recycled TID with 1 tick does not underflow or displace held worker");
    ticks[3500] = 3;
    second(hint);
    second(hint);
    check(fake.sets == 3 && fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3500}),
          "recycled TID with >= 2 ticks promotes cleanly over held idle worker");

    // Missing a single stat sample for an idle worker preserves its baseline instead of counting
    // lifetime ticks as fresh activity on recovery.
    ticks[200] = 50;
    ticks[3700] = 20;
    second(hint);
    second(hint);
    ticks.erase(200);
    ticks[3700] += 5;
    second(hint);
    second(hint);
    check(fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3700}),
          "active lane promotes while idle queue misses a stat sample");
    ticks[200] = 50;
    ticks[3700] += 10;
    second(hint);
    second(hint);
    check(fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3700}),
          "idle queue recovering with identical cumulative ticks does not displace active lane");

    // All kVgpu exit: vgpu_ticks_ clears so a later respawn on tid 3500 (kQueue, ticks = 4 vs old 3)
    // gets delta = 4 (Band 0, beating idle kControl 150) instead of stale delta = 4 - 3 = 1.
    fake.threads = {10, 11, 12, 13, 14, 900};
    ticks.clear();
    second(hint);
    second(hint);
    fake.threads = {10, 11, 12, 13, 14, 150, 3500, 900};
    ticks = {{150, 0}, {3500, 4}};
    second(hint);
    second(hint);
    check(fake.set_to.back() == std::vector<int32_t>({10, 11, 12, 13, 14, 3500}),
          "clearing vgpu_ticks_ when all kVgpu exit avoids stale baseline on later TID reuse");
  }

  // 5-cap device where self + kWindow + kFrame fill all 5 slots: hot kVgpu never displaces them.
  {
    Fake fake;
    g = &fake;
    fake.self = 10, fake.window = {11}, fake.frame = {12, 13, 14}, fake.vgpu = {4200};
    fake.threads = {10, 11, 12, 13, 14, 4200};
    fake.cap = fake.refuse_above = 5;
    roles = {{4200, FrameHint::VgpuRole::kLane}}, ticks = {{4200, 0}};
    FrameHint hint(seam_say, make_seams(), &fake);
    second(hint);
    ticks[4200] = 100;
    second(hint);
    second(hint);
    check(fake.made.back() == std::vector<int32_t>({10, 11, 12, 13, 14}) && fake.sets == 0,
          "hot kVgpu never displaces self, kWindow or kFrame on a 5-cap device");
  }
}

void test_refused_same_tid_rotation_keeps_session_size() {
  static std::unordered_map<int32_t, FrameHint::VgpuRole> roles;
  static std::unordered_map<int32_t, uint64_t> ticks;
  auto make_seams = []() {
    auto seams = test_seams();
    seams.vgpu_role = [](int32_t tid) { return roles[tid]; };
    seams.thread_ticks = [](int32_t tid, uint64_t* out) {
      auto it = ticks.find(tid);
      return it != ticks.end() && (*out = it->second, true);
    };
    return seams;
  };
  auto setup = [](Fake& fake) {
    fake.self = 10;
    fake.window = {11};
    fake.frame = {12, 13, 14, 15};
    fake.vgpu = {16};
    fake.threads = {10, 11, 12, 13, 14, 15, 16};
    roles = {{16, FrameHint::VgpuRole::kControl}};
    ticks = {{16, 10}};
    for (int32_t tid = 100; tid <= 130; ++tid) {
      fake.vgpu.push_back(tid);
      fake.threads.push_back(tid);
      roles[tid] = FrameHint::VgpuRole::kQueue;
      ticks[tid] = 10;
    }
  };
  auto has_tid = [](const std::vector<int32_t>& tids, int32_t want) {
    return std::find(tids.begin(), tids.end(), want) != tids.end();
  };

  // With setThreads: a refused same-TID activity rotation retains the existing 31-thread session
  // instead of halving down to 16 and getting stuck at 16 on subsequent refreshes.
  {
    Fake fake;
    g = &fake;
    setup(fake);
    FrameHint hint(seam_say, make_seams(), &fake);
    second(hint);
    check(fake.made.size() == 1 && fake.made[0].size() == 31,
          "initial session starts at 31 threads before activity rotation");

    fake.refuse_above = 16;
    ticks[128] += 12;
    second(hint);
    second(hint);
    check(fake.sets == 1 && fake.set_to[0].size() == 31 && fake.closes == 0,
          "refused same-TID rotation does not shrink an intact 31-thread session");
    check(logged("was refused") == 1, "refused rotation logs refusal once");

    fake.refuse_above = static_cast<size_t>(-1);
    ticks[129] += 12;
    second(hint);
    second(hint);
    check(fake.sets == 2 && fake.set_to.back().size() == 31 && has_tid(fake.set_to.back(), 129),
          "subsequent same-TID rotation keeps all 31 slots instead of shrinking to 16");
  }

  // Without setThreads (API 33): the previous session was closed, so refusal still falls back.
  {
    Fake fake;
    g = &fake;
    setup(fake);
    auto seams = make_seams();
    seams.set_threads = nullptr;
    FrameHint hint(seam_say, seams, &fake);
    second(hint);
    fake.refuse_above = 16;
    ticks[128] += 12;
    second(hint);
    second(hint);
    check(fake.closes == 1 && fake.asked == std::vector<size_t>({31, 31, 16}) &&
              fake.made.back().size() == 16,
          "without setThreads, a refused same-TID recreate still falls back after closing the old session");
  }
}

void test_reporter_handoff_with_vgpu_ticks() {
  static std::unordered_map<int32_t, FrameHint::VgpuRole> roles;
  static std::unordered_map<int32_t, uint64_t> ticks;
  auto make_seams = []() {
    auto seams = test_seams();
    seams.vgpu_role = [](int32_t tid) { return roles[tid]; };
    seams.thread_ticks = [](int32_t tid, uint64_t* out) {
      auto it = ticks.find(tid);
      return it != ticks.end() && (*out = it->second, true);
    };
    return seams;
  };

  // With tick tracking enabled, a reporter handoff also picks up active vGPU workers, and a
  // refused handoff does not retry every scan while idle ticks stand.
  {
    Fake fake;
    g = &fake;
    fake.self = 101;
    fake.window = {105};
    fake.vgpu = {200, 201};
    fake.threads = {101, 102, 103, 104, 105, 200, 201};
    fake.refuse_above = fake.cap = 3;
    roles = {{200, FrameHint::VgpuRole::kQueue}, {201, FrameHint::VgpuRole::kQueue}};
    ticks = {{200, 10}, {201, 10}};
    FrameHint hint(seam_say, make_seams(), &fake);
    second(hint);
    check(fake.made.back() == std::vector<int32_t>({101, 105, 200}),
          "initial capped session picks reporter, window and first queue");

    fake.self = 104;
    ticks[201] += 10;
    second(hint);
    second(hint);
    check(fake.sets == 1 && fake.set_to.back() == std::vector<int32_t>({104, 105, 201}),
          "reporter handoff with ticks brings in both the new reporter and the active vGPU worker");

    fake.refuse_above = 0;
    fake.self = 103;
    for (int i = 0; i < 6; ++i) second(hint);
    check(fake.sets == 2 && fake.closes == 0 && fake.reports.size() == 9,
          "refused reporter handoff with tick tracking does not retry every scan");

    // Continuous activity below the 3-slot cutoff must not retry the refused handoff or
    // trigger live TID rescans every refresh.
    const int scans_before = fake.scans;
    for (int i = 0; i < 3; ++i) {
      ticks[201] += 10;
      ticks[200] += 2;
      second(hint);
      second(hint);
    }
    check(fake.sets == 2 && fake.closes == 0 && fake.scans == scans_before + 3,
          "continuous vGPU activity below the cap does not retry a refused reporter handoff");

    fake.refuse_above = 3;
    ticks[200] += 10;
    second(hint);
    second(hint);
    check(fake.sets == 3 && fake.set_to.back() == std::vector<int32_t>({103, 105, 200}),
          "after a refused handoff, an active vGPU rotation ranks the current reporter first");
  }

  // Without setThreads (API 33), moving to a new reporter without vGPU activity must not
  // tear down and recreate the live session on tick scans; when vGPU activity does trigger a
  // rebuild, the rebuilt session includes the current reporter.
  {
    Fake fake;
    g = &fake;
    fake.self = 101;
    fake.window = {105};
    fake.vgpu = {200, 201};
    fake.threads = {101, 102, 103, 105, 200, 201};
    fake.refuse_above = fake.cap = 3;
    roles = {{200, FrameHint::VgpuRole::kQueue}, {201, FrameHint::VgpuRole::kQueue}};
    ticks = {{200, 10}, {201, 10}};
    auto seams = make_seams();
    seams.set_threads = nullptr;
    FrameHint hint(seam_say, seams, &fake);
    second(hint);
    fake.self = 103;
    for (int i = 0; i < 4; ++i) second(hint);
    check(fake.closes == 0 && fake.made.size() == 2,
          "without setThreads, an unheld reporter does not churn the session when vGPU ticks are idle");

    for (int i = 0; i < 2; ++i) {
      ticks[200] += 10;
      ticks[201] += 2;
      second(hint);
      second(hint);
    }
    check(fake.closes == 0 && fake.made.size() == 2,
          "without setThreads, activity below the cap does not recreate the session for an unheld reporter");

    ticks[201] += 10;
    second(hint);
    second(hint);
    check(fake.closes == 1 && fake.made.size() == 3 &&
              fake.made.back() == std::vector<int32_t>({103, 105, 201}),
          "without setThreads, an activity-driven rebuild includes the current reporter and active worker");
  }
}

}  // namespace

// A HAL with no sessions is asked for none over iOS's threads either.
void test_no_hal_no_guest_session() {
  Fake fake;
  g = &fake;
  fake.rate = -1;
  fake.refuse_above = 0;
  fake.threads = {101};
  fake.guests = {{500, "SpringBoard"}};
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.add_guest(500);
  second(hint);
  second(hint);
  check(fake.asked == std::vector<size_t>({1}) && logged("iOS's") == 0,
        "without a HAL, no session of iOS's threads is asked for");
}

// Under the 31-thread ADPF cap, keep the compositor and at most one SpringBoard main thread so
// Dynamic Island and multitasking chrome are not evicted by later extensions, while still leaving
// 29 slots for the most recently named apps.
void test_guest_prioritizes_springboard_without_starving_apps() {
  Fake fake;
  g = &fake;
  fake.threads = {101};
  fake.guests[499] = "WindowServer";
  fake.guests[500] = "SpringBoard\n";  // /proc/<tid>/comm format with trailing newline
  fake.guests[501] = "SpringBoard";    // duplicate name: only newest gets shell priority
  for (int32_t tid = 502; tid < 540; ++tid) fake.guests[tid] = "app";
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.add_guest(499, true);
  hint.add_guest(500);
  hint.add_guest(501);
  for (int32_t tid = 502; tid < 540; ++tid) hint.add_guest(tid);
  hint.report(5000000, 8000000);
  check(fake.made.size() == 2 && fake.made[1].size() == 31, "guest session stays capped at 31");
  const auto& chosen = fake.made[1];
  check(std::binary_search(chosen.begin(), chosen.end(), 499), "compositor stays in capped session");
  check(std::binary_search(chosen.begin(), chosen.end(), 501), "newest SpringBoard stays in capped session");
  check(!std::binary_search(chosen.begin(), chosen.end(), 500),
        "older duplicate SpringBoard does not consume a second priority slot");
  check(std::binary_search(chosen.begin(), chosen.end(), 511) &&
            std::binary_search(chosen.begin(), chosen.end(), 539) &&
            !std::binary_search(chosen.begin(), chosen.end(), 510),
        "all 29 remaining slots go to the most recently named apps");

  // Past the 128-guest roster limit, only the newest SpringBoard is protected from eviction.
  for (int32_t tid = 540; tid < 660; ++tid) {
    fake.guests[tid] = "app";
    hint.add_guest(tid);
  }
  hint.report(5000000, 8000000);
  check(fake.sets == 1 && fake.set_to.back().size() == 31, "session updates after roster churn");
  const auto& after = fake.set_to.back();
  check(std::binary_search(after.begin(), after.end(), 499),
        "compositor stays protected past 128-guest roster limit");
  check(std::binary_search(after.begin(), after.end(), 501),
        "newest SpringBoard stays protected past 128-guest roster limit");
}


void test_session_creates_with_panel_target() {
  Fake fake;
  g = &fake;
  fake.threads = {10, 11};
  fake.guests[200] = "backboardd";
  fake.guests[201] = "Maps";
  FrameHint hint(seam_say, test_seams(), &fake);
  hint.add_guest(200, true);
  hint.add_guest(201, false);
  // 120 Hz panel (8.333 ms period) -> 75% target = 6,249,999 ns passed directly to createSession.
  const int64_t period_120hz = 8333333;
  const int64_t want_target = (period_120hz * 3) / 4;
  hint.report(4000000, period_120hz);
  check(fake.made_targets.size() == 2 && fake.made_targets[0] == want_target &&
            fake.made_targets[1] == want_target,
        "host and guest sessions pass 75% panel refresh target to createSession");
}

void test_snapshot_filters_exited_threads() {
  static std::unordered_map<int32_t, bool>* alive_map = nullptr;
  std::unordered_map<int32_t, bool> alive;
  alive_map = &alive;

  Fake fake;
  g = &fake;
  fake.self = 10;
  fake.threads = {10, 11};
  auto seams = test_seams();
  seams.thread_alive = [](int32_t tid) {
    auto it = alive_map->find(tid);
    return it != alive_map->end() && it->second;
  };
  FrameHint hint(seam_say, seams, &fake);
  hint.report(4000000, 8000000, true, true);
  check(fake.scans == 1 && fake.creates == 1, "initial live scan creates host session");

  // Placement scan captures 35 threads including short-lived rvg-queue TID 5953, which exits
  // before FrameHint::report() consumes the snapshot within 500 ms.
  std::vector<FrameHint::Thread> snap;
  snap.push_back({10, "display-link"});
  alive[10] = true;
  snap.push_back({11, "reims-vgpu.wind"});
  alive[11] = true;
  snap.push_back({5953, "rvg-queue-7", 50});
  alive[5953] = false;  // exited after offer_threads()
  for (int32_t tid = 6000; tid < 6032; ++tid) {
    snap.push_back({tid, "rvg-queue-" + std::to_string(tid - 6000), 1});
    alive[tid] = true;
  }
  fake.refuse_tid = 5953;  // would fail setThreads with EINVAL if not filtered out first
  fake.now += 1900000000;
  hint.offer_threads(snap);
  fake.now += 200000000;  // 200 ms old snapshot, >= 2 s since last refresh
  hint.report(4000000, 8000000, true, true);

  check(fake.sets == 1, "stale exited snapshot TID is filtered before setThreads (no failed Binder call)");
  check(fake.scans == 1, "filtering exited snapshot TID avoids synchronous /proc rescan on present thread");
  check(fake.set_to.size() == 1 && fake.set_to[0].size() == 31,
        "all 31 ADPF slots are filled with live threads");
  const auto& chosen = fake.set_to[0];
  check(std::find(chosen.begin(), chosen.end(), 5953) == chosen.end(),
        "exited TID 5953 is omitted from setThreads");
}

void test_guest_reprunes_on_transient_exit() {
  // 1) On createSession: newest app (508, ranked at index 2 behind compositor & SpringBoard)
  // exits right between prune_guests() and createSession. Re-pruning keeps all 9 live threads
  // instead of collapsing down to cap=5 -> 3 -> 2.
  {
    Fake fake;
    g = &fake;
    fake.threads = {101};
    fake.cap = 5;
    fake.guests[400] = "backboardd";
    fake.guests[500] = "SpringBoard";
    for (int32_t tid = 501; tid <= 508; ++tid) fake.guests[tid] = "App";
    auto seams = test_seams();
    seams.create = [](void*, const int32_t* tids, size_t size, int64_t target) -> void* {
      ++g->creates;
      g->asked.push_back(size);
      g->made.emplace_back(tids, tids + size);
      g->made_targets.push_back(target);
      if (std::find(tids, tids + size, 508) != tids + size) {
        g->guests.erase(508);  // simulate transient exit during createSession
        return nullptr;
      }
      return static_cast<void*>(g);
    };
    FrameHint hint(seam_say, seams, &fake);
    hint.add_guest(400, true);
    hint.add_guest(500);
    for (int32_t tid = 501; tid <= 508; ++tid) hint.add_guest(tid);
    hint.report(4000000, 8000000);
    std::vector<int32_t> want = {400, 500, 501, 502, 503, 504, 505, 506, 507};
    check(fake.asked == std::vector<size_t>({1, 10, 9}),
          "transient guest exit on createSession re-prunes and retries 9 live threads without shrinking to cap");
    check(fake.made.back() == want, "retried guest session retains all 9 surviving iOS threads");
    check(logged("were refused") == 0, "recovered guest transient exit is not logged as a refusal");
  }

  // 2) On setThreads: two new apps (508 dying, 509 surviving) trigger setThreads failure on 508;
  // re-prune drops 508 and updates to all 10 live threads without collapsing the session.
  {
    Fake fake;
    g = &fake;
    fake.threads = {101};
    fake.cap = 5;
    fake.guests[400] = "backboardd";
    fake.guests[500] = "SpringBoard";
    for (int32_t tid = 501; tid <= 507; ++tid) fake.guests[tid] = "App";
    auto seams = test_seams();
    seams.set_threads = [](void*, const pid_t* tids, size_t size) -> int {
      ++g->sets;
      g->set_to.emplace_back(tids, tids + size);
      if (std::find(tids, tids + size, 508) != tids + size) {
        g->guests.erase(508);
        return -1;
      }
      if (std::find(tids, tids + size, 510) != tids + size) {
        g->guests.erase(510);
        return -1;
      }
      return 0;
    };
    FrameHint hint(seam_say, seams, &fake);
    hint.add_guest(400, true);
    hint.add_guest(500);
    for (int32_t tid = 501; tid <= 507; ++tid) hint.add_guest(tid);
    hint.report(4000000, 8000000);

    fake.guests[508] = "DyingApp";
    fake.guests[509] = "LiveApp";
    hint.add_guest(508);
    hint.add_guest(509);
    fake.now += 10000000;
    hint.report(4000000, 8000000);
    std::vector<int32_t> want10 = {400, 500, 501, 502, 503, 504, 505, 506, 507, 509};
    check(fake.sets == 2 && fake.set_to.back() == want10,
          "setThreads failure from dying guest re-prunes and admits surviving app without shrinking");

    // When the sole newly added app (510) exits during setThreads, re-pruning matches the
    // existing 10-thread session and avoids an extra setThreads call.
    fake.guests[510] = "BriefApp";
    hint.add_guest(510);
    fake.now += 10000000;
    hint.report(4000000, 8000000);
    check(fake.sets == 3, "re-prune matching current guest session skips redundant setThreads");
  }

  // 3) If the only guest thread exits during createSession, re-prune closes/skips cleanly
  // without logging a false refusal.
  {
    Fake fake;
    g = &fake;
    fake.threads = {101};
    fake.guests[600] = "SoleApp";
    auto seams = test_seams();
    seams.create = [](void*, const int32_t* tids, size_t size, int64_t target) -> void* {
      ++g->creates;
      g->asked.push_back(size);
      g->made.emplace_back(tids, tids + size);
      g->made_targets.push_back(target);
      if (size == 1 && tids[0] == 600) {
        g->guests.erase(600);
        return nullptr;
      }
      return static_cast<void*>(g);
    };
    FrameHint hint(seam_say, seams, &fake);
    hint.add_guest(600);
    hint.report(4000000, 8000000);
    check(logged("were refused") == 0,
          "sole guest thread exiting during createSession does not log a false refusal");
  }
}

void test_live_proc_drops_vanished_host_tid() {
  int32_t exited_tid = 0;
  std::thread t([&] { exited_tid = static_cast<int32_t>(syscall(SYS_gettid)); });
  t.join();
  const int32_t self_tid = static_cast<int32_t>(syscall(SYS_gettid));
  check(exited_tid > 0 && exited_tid != self_tid, "captured a distinct exited Linux TID");

  // Linux wakes pthread_join via CLONE_CHILD_CLEARTID before completing task teardown; wait
  // briefly until tgkill reports ESRCH and procfs entries are gone before running the test.
  char stat_path[48];
  char comm_path[48];
  snprintf(stat_path, sizeof stat_path, "/proc/self/task/%d/stat", exited_tid);
  snprintf(comm_path, sizeof comm_path, "/proc/self/task/%d/comm", exited_tid);
  const pid_t pid = getpid();
  bool exited_gone = false;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
  while (true) {
    errno = 0;
    const bool tgkill_esrch =
        syscall(SYS_tgkill, pid, static_cast<pid_t>(exited_tid), 0) != 0 && errno == ESRCH;
    const bool proc_gone = access(stat_path, F_OK) != 0 && access(comm_path, F_OK) != 0;
    if (tgkill_esrch && proc_gone) {
      exited_gone = true;
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  check(exited_gone, "joined thread disappears from tgkill (ESRCH) and procfs within timeout");
  if (!exited_gone) return;

  // 1) Direct /proc/self/task/<tid>/stat+comm classification skips ENOENT/ESRCH exited TIDs
  // when thread_alive confirms the thread is gone, instead of keeping them as ThreadKind::kHost.
  {
    Fake fake;
    g = &fake;
    fake.threads = {self_tid, exited_tid};
    std::sort(fake.threads.begin(), fake.threads.end());
    FrameHint::Seams seams;
    seams.threads = seam_threads;
    seams.now = seam_now;
    seams.self = []() { return static_cast<int32_t>(syscall(SYS_gettid)); };
    seams.thread_alive = &FrameHint::proc_thread_alive;
    seams.guest_comm = seam_guest_comm;
    seams.create = seam_create;
    seams.update_target = seam_update_target;
    seams.report = seam_report;
    seams.close = seam_close;
    seams.set_threads = seam_set_threads;
    seams.preferred_rate = seam_preferred_rate;

    FrameHint hint(seam_say, seams, &fake);
    hint.report(4000000, 8000000);
    check(fake.made.size() == 1 && fake.made[0] == std::vector<int32_t>{self_tid},
          "live direct_proc_stat scan drops exited TID via ENOENT/ESRCH");
  }

  // 2) Production defaults (seams.threads == nullptr, seams.thread_kind == nullptr) automatically
  // wire proc_thread_alive (tgkill) and filter exited TIDs out of offer_threads() snapshots.
  {
    Fake fake;
    g = &fake;
    FrameHint::Seams seams;
    seams.now = seam_now;
    seams.guest_comm = seam_guest_comm;
    seams.create = seam_create;
    seams.update_target = seam_update_target;
    seams.report = seam_report;
    seams.close = seam_close;
    seams.set_threads = seam_set_threads;
    seams.preferred_rate = seam_preferred_rate;

    FrameHint hint(seam_say, seams, &fake);
    hint.report(4000000, 8000000, true, true);
    check(fake.made.size() == 1 &&
              std::find(fake.made[0].begin(), fake.made[0].end(), self_tid) != fake.made[0].end(),
          "production procfs defaults create host session containing self TID");
    fake.now += 2000000000;
    hint.offer_threads({{self_tid, "display-link"}, {exited_tid, "rvg-queue-0", 10}});
    hint.report(4000000, 8000000, true, true);
    const bool leaked_exited =
        !fake.set_to.empty() &&
        std::find(fake.set_to.back().begin(), fake.set_to.back().end(), exited_tid) !=
            fake.set_to.back().end();
    check(!leaked_exited,
          "live production defaults wire tgkill and filter exited snapshot TID before setThreads");
  }
}

void test_no_import_workers_and_fresh_other_priority() {
  for (const char* comm :
       {"reims-vgpu.rt-h", "reims-vgpu.rt-h\n", "reims-vgpu.rt-handed-on", "reims-vgpu.page",
        "reims-vgpu.page\n", "reims-vgpu.page-copy.0", "rvg-into-pages-", "rvg-into-pages-\n",
        "rvg-into-pages-0", "rvg-views-0", "rvg-views-12\n"}) {
    check(FrameHint::classify_comm(comm) == FrameHint::ThreadKind::kVgpu, comm);
  }
  for (const char* comm : {"reims-vgpu.rt-", "reims-vgpu.pag", "reims-vgpu.pres", "reims-vgpu.prec",
                           "rvg-into-pages", "rvg-views-", "rvg-views-age", "rvg-views-age\n",
                           "rvg-views-let-g", "rvg-views-0x"}) {
    check(FrameHint::classify_comm(comm) == FrameHint::ThreadKind::kLibrary, comm);
  }

  // 1) On 5-cap and 6-cap devices, early-TID completion-handoff, staged-copy, and views workers
  // never displace self, reims-vgpu.wind, or the four core kFrame threads; once slots past kFrame
  // are available, reims-vgpu.rt-h (kControl) enters ahead of kOther workers and kHost threads,
  // while rvg-views-age and rvg-views-let-g remain excluded in kLibrary.
  {
    static const std::vector<FrameHint::Thread>* comm_table = nullptr;
    const std::vector<FrameHint::Thread> entries = {
        {101, "gpu-host"},
        {105, "rvg-views-age"},
        {106, "rvg-views-let-g"},
        {110, "reims-vgpu.page"},
        {111, "rvg-into-pages-"},
        {112, "rvg-views-0"},
        {113, "reims-vgpu.rt-h"},
        {500, "m2v-submit"},
        {501, "m2v-complete"},
        {502, "gpu-service"},
        {503, "display-link"},
        {600, "reims-vgpu.wind"},
        {950, "reporter"},
    };
    comm_table = &entries;
    auto comm_seams = [] {
      auto seams = test_seams();
      seams.thread_kind = [](int32_t tid) {
        for (const FrameHint::Thread& entry : *comm_table)
          if (entry.tid == tid) return FrameHint::classify_comm(entry.comm.c_str());
        return FrameHint::ThreadKind::kHost;
      };
      seams.vgpu_role = [](int32_t tid) {
        for (const FrameHint::Thread& entry : *comm_table)
          if (entry.tid == tid) return FrameHint::classify_vgpu_role(entry.comm.c_str());
        return FrameHint::VgpuRole::kOther;
      };
      return seams;
    };

    {
      Fake fake;
      g = &fake;
      fake.self = 950;
      fake.cap = fake.refuse_above = 5;
      for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
      FrameHint hint(seam_say, comm_seams(), &fake);
      second(hint);
      check(fake.made.size() == 2 &&
                fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502}),
            "under cap 5, early-TID reims-vgpu.rt-h/page/into-pages/views stay behind core kFrame threads");
    }
    {
      Fake fake;
      g = &fake;
      fake.self = 950;
      fake.cap = fake.refuse_above = 6;
      for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
      FrameHint hint(seam_say, comm_seams(), &fake);
      second(hint);
      check(fake.made.size() == 2 &&
                fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502, 503}),
            "under cap 6, all four core kFrame threads stay ahead of no-import kVgpu workers");
    }
    {
      Fake fake;
      g = &fake;
      fake.self = 950;
      fake.cap = fake.refuse_above = 8;
      for (const FrameHint::Thread& entry : entries) fake.threads.push_back(entry.tid);
      FrameHint hint(seam_say, comm_seams(), &fake);
      second(hint);
      check(fake.made.size() == 2 &&
                fake.made[1] == std::vector<int32_t>({950, 600, 500, 501, 502, 503, 113, 110}),
            "past kFrame, reims-vgpu.rt-h (kControl) ranks ahead of kOther workers and kHost threads while age/let-go stay excluded");
    }
  }

  // 2) Under MediaTek's 31-thread ADPF cap filled with sleeping boot-time rvg-queue-* daemons,
  // lazily spawned 0-tick reims-vgpu.rt-h (kControl), rvg-into-pages-, reims-vgpu.page,
  // rvg-views-0, and replacement ImageReader-* (kOther) evict sleeping rvg-queue-* immediately,
  // stay protected across idle pauses and fresh rvg-lane-* bursts with zero setThreads churn.
  {
    Fake fake;
    g = &fake;
    fake.self = 10;
    fake.threads = {10, 11};
    FrameHint hint(seam_say, test_seams(), &fake);
    auto has_tid = [](const std::vector<int32_t>& tids, int32_t want) {
      return std::find(tids.begin(), tids.end(), want) != tids.end();
    };
    fake.now = 1000000000;
    hint.report(5000000, 8333333, true, true);

    std::vector<FrameHint::Thread> snap = {
        {10, "display-link-rx", 4}, {11, "reims-vgpu.wind", 6}, {12, "m2v-submit", 8},
        {13, "m2v-complete", 7},    {14, "gpu-service", 5},     {15, "display-link", 3},
        {16, "rvg-control", 9},     {110, "ImageReader-117", 4}, {115, "mali-event-hand", 5},
    };
    for (int32_t tid = 200; tid < 230; ++tid)
      snap.push_back({tid, "rvg-queue-" + std::to_string(tid - 200), 10});
    auto step = [&]() {
      fake.now += 2000000000;
      hint.offer_threads(snap);
      hint.report(5000000, 8333333, true, true);
    };

    step();
    check(fake.sets == 1 && fake.set_to.back().size() == 31 && has_tid(fake.set_to.back(), 221) &&
              !has_tid(fake.set_to.back(), 222),
          "initial 31-thread session fills remaining slots with sleeping boot-time rvg-queue-* daemons");

    // Lazy spawn at 0 ticks: completion handoff, staged download, 3x parallel page-copy pool,
    // views worker, replacement ImageReader-118, plus excluded age/let-go background threads.
    snap.push_back({5001, "reims-vgpu.rt-h", 0});
    snap.push_back({5002, "rvg-into-pages-", 0});
    snap.push_back({5003, "reims-vgpu.page", 0});
    snap.push_back({5004, "reims-vgpu.page", 0});
    snap.push_back({5005, "reims-vgpu.page", 0});
    snap.push_back({5006, "rvg-views-0", 0});
    snap.push_back({5007, "ImageReader-118", 0});
    snap.push_back({5008, "rvg-views-age", 50});
    snap.push_back({5009, "rvg-views-let-g", 50});
    step();
    const auto& after_spawn = fake.set_to.back();
    check(fake.sets == 2 && after_spawn.size() == 31 && has_tid(after_spawn, 16) &&
              has_tid(after_spawn, 110) && has_tid(after_spawn, 115) &&
              has_tid(after_spawn, 5001) && has_tid(after_spawn, 5002) &&
              has_tid(after_spawn, 5003) && has_tid(after_spawn, 5004) &&
              has_tid(after_spawn, 5005) && has_tid(after_spawn, 5006) &&
              has_tid(after_spawn, 5007) && !has_tid(after_spawn, 5008) &&
              !has_tid(after_spawn, 5009) && !has_tid(after_spawn, 221),
          "fresh 0-tick reims-vgpu.rt-h, staged-copy, views, and replacement ImageReader evict sleeping rvg-queue-* under 31-cap");

    // Idle stability: 0 ticks and 1-tick noise on evicted queues produce zero setThreads churn.
    step();
    for (FrameHint::Thread& t : snap)
      if (t.tid >= 215 && t.tid < 230) t.ticks += 1;
    step();
    check(fake.sets == 2,
          "promoted no-import and replacement display-reader workers stay warm at idle without setThreads churn");

    // Fresh foreground lanes evict remaining sleeping queues, keeping reims-vgpu.rt-h and kOther intact.
    snap.push_back({5101, "rvg-lane-0x1000", 0});
    snap.push_back({5102, "rvg-lane-0x2000", 0});
    step();
    const auto& after_lanes = fake.set_to.back();
    check(fake.sets == 3 && after_lanes.size() == 31 && has_tid(after_lanes, 5001) &&
              has_tid(after_lanes, 5002) && has_tid(after_lanes, 5003) &&
              has_tid(after_lanes, 5006) && has_tid(after_lanes, 5007) &&
              has_tid(after_lanes, 5101) && has_tid(after_lanes, 5102),
          "fresh foreground lanes evict sleeping queues before held reims-vgpu.rt-h and kOther workers");

    // Same-TID recycled respawn: unheld tid 229 (previously sleeping rvg-queue-29 with ticks=11)
    // is recycled as 0-tick ImageReader-119 (kOther, fresh_vgpu=true) with the same TID roster;
    // it promotes immediately over a sleeping rvg-queue-* without needing >= 2 ticks.
    for (FrameHint::Thread& t : snap) {
      if (t.tid == 229) {
        t.comm = "ImageReader-119";
        t.ticks = 0;
      }
    }
    step();
    check(fake.sets == 4 && fake.set_to.back().size() == 31 && has_tid(fake.set_to.back(), 229) &&
              has_tid(fake.set_to.back(), 5001) && has_tid(fake.set_to.back(), 5002),
          "same-TID recycled 0-tick kOther respawn promotes over sleeping rvg-queue-* under 31-cap");
  }

  // 3) When a capped session has no sleeping rvg-queue-* left to evict (all kVgpu slots held by
  // kControl and kOther), a fresh 0-tick kOther does not displace held kOther or churn at idle.
  {
    Fake fake;
    g = &fake;
    fake.self = 10;
    fake.threads = {10, 11};
    fake.cap = fake.refuse_above = 8;
    FrameHint hint(seam_say, test_seams(), &fake);
    auto has_tid = [](const std::vector<int32_t>& tids, int32_t want) {
      return std::find(tids.begin(), tids.end(), want) != tids.end();
    };
    fake.now = 1000000000;
    hint.report(5000000, 8333333, true, true);
    std::vector<FrameHint::Thread> snap = {
        {10, "display-link-rx", 4}, {11, "reims-vgpu.wind", 6}, {12, "m2v-submit", 8},
        {13, "m2v-complete", 7},    {14, "gpu-service", 5},     {15, "display-link", 3},
        {16, "rvg-control", 9},     {110, "ImageReader-117", 4},
    };
    fake.threads.clear();
    for (const auto& t : snap) fake.threads.push_back(t.tid);
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
    check(fake.sets == 1 && fake.set_to.back().size() == 8 && has_tid(fake.set_to.back(), 110),
          "8-cap session holds 6 core threads, rvg-control, and ImageReader-117");
    snap.push_back({5003, "reims-vgpu.page", 0});
    fake.threads.push_back(5003);
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
    check(fake.set_to.back().size() == 8 && has_tid(fake.set_to.back(), 16) &&
              has_tid(fake.set_to.back(), 110) && !has_tid(fake.set_to.back(), 5003),
          "fresh 0-tick kOther does not displace held kControl or held kOther when no sleeping queue remains");
    const int sets_after = fake.sets;
    fake.now += 2000000000;
    hint.offer_threads(snap);
    hint.report(5000000, 8333333, true, true);
    check(fake.sets == sets_after, "unadmitted kOther does not churn setThreads on subsequent idle refresh");
  }
}

int main() {
  test_frame_policy();
  test_timeout_samples();
  test_thread_cap();
  test_reporter_moves();
  test_reporter_after_worker_rename();
  test_placement_snapshot();
  test_cap_after_refusal();
  test_refused_then_smaller();
  test_no_retry_while_threads_stand();
  test_all_refused_is_not_retried();
  test_no_hal_is_not_retried();
  test_no_rate_but_session_taken();
  test_growth_after_a_session();
  test_recreate_without_set_threads();
  test_frame_threads_prioritized();
  test_workload_increase_on_idle_resume();
  test_sparse_resume();
  test_vgpu_threads_above_host_and_workers();
  test_decoder_name();
  test_library_threads_excluded_at_all_counts();
  test_live_tid_retry_on_transient_exit();
  test_concurrent_rename_during_adpf_selection();
  test_guest_work();
  test_guest_work_scan();
  test_guest_session();
  test_guest_with_placement_scans();
  test_guest_resume_and_refusal();
  test_guest_capped_session_follows();
  test_guest_no_retry_while_threads_stand();
  test_guest_compositor_stays();
  test_guest_prioritizes_springboard_without_starving_apps();
  test_no_hal_no_guest_session();
  test_driver_and_display_reader_classification();
  test_parse_proc_stat();
  test_active_vgpu_evicts_sleeping_queues_without_idle_churn();
  test_same_tid_activity_and_tier_precedence();
  test_refused_same_tid_rotation_keeps_session_size();
  test_reporter_handoff_with_vgpu_ticks();
  test_session_creates_with_panel_target();
  test_snapshot_filters_exited_threads();
  test_guest_reprunes_on_transient_exit();
  test_live_proc_drops_vanished_host_tid();
  test_no_import_workers_and_fresh_other_priority();
  if (failures) {
    fprintf(stderr, "%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
