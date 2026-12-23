// SPDX-License-Identifier: GPL-3.0-or-later
#include <cassert>
#include <cstdio>
#include <string>

#include "../../kernel/carplay_touch.h"

using namespace idroid::carplay;

int main() {
  std::string uuid = "12345678-9abC-4000-8000-0123456789ab";
  constexpr auto producer = "/usr/libexec/airplayd";
  assert(accepts_display(producer, "AirPlay", true, uuid));
  assert(!accepts_display("/private/tmp/airplayd", "AirPlay", true, uuid));
  assert(!accepts_display(producer, "USB", true, uuid));
  assert(!accepts_display(producer, "AirPlay", false, uuid));
  assert(!accepts_display(producer, "AirPlay", true, "00000000-0000-0000-0000-000000000000"));
  assert(!accepts_display(producer, "AirPlay", true, uuid + '0'));
  assert(!accepts_display(producer, "AirPlay", true, uuid.substr(1)));
  uuid[8] = 'a';
  assert(!accepts_display(producer, "AirPlay", true, uuid));
  uuid[8] = '-';
  uuid[9] = '\0';
  assert(!accepts_display(producer, "AirPlay", true, uuid));

  // A stalled reader must see the final lift even when the ring wraps.
  TouchQueue queue{};
  TouchFrame frame{};
  assert(!queue.push(0, frame));
  int first = queue.attach(11);
  for (unsigned round = 0; round < 2; ++round) {
    for (unsigned i = 0; i < TouchQueue::capacity + 8; ++i)
      assert(queue.push(first, {{{true, 0.5f, 0.5f}, {true, 0.25f, 0.25f}}, i}));
    assert(queue.push(first, {}));
    for (unsigned i = 0; i + 1 < TouchQueue::capacity; ++i) {
      assert(queue.pop(frame) && frame.finger[0].down && frame.finger[1].down);
      assert(frame.time_ns == i);
    }
    assert(queue.pop(frame) && !frame.finger[0].down && !frame.finger[1].down);
    assert(!queue.pop(frame));
    assert(queue.push(first, {}) && queue.pop(frame));  // shift the next wrap
  }
  assert(queue.push(first, {}));
  int second = queue.attach(12);
  int wakes = 0;
  auto wake = [&] { ++wakes; };
  assert(first != second && !queue.pop(frame));
  assert(!queue.push(first, {}) && !queue.detach(first, wake));
  assert(!queue.release_process(11, wake) && wakes == 0);
  assert(queue.push(second, {}) && queue.pop(frame));
  assert(queue.push(second, {}) && queue.detach(second, wake));
  assert(!queue.release_process(12, wake) && wakes == 1);
  assert(!queue.pop(frame) && !queue.push(second, {}));

  // HID touchscreen descriptor reported by the 1920x1080 TV receiver.
  static constexpr uint8_t bytes[] = {
      0x05, 0x0d, 0x09, 0x04, 0xa1, 0x01, 0x05, 0x0d, 0x09, 0x22, 0xa1, 0x02,
      0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0x15, 0x00, 0x25, 0x01,
      0x09, 0x33, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95, 0x07, 0x81, 0x03,
      0x05, 0x01, 0x26, 0x80, 0x07, 0x09, 0x30, 0x75, 0x10, 0x95, 0x01, 0x81,
      0x02, 0x26, 0x38, 0x04, 0x09, 0x31, 0x81, 0x02, 0xc0, 0x05, 0x0d, 0x09,
      0x22, 0xa1, 0x02, 0x09, 0x38, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02, 0x15,
      0x00, 0x25, 0x01, 0x09, 0x33, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02, 0x95,
      0x07, 0x81, 0x03, 0x05, 0x01, 0x26, 0x80, 0x07, 0x09, 0x30, 0x75, 0x10,
      0x95, 0x01, 0x81, 0x02, 0x26, 0x38, 0x04, 0x09, 0x31, 0x81, 0x02, 0xc0,
      0xc0,
  };
  static_assert(sizeof bytes == 109);
  std::string descriptor(reinterpret_cast<const char*>(bytes), sizeof bytes);
  TouchLayout layout;
  assert(parse_descriptor(descriptor, &layout));
  assert(layout.width == 1920 && layout.height == 1080);
  assert(!parse_descriptor(descriptor, nullptr));
  assert(!parse_descriptor(descriptor + 'x', &layout));
  for (size_t i = 0; i < descriptor.size(); ++i) {
    assert(!parse_descriptor(std::string_view(descriptor).substr(0, i), &layout));
    descriptor[i] ^= 1;  // Every item matters, including matching maxima.
    assert(!parse_descriptor(descriptor, &layout));
    descriptor[i] ^= 1;
  }
  assert(layout.width == 1920 && layout.height == 1080);
  Contact contacts[2]{};
  std::string report("\x00\x01\xa5\x06\xb2\x01\x01\x00\x00\x00\x00\x00", 12);
  assert(decode_report(layout, report, contacts));
  assert(contacts[0].down && contacts[0].x == 1701.f / 1920 && contacts[0].y == 434.f / 1080);
  assert(!contacts[1].down);
  report.assign("\x00\x01\xc0\x03\x1c\x02\x01\x01\x80\x07\x38\x04", 12);
  assert(decode_report(layout, report, contacts));
  assert(contacts[0].down && contacts[0].x == .5f && contacts[0].y == .5f);
  assert(contacts[1].down && contacts[1].x == 1 && contacts[1].y == 1);
  report[1] = 0;
  assert(!decode_report({}, report, contacts));
  assert(!decode_report(layout, report + 'x', contacts));
  for (size_t i = 0; i < report.size(); ++i)
    assert(!decode_report(layout, std::string_view(report).substr(0, i), contacts));
  for (int i : {0, 6, 7, 8, 10}) {  // wrong slot, nonzero padding or beyond X/Y maximum
    std::string bad = report;
    ++bad[i];
    assert(!decode_report(layout, bad, contacts));
    assert(contacts[0].down && contacts[1].down);
  }
  assert(decode_report(layout, report, contacts) && !contacts[0].down && contacts[1].down);
  for (int i : {39, 90}) {
    descriptor[i] = 0;
    descriptor[i + 1] = 5;
  }
  assert(parse_descriptor(descriptor, &layout) && layout.width == 1280);
  descriptor[40] = descriptor[91] = 0;
  assert(!parse_descriptor(descriptor, &layout));
  puts("CarPlay touchscreen: HID layout, two-finger reports and bounds passed");
}
