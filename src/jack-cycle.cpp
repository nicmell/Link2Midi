#include "jack-cycle.hpp"

#include "clock-scheduler.hpp"

#include <chrono>
#include <cstdint>

namespace link2midi {

Window windowOf(const JackCycle &cycle) {
  const auto delay = (cycle.next - cycle.start) * cycle.latency / cycle.frames;
  return {.begin = cycle.start + delay, .end = cycle.next + delay};
}

std::uint32_t frameOf(const JackCycle &cycle, std::chrono::microseconds time) {
  const auto elapsed = time - windowOf(cycle).begin;
  return static_cast<std::uint32_t>(elapsed.count() * cycle.frames /
                                    (cycle.next - cycle.start).count());
}

} // namespace link2midi
