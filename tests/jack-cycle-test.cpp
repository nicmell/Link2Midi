#include "jack-cycle.hpp"

#include <catch.hpp>

#include <chrono>

namespace {

using link2midi::frameOf;
using link2midi::JackCycle;
using link2midi::windowOf;
using namespace std::chrono_literals;

// A period of 1024 frames at 48 kHz, as on the Pi.
constexpr JackCycle kCycle{
    .start = 1'000'000us, .next = 1'021'333us, .frames = 1024, .latency = 0};

} // namespace

TEST_CASE("With a playback latency of one period, a message due at the start "
          "of the next cycle goes to frame 0") {
  JackCycle cycle = kCycle;
  cycle.latency = cycle.frames;
  const auto window = windowOf(cycle);

  CHECK(window.begin <= cycle.next);
  CHECK(cycle.next < window.end);
  CHECK(frameOf(cycle, cycle.next) == 0);
}

TEST_CASE("A message due 1 us before the end of the window goes to the last "
          "frame") {
  CHECK(frameOf(kCycle, windowOf(kCycle).end - 1us) == kCycle.frames - 1);
}
