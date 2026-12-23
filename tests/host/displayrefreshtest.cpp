// SPDX-License-Identifier: GPL-3.0-or-later

// Host test of live display refresh rate selection, wire encoding, validation, clamping,
// and DisplayPace release pacing.
//   scripts/test-host.sh
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>
#include <vector>

#include "../../gpu/host/display_pace.hpp"
#include "../../kernel/display_link.h"

namespace {

int failures;

void check(bool ok, const char* what) {
  printf("%s %s\n", ok ? "ok" : "FAIL", what);
  if (!ok) ++failures;
}

void test_refresh_rate_conversion() {
  check(display_refresh_period_ns(120.0f) == 8333333, "120 Hz converts to 8333333 ns");
  check(display_refresh_period_ns(90.0f) == 11111111, "90 Hz converts to 11111111 ns");
  check(display_refresh_period_ns(60.0f) == 16666666, "60 Hz converts to 16666666 ns");
  check(display_refresh_period_ns(59.94f) == 16683350, "59.94 Hz converts to 16683350 ns");
  check(display_refresh_period_ns(30.0f) == 33333333, "30 Hz lower bound converts to 33333333 ns");
  check(display_refresh_period_ns(480.0f) == 2083333, "480 Hz upper bound converts to 2083333 ns");

  check(display_refresh_period_ns(0.0f) == 0, "0 Hz rejected");
  check(display_refresh_period_ns(-60.0f) == 0, "negative Hz rejected");
  check(display_refresh_period_ns(1.0f) == 0, "1 Hz LTPO idle reading rejected");
  check(display_refresh_period_ns(29.5f) == 0, "below-30 Hz rejected");
  check(display_refresh_period_ns(480.5f) == 0, "above-480 Hz rejected");
  check(display_refresh_period_ns(std::numeric_limits<float>::quiet_NaN()) == 0, "NaN Hz rejected");
  check(display_refresh_period_ns(std::numeric_limits<float>::infinity()) == 0, "+Inf Hz rejected");
  check(display_refresh_period_ns(-std::numeric_limits<float>::infinity()) == 0, "-Inf Hz rejected");
}

void test_refresh_rate_selection() {
  const float nan = std::numeric_limits<float>::quiet_NaN();

  // Launch at idle with an LTPO 60 Hz dip on a 120 Hz panel must not latch 60 Hz.
  check(display_choose_refresh_hz(120.0f, 60.0f, 0.0f, 0, 0) == 120.0f,
        "launch LTPO dip keeps 120 Hz mode");

  // Idle LTPO dips while already at 120 Hz must not relax ADPF.
  check(display_choose_refresh_hz(120.0f, 60.0f, 120.0f, 0, 0) == 120.0f,
        "idle 60 Hz LTPO dip ignored");
  check(display_choose_refresh_hz(120.0f, 30.0f, 120.0f, 0, 0) == 120.0f,
        "idle 30 Hz LTPO dip ignored");
  check(display_choose_refresh_hz(120.0f, 10.0f, 120.0f, 0, 0) == 120.0f,
        "sub-30 Hz LTPO dip falls back to mode");

  // Explicit Android thermal or battery-saver cap accepts lower live rate immediately.
  check(display_choose_refresh_hz(120.0f, 60.0f, 120.0f, 1, 0) == 60.0f,
        "thermal or power-save cap accepts 60 Hz render rate");

  // Sub-30 Hz LTPO idle keeps an active explicit cap, but resets uncapped state to mode.
  check(display_choose_refresh_hz(120.0f, 10.0f, 60.0f, 1, 0) == 60.0f,
        "10 Hz LTPO idle preserves active 60 Hz cap");
  check(display_choose_refresh_hz(120.0f, 24.0f, 60.0f, 1, 0) == 60.0f,
        "24 Hz LTPO idle preserves active 60 Hz cap");
  check(display_choose_refresh_hz(120.0f, 10.0f, 60.0f, 0, 0) == 120.0f,
        "sub-30 Hz LTPO idle resets uncapped 60 Hz state to 120 Hz mode");

  // Vendor thermal cap while frames are flowing (even when ThermalStatus reports NONE) relaxes to 60 Hz.
  check(display_choose_refresh_hz(120.0f, 60.0f, 120.0f, 0, 1) == 60.0f,
        "active-frame render cap accepts 60 Hz");

  // Brief idle pause while thermally capped holds 60 Hz instead of bouncing to 120 Hz or dipping further.
  check(display_choose_refresh_hz(120.0f, 60.0f, 60.0f, 0, 0) == 60.0f,
        "idle pause preserves accepted 60 Hz cap");
  check(display_choose_refresh_hz(120.0f, 30.0f, 60.0f, 0, 0) == 60.0f,
        "idle dip below accepted 60 Hz cap keeps 60 Hz");

  // Partial and full upward recovery apply immediately, even while idle.
  check(display_choose_refresh_hz(120.0f, 90.0f, 60.0f, 0, 0) == 90.0f,
        "partial upward recovery 60 -> 90 Hz applies while idle");
  check(display_choose_refresh_hz(120.0f, 60.0f, 30.0f, 0, 0) == 60.0f,
        "partial upward recovery 30 -> 60 Hz applies while idle");
  check(display_choose_refresh_hz(120.0f, 60.0f, 90.0f, 0, 0) == 90.0f,
        "idle dip 90 -> 60 Hz keeps 90 Hz");
  check(display_choose_refresh_hz(120.0f, 60.0f, 90.0f, 1, 0) == 60.0f,
        "explicit cap steps down 90 -> 60 Hz");
  check(display_choose_refresh_hz(120.0f, 120.0f, 60.0f, 0, 0) == 120.0f,
        "recovery to 120 Hz restores mode immediately");

  // Live jitter slightly above mode is bounded to mode.
  check(display_choose_refresh_hz(120.0f, 120.5f, 120.0f, 0, 1) == 120.0f,
        "live rate above mode clamps to mode");

  // Switching to a 60 Hz external display immediately drops from 120 Hz to 60 Hz.
  check(display_choose_refresh_hz(60.0f, 60.0f, 120.0f, 0, 0) == 60.0f,
        "60 Hz external display lowers from 120 Hz");
  check(display_choose_refresh_hz(60.0f, 10.0f, 120.0f, 0, 0) == 60.0f,
        "60 Hz mode bounds previous 120 Hz rate on sub-30 Hz live reading");
  check(display_choose_refresh_hz(60.0f, 10.0f, 120.0f, 1, 0) == 60.0f,
        "60 Hz mode bounds previous 120 Hz rate even while capped");

  // Invalid inputs and out-of-range modes (e.g. 24p TV).
  check(display_choose_refresh_hz(24.0f, 24.0f, 120.0f, 0, 1) == 0.0f,
        "24 Hz display outside 30..480 range returns 0");
  check(display_choose_refresh_hz(120.0f, nan, 120.0f, 1, 1) == 120.0f,
        "NaN live rate falls back to valid mode");
  check(display_choose_refresh_hz(nan, 60.0f, 120.0f, 0, 0) == 60.0f,
        "NaN mode falls back to valid live rate");
  check(display_choose_refresh_hz(nan, nan, 120.0f, 0, 0) == 0.0f,
        "invalid mode and live rate return 0");
}

void test_display_switch_transitions() {
  DisplayRefreshState st{};
  int switched = 0;

  // Active 30 Hz external display (id 2).
  check(display_update_refresh_state(&st, 2, 30.0f, 30.0f, 0, 1, &switched) == 30.0f && switched == 1,
        "external 30 Hz display initializes refresh state");

  // Switching back to 120 Hz phone (id 0) while LTPO is idle at 60 Hz must discard 30 Hz and stale flow.
  check(display_update_refresh_state(&st, 0, 120.0f, 60.0f, 0, 1, &switched) == 120.0f && switched == 1,
        "switching from 30 Hz external to idle 120 Hz phone restores 120 Hz mode");
  check(display_update_refresh_state(&st, 0, 120.0f, 60.0f, 0, 0, &switched) == 120.0f && switched == 0,
        "subsequent idle polls on phone stay at 120 Hz");

  // Same-display active-frame cap relaxes to 60 Hz, holds across brief idle, steps up on partial
  // recovery, and clears on deep sub-30 Hz LTPO idle when uncapped.
  check(display_update_refresh_state(&st, 0, 120.0f, 60.0f, 0, 1, &switched) == 60.0f && switched == 0,
        "same-display active-frame cap relaxes to 60 Hz");
  check(display_update_refresh_state(&st, 0, 120.0f, 60.0f, 0, 0, &switched) == 60.0f && switched == 0,
        "same-display idle pause keeps 60 Hz cap");
  check(display_update_refresh_state(&st, 0, 120.0f, 90.0f, 0, 0, &switched) == 90.0f && switched == 0,
        "same-display idle partial recovery steps 60 -> 90 Hz");
  check(display_update_refresh_state(&st, 0, 120.0f, 10.0f, 0, 0, &switched) == 120.0f && switched == 0,
        "same-display uncapped sub-30 Hz LTPO idle resets to 120 Hz");

  // Switching from 60 Hz external display to an explicitly capped 120 Hz phone accepts 60 Hz and
  // keeps it across sub-30 Hz LTPO idle until the cap lifts.
  check(display_update_refresh_state(&st, 3, 60.0f, 60.0f, 0, 0, &switched) == 60.0f && switched == 1,
        "60 Hz external display updates state");
  check(display_update_refresh_state(&st, 0, 120.0f, 60.0f, 1, 0, &switched) == 60.0f && switched == 1,
        "switching to capped 120 Hz phone accepts 60 Hz");
  check(display_update_refresh_state(&st, 0, 120.0f, 10.0f, 1, 0, &switched) == 60.0f && switched == 0,
        "capped phone keeps 60 Hz across 10 Hz LTPO idle");
  check(display_update_refresh_state(&st, 0, 120.0f, 10.0f, 0, 0, &switched) == 120.0f && switched == 0,
        "lifting cap during 10 Hz LTPO idle restores 120 Hz");
}

void test_frame_flow_detection() {
  constexpr int64_t kMs = 1000000LL;
  const int64_t base = 1000 * kMs;

  // 60 fps (5 gaps = 83.3 ms) and 45 fps (5 gaps = 111.1 ms) count as actively flowing.
  check(display_frames_flowing(base, base + 83 * kMs, base + 93 * kMs) == 1,
        "60 fps stream counts as flowing");
  check(display_frames_flowing(base, base + 111 * kMs, base + 131 * kMs) == 1,
        "45 fps stream counts as flowing");

  // 30 fps (5 gaps = 166.7 ms) and 24 fps (5 gaps = 208.3 ms) video do not latch silent caps.
  check(display_frames_flowing(base, base + 167 * kMs, base + 177 * kMs) == 0,
        "30 fps video does not count as flowing");
  check(display_frames_flowing(base, base + 208 * kMs, base + 218 * kMs) == 0,
        "24 fps video does not count as flowing");

  // Post-scroll LTPO idle (> 50 ms after newest frame) is not flowing.
  check(display_frames_flowing(base, base + 83 * kMs, base + 143 * kMs) == 0,
        "60 ms after last frame no longer counts as flowing");

  // Unfilled ring buffer and non-monotonic timestamps are rejected.
  check(display_frames_flowing(0, base + 83 * kMs, base + 93 * kMs) == 0,
        "unfilled ring buffer rejected");
  check(display_frames_flowing(base + 100 * kMs, base + 80 * kMs, base + 90 * kMs) == 0,
        "inverted oldest/newest rejected");
  check(display_frames_flowing(base, base + 83 * kMs, base + 80 * kMs) == 0,
        "now before newest rejected");
}

void test_packet_encoding_and_validation() {
  int64_t parsed = -1;
  const DisplayPacket p60 = display_make_refresh_packet(16666666);
  check(p60.magic == kDisplayRefresh && p60.a == 16666666u && p60.b == 0u && p60.c == 0u && p60.d == 0u,
        "60 Hz packet packs magic and low/high words");
  check(display_parse_refresh_packet(&p60, &parsed) == 1 && parsed == 16666666,
        "60 Hz packet parses back");

  const DisplayPacket p30 = display_make_refresh_packet(33333333);
  check(display_parse_refresh_packet(&p30, &parsed) == 1 && parsed == 33333333,
        "30 Hz max valid period parses back");

  const DisplayPacket p480 = display_make_refresh_packet(2083333);
  check(display_parse_refresh_packet(&p480, &parsed) == 1 && parsed == 2083333,
        "480 Hz min valid period parses back");

  // Null safety and non-refresh packets.
  check(display_parse_refresh_packet(nullptr, &parsed) == 0, "null packet rejected");
  check(display_parse_refresh_packet(&p60, nullptr) == 1, "null output pointer allowed");

  parsed = 12345;
  const DisplayPacket pzero = display_make_refresh_packet(0);
  check(display_parse_refresh_packet(&pzero, &parsed) == 0 && parsed == 12345,
        "zero period rejected without mutating output");

  const DisplayPacket showing = {kDisplayShowing, 1, 1, kDisplayVersion, 0};
  check(display_parse_refresh_packet(&showing, &parsed) == 0 && parsed == 12345,
        "non-refresh magic rejected without mutating output");

  // Out-of-range periods must be rejected without clobbering existing state.
  const DisplayPacket too_short = {kDisplayRefresh, kDisplayRefreshPeriodMinNs - 1, 0, 0, 0};
  check(display_parse_refresh_packet(&too_short, &parsed) == 0 && parsed == 12345,
        "below-min period rejected");

  const DisplayPacket too_long = {kDisplayRefresh, kDisplayRefreshPeriodMaxNs + 1, 0, 0, 0};
  check(display_parse_refresh_packet(&too_long, &parsed) == 0 && parsed == 12345,
        "above-max period rejected");

  const DisplayPacket one_sec = {kDisplayRefresh, 1000000000u, 0, 0, 0};
  check(display_parse_refresh_packet(&one_sec, &parsed) == 0 && parsed == 12345,
        "1 Hz period rejected");

  const DisplayPacket high_bits = {kDisplayRefresh, 0, 1, 0, 0};
  check(display_parse_refresh_packet(&high_bits, &parsed) == 0 && parsed == 12345,
        "high-32-bit overflow period rejected");

  const DisplayPacket max_u64 = {kDisplayRefresh, 0xffffffffu, 0xffffffffu, 0, 0};
  check(display_parse_refresh_packet(&max_u64, &parsed) == 0 && parsed == 12345,
        "UINT64_MAX period rejected");
}

void test_period_clamping() {
  constexpr int64_t k120Hz = 8333333;
  constexpr int64_t k60Hz = 16666666;
  check(display_clamp_period_ns(k120Hz, 0) == k120Hz, "unset display period preserves guest period");
  check(display_clamp_period_ns(k120Hz, k120Hz) == k120Hz, "matching 120 Hz stays 120 Hz");
  check(display_clamp_period_ns(k120Hz, k60Hz) == k60Hz, "60 Hz thermal cap relaxes 120 Hz guest target");
  check(display_clamp_period_ns(k60Hz, k120Hz) == k60Hz, "120 Hz display never tightens 60 Hz guest target");
  check(display_clamp_period_ns(0, k60Hz) == 0, "zero guest period stays disabled");
  check(display_clamp_period_ns(-1, k60Hz) == -1, "negative guest period stays unchanged");
}

int64_t ms_since(std::chrono::steady_clock::time_point start) {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now() - start)
      .count();
}

