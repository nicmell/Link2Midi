#pragma once

#include "clock-scheduler.hpp"

#include <chrono>
#include <cstdint>

namespace link2midi {

/// A process cycle of JACK: the host times of its first frame and of the first
/// frame of the next cycle, its number of frames, and the playback latency of
/// the clock port in frames.
struct JackCycle {
  std::chrono::microseconds start;
  std::chrono::microseconds next;
  std::uint32_t frames;
  std::uint32_t latency;
};

/// The host times at which the messages that the cycle writes leave the port,
/// from its first frame up to the first frame of the next cycle.
[[nodiscard]] Window windowOf(const JackCycle &cycle);

/// The frame of the message that leaves the port at time, for a time in the
/// window of the cycle.
[[nodiscard]] std::uint32_t frameOf(const JackCycle &cycle,
                                    std::chrono::microseconds time);

} // namespace link2midi
