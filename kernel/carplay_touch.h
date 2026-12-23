// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string_view>

namespace idroid::carplay {

struct TouchLayout {
  uint16_t width = 0, height = 0;
};

struct Contact {
  bool down;
  float x, y;
};

inline bool accepts_display(std::string_view executable, std::string_view transport,
                            bool car_device, std::string_view uuid) {
  if (executable != "/usr/libexec/airplayd" || transport != "AirPlay" || !car_device || uuid.size() != 36)
    return false;
  bool nonzero = false;
  for (size_t i = 0; i < uuid.size(); ++i) {
    char ch = uuid[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (ch != '-') return false;
      continue;
    }
    if (!(ch >= '0' && ch <= '9') && !(ch >= 'A' && ch <= 'F') && !(ch >= 'a' && ch <= 'f'))
      return false;
    nonzero |= ch != '0';
  }
  return nonzero;
}

// Protected by the shared user-device lock. Connection state is separate
// from buffered input so neither an unplug nor the final lift can be lost.
struct TouchFrame {
  Contact finger[2];
  uint64_t time_ns;  // monotonic time of receipt, before a possible queue stall
};

struct TouchQueue {
  static constexpr unsigned capacity = 64;
  TouchFrame frames[capacity];
  unsigned head, count;
  int source, last_source;
  int32_t producer_pid;  // guest PID, retained until the reader has been woken

  // A new connection can replace the old one before its close arrives.
  // Never reuse buffered touches or let a stale close detach the replacement.
  int attach(int32_t pid) {
    producer_pid = pid;
    last_source = last_source == INT32_MAX ? 1 : last_source + 1;
    source = last_source;
    head = count = 0;
    return source;
  }

  // A reaper may recover the shared lock after the producer cleared
  // source but died during wake. Repeat the wake in that case as well.
  bool release_process(int32_t pid, auto wake) {
    if (pid <= 0 || pid != producer_pid) return false;
    source = 0;
    head = count = 0;
    wake();
    producer_pid = 0;
    return true;
  }

  bool detach(int owner, auto wake) {
    return owner && owner == source && release_process(producer_pid, wake);
  }

  bool push(int owner, const TouchFrame& frame) {
    if (!owner || owner != source) return false;
    // Both contacts are absolute. If the reader stalls, retain the leading
    // edges and replace the final snapshot with the most recent one.
    if (count < capacity) ++count;
    frames[(head + count - 1) % capacity] = frame;
    return true;
  }

  bool pop(TouchFrame& frame) {
    if (!count) return false;
    frame = frames[head];
    head = (head + 1) % capacity;
    --count;
    return true;
  }
};

inline uint16_t read_le16(const char* p) {
  return static_cast<uint8_t>(p[0]) | (static_cast<uint8_t>(p[1]) << 8);
}

// Wire layout observed on a CarPlay receiver and checked against xcertplay
// 1.2.1, AirPlayHid.kt (multitouchDescriptor and touchReport). Accept only
// the two-finger absolute touchscreen, with the same logical maxima per finger.
inline bool parse_descriptor(std::string_view descriptor, TouchLayout* out) {
  if (!out || descriptor.size() != 109) return false;
  auto take = [&](std::initializer_list<uint8_t> items) {
    for (uint8_t item : items) {
      if (descriptor.empty() || static_cast<uint8_t>(descriptor.front()) != item) return false;
      descriptor.remove_prefix(1);
    }
    return true;
  };
  auto maximum = [&](uint16_t& value) {
    if (!take({0x26}) || descriptor.size() < 2) return false;
    value = read_le16(descriptor.data());
    descriptor.remove_prefix(2);
    return value != 0;
  };
  if (!take({0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01})) return false;  // Touch Screen
  TouchLayout layout;
  for (int i = 0; i < 2; ++i) {
    TouchLayout finger;
    if (!take({0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02}) ||               // Finger
        !take({0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02}) ||   // slot
        !take({0x15, 0x00, 0x25, 0x01, 0x09, 0x33, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02}) ||
        !take({0x95, 0x07, 0x81, 0x03}) ||                           // seven padding bits
        !take({0x05, 0x01}) || !maximum(finger.width) ||
        !take({0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02}) ||   // X
        !maximum(finger.height) || !take({0x09, 0x31, 0x81, 0x02, 0xc0})) return false;
    if (i && (finger.width != layout.width || finger.height != layout.height)) return false;
    layout = finger;
  }
  if (!take({0xc0}) || !descriptor.empty()) return false;
  *out = layout;
  return true;
}

// There is no report ID. Even a lifted finger retains its zero-based slot.
// Validate the full snapshot before updating either contact.
inline bool decode_report(const TouchLayout& layout, std::string_view report, Contact (&contacts)[2]) {
  if (!layout.width || !layout.height || report.size() != 12) return false;
  Contact next[2];
  for (int i = 0; i < 2; ++i) {
    const char* p = report.data() + 6 * i;
    if (p[0] != i || static_cast<uint8_t>(p[1]) > 1) return false;
    uint16_t x = read_le16(p + 2), y = read_le16(p + 4);
    if (x > layout.width || y > layout.height) return false;
    next[i] = {p[1] != 0, static_cast<float>(x) / layout.width, static_cast<float>(y) / layout.height};
  }
  contacts[0] = next[0];
  contacts[1] = next[1];
  return true;
}

}  // namespace idroid::carplay