void test_display_pace() {
  constexpr int64_t k120Hz = 8333333;
  constexpr int64_t k90Hz = 11111111;
  constexpr int64_t k60Hz = 16666666;
  constexpr int64_t kLongCapNs = 400000000;  // 400 ms synthetic cap for deterministic wakeup checks

  check(!DisplayPace::is_throttled(k120Hz, 0), "unset live period is not throttled");
  check(!DisplayPace::is_throttled(k120Hz, k120Hz), "matching 120 Hz is not throttled");
  check(!DisplayPace::is_throttled(k120Hz, k120Hz + k120Hz / 16), "minor jitter stays unthrottled");
  check(DisplayPace::is_throttled(k120Hz, k90Hz), "120 -> 90 Hz cap is throttled");
  check(DisplayPace::is_throttled(k120Hz, k60Hz), "120 -> 60 Hz cap is throttled");
  check(!DisplayPace::is_throttled(k60Hz, k120Hz), "faster display than guest is not throttled");

  struct Sink {
    std::mutex lock;
    std::condition_variable cv;
    bool block_first = false;
    bool entered_blocked = false;
    bool allow_unblock = false;
    struct Event {
      uint64_t name;
      uint64_t value;
      std::chrono::steady_clock::time_point at;
    };
    std::vector<Event> events;

    static void on_release(void* ctx, uint64_t name, uint64_t value) {
      auto* self = static_cast<Sink*>(ctx);
      std::unique_lock<std::mutex> hold(self->lock);
      if (self->block_first) {
        self->block_first = false;
        self->entered_blocked = true;
        self->cv.notify_all();
        self->cv.wait(hold, [&] { return self->allow_unblock; });
      }
      self->events.push_back({name, value, std::chrono::steady_clock::now()});
      self->cv.notify_all();
    }

    bool wait_count(size_t n, int timeout_ms = 500) {
      std::unique_lock<std::mutex> hold(lock);
      return cv.wait_for(hold, std::chrono::milliseconds(timeout_ms),
                         [&] { return events.size() >= n; });
    }

    std::vector<Event> snapshot() {
      std::lock_guard<std::mutex> hold(lock);
      return events;
    }

    void clear() {
      std::lock_guard<std::mutex> hold(lock);
      events.clear();
      block_first = false;
      entered_blocked = false;
      allow_unblock = false;
    }
  } sink;

  DisplayPace pace;
  pace.set_release_callback(&Sink::on_release, &sink);
  pace.set_active(true);
  pace.set_period(k120Hz);

  // Native 120 Hz never defers release.
  {
    const auto t0 = std::chrono::steady_clock::now();
    bool any_deferred = false;
    for (int i = 0; i < 6; ++i) any_deferred |= pace.defer_release(k120Hz, 1, static_cast<uint64_t>(i));
    check(!any_deferred && ms_since(t0) < 20, "native 120 Hz releases immediately without deferring");
  }

  // Throttled 120 -> 60 Hz: first frame releases immediately; next 3 return non-blocking and fire spaced at ~16.7 ms.
  pace.set_period(k60Hz);
  {
    const auto t0 = std::chrono::steady_clock::now();
    check(!pace.defer_release(k120Hz, 10, 1), "first throttled frame releases immediately");
    check(pace.defer_release(k120Hz, 10, 2), "second throttled frame defers release");
    check(pace.defer_release(k120Hz, 10, 3), "third throttled frame defers release");
    check(pace.defer_release(k120Hz, 10, 4), "fourth throttled frame defers release");
    check(ms_since(t0) < 15, "defer_release does not block caller thread");
    const bool fired = sink.wait_count(3, 300);
    check(fired, "three deferred 60 Hz releases fire");
    const auto ev = sink.snapshot();
    if (fired && ev.size() >= 3) {
      const auto span =
          std::chrono::duration_cast<std::chrono::milliseconds>(ev[2].at - t0).count();
      check(span >= 40 && span < 150 && ev[0].value == 2 && ev[1].value == 3 && ev[2].value == 4,
            "deferred 60 Hz releases fire in FIFO order over ~50 ms");
    }
  }

  // Step-down 90 -> 60 Hz with items already queued slows remaining releases to 60 Hz spacing.
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  sink.clear();
  pace.set_period(k90Hz);
  {
    const auto t0 = std::chrono::steady_clock::now();
    check(!pace.defer_release(k120Hz, 15, 1), "first 90 Hz frame releases immediately");
    check(pace.defer_release(k120Hz, 15, 2), "second 90 Hz frame queues");
    check(pace.defer_release(k120Hz, 15, 3), "third 90 Hz frame queues");
    check(pace.defer_release(k120Hz, 15, 4), "fourth 90 Hz frame queues");
    pace.set_period(k60Hz);
    const bool fired = sink.wait_count(3, 300);
    check(fired, "90 -> 60 Hz step-down fires all 3 queued releases");
    const auto ev = sink.snapshot();
    if (fired && ev.size() >= 3) {
      const auto span =
          std::chrono::duration_cast<std::chrono::milliseconds>(ev[2].at - t0).count();
      check(span >= 44 && span < 150, "90 -> 60 Hz step-down spaces queued items at ~60 Hz");
    }
  }

  // Idle gap longer than 2 periods re-anchors with immediate release on the first frame back.
  std::this_thread::sleep_for(std::chrono::milliseconds(40));
  sink.clear();
  check(!pace.defer_release(k120Hz, 20, 1), "first frame after idle gap releases immediately");

  // Recovery back to 120 Hz flushes queued releases immediately and keeps strict FIFO with concurrent kSwap.
  pace.set_active(false);
  pace.set_active(true);
  pace.set_period(kLongCapNs);
  sink.clear();
  sink.block_first = true;
  check(!pace.defer_release(k120Hz, 30, 1), "anchor frame before recovery check");
  check(pace.defer_release(k120Hz, 30, 2), "queued release waits under long cap");
  std::this_thread::sleep_for(std::chrono::milliseconds(15));
  {
    const auto recover_at = std::chrono::steady_clock::now();
    pace.set_period(k120Hz);
    bool entered = false;
    {
      std::unique_lock<std::mutex> hold(sink.lock);
      entered = sink.cv.wait_for(hold, std::chrono::milliseconds(150),
                                 [&] { return sink.entered_blocked; });
    }
    check(entered, "recovery to 120 Hz wakes worker immediately");
    bool caller_returned = false;
    std::thread caller([&] {
      const bool deferred = pace.defer_release(k120Hz, 30, 3);
      std::lock_guard<std::mutex> hold(sink.lock);
      caller_returned = !deferred;
      if (!deferred) sink.events.push_back({30, 3, std::chrono::steady_clock::now()});
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
      std::lock_guard<std::mutex> hold(sink.lock);
      check(!caller_returned, "unthrottled defer_release waits for in-flight worker callback");
      sink.allow_unblock = true;
    }
    sink.cv.notify_all();
    caller.join();
    const bool fired = sink.wait_count(2, 150);
    const auto ev = sink.snapshot();
    check(fired && ev.size() >= 2 && ev[0].value == 2 && ev[1].value == 3,
          "recovery flush preserves strict FIFO order with concurrent immediate release");
    if (fired && ev.size() >= 1) {
      const auto wake_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(ev[0].at - recover_at).count();
      check(wake_ms >= 0 && wake_ms < 200, "recovery flush completes promptly");
    }
  }

  // Hiding or disconnecting flushes queued releases immediately without stale anchor.
  pace.set_period(kLongCapNs);
  sink.clear();
  check(!pace.defer_release(k120Hz, 40, 1), "anchor frame before hide check");
  check(pace.defer_release(k120Hz, 40, 2), "queued release waits before hide");
  std::this_thread::sleep_for(std::chrono::milliseconds(15));
  {
    const auto hide_at = std::chrono::steady_clock::now();
    pace.set_active(false);
    const bool fired = sink.wait_count(1, 150);
    check(fired, "hiding display flushes queued release");
    const auto ev = sink.snapshot();
    if (fired && ev.size() >= 1) {
      const auto wake_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(ev[0].at - hide_at).count();
      check(wake_ms >= 0 && wake_ms < 150 && ev[0].value == 2,
            "hide flush wakes immediately");
    }
  }

  // begin_unname flushes only the target event, blocks deferral during and after teardown,
  // never waits on an unrelated in-flight release, and does not deadlock with stop().
  {
    struct Admitter {
      Sink* sink;
      std::mutex lock;
      std::set<uint64_t> live = {50, 60, 70};
      static void on_release(void* ctx, uint64_t name, uint64_t value) {
        Sink::on_release(static_cast<Admitter*>(ctx)->sink, name, value);
      }
      static bool admit(void* ctx, uint64_t name) {
        auto* self = static_cast<Admitter*>(ctx);
        std::lock_guard<std::mutex> hold(self->lock);
        return self->live.count(name) != 0;
      }
    } admitter{&sink};

    DisplayPace guarded;
    guarded.set_release_callback(&Admitter::on_release, &admitter, &Admitter::admit);
    guarded.set_active(true);
    guarded.set_period(kLongCapNs);
    sink.clear();

    // Queue event 50 and event 60; begin_unname(50) flushes only 50 in FIFO order.
    check(!guarded.defer_release(k120Hz, 50, 1), "anchor frame before unname check");
    check(guarded.defer_release(k120Hz, 50, 2), "event 50 queues");
    check(guarded.defer_release(k120Hz, 60, 1), "event 60 queues");
    check(guarded.defer_release(k120Hz, 50, 3), "second event 50 queues");

    // Block begin_unname(50) in its callback while verifying:
    // (1) an unrelated begin_unname(70) returns immediately without blocking on 50,
    // (2) defer_release(50) is rejected during closing_,
    // (3) stop() with event 60 still queued completes cleanly once 50 unblocks (no deadlock).
    sink.block_first = true;
    std::thread unname_50([&] {
      guarded.begin_unname(50);
      {
        std::lock_guard<std::mutex> hold(admitter.lock);
        admitter.live.erase(50);
      }
      guarded.end_unname(50);
    });
    bool entered = false;
    {
      std::unique_lock<std::mutex> hold(sink.lock);
      entered = sink.cv.wait_for(hold, std::chrono::milliseconds(150),
                                 [&] { return sink.entered_blocked; });
    }
    check(entered, "begin_unname(50) starts flushing queued release");

    const auto unrelated_start = std::chrono::steady_clock::now();
    guarded.begin_unname(70);
    guarded.end_unname(70);
    check(ms_since(unrelated_start) < 50,
          "unrelated begin_unname does not wait for another event's in-flight release");

    // Start stop() while 50 is still in-flight and 60 is queued.
    std::thread stopper([&] { guarded.stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
      std::lock_guard<std::mutex> hold(sink.lock);
      sink.allow_unblock = true;
    }
    sink.cv.notify_all();
    unname_50.join();
    stopper.join();

    // After teardown completes (end_unname + erased from live), defer_release(50) is still rejected.
    check(!guarded.defer_release(k120Hz, 50, 4),
          "defer_release rejects event after teardown completes");

    const auto ev = sink.snapshot();
    check(ev.size() == 3 && ev[0].name == 50 && ev[0].value == 2 && ev[1].name == 50 &&
              ev[1].value == 3 && ev[2].name == 60 && ev[2].value == 1,
          "begin_unname and stop() flush all queued releases cleanly without deadlock");
  }

  // Also test pause between readiness and enqueue while unname closes and erases an event.
  {
    struct Admitter {
      Sink* sink;
      std::mutex lock;
      std::set<uint64_t> live = {80};
      static void on_release(void* ctx, uint64_t name, uint64_t value) {
        Sink::on_release(static_cast<Admitter*>(ctx)->sink, name, value);
      }
      static bool admit(void* ctx, uint64_t name) {
        auto* self = static_cast<Admitter*>(ctx);
        std::lock_guard<std::mutex> hold(self->lock);
        return self->live.count(name) != 0;
      }
    } admitter{&sink};

    DisplayPace race_pace;
    race_pace.set_release_callback(&Admitter::on_release, &admitter, &Admitter::admit);
    race_pace.set_active(true);
    race_pace.set_period(kLongCapNs);
    sink.clear();

    // Anchor on event 80 so a second swap would normally defer.
    check(!race_pace.defer_release(k120Hz, 80, 1), "anchor on event 80");
    // Unname runs between readiness check and defer_release: closing_ rejects during teardown,
    // and admit() rejects after end_unname once erased from live.
    race_pace.begin_unname(80);
    check(!race_pace.defer_release(k120Hz, 80, 2),
          "defer_release rejects admission while event is closing");
    {
      std::lock_guard<std::mutex> hold(admitter.lock);
      admitter.live.erase(80);
    }
    race_pace.end_unname(80);
    check(!race_pace.defer_release(k120Hz, 80, 3),
          "defer_release rejects admission after event is erased and end_unname completes");
  }
}

}  // namespace

int main() {
  test_refresh_rate_conversion();
  test_refresh_rate_selection();
  test_display_switch_transitions();
  test_frame_flow_detection();
  test_packet_encoding_and_validation();
  test_period_clamping();
  test_display_pace();
  if (failures) {
    fprintf(stderr, "%d failed\n", failures);
    return 1;
  }
  printf("all passed\n");
  return 0;
}
