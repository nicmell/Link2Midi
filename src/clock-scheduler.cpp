#include "clock-scheduler.hpp"

#include <ableton/Link.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <ratio>
#include <string>
#include <variant>
#include <vector>

namespace link2midi {

namespace {

using std::chrono::microseconds;

// How far, in beats, the timeline can move under the clock before the device
// restarts on the next bar line.
constexpr double kJumpTolerance = 0.25;

// Keeps a start beat that lands on a clock from rounding up to the next clock.
constexpr double kClockTolerance = 1e-3;

constexpr double kWholeNumberTolerance = 1e-9;

std::int64_t ceilToMultiple(std::int64_t value, std::int64_t step) {
  const auto remainder = ((value % step) + step) % step;
  return remainder == 0 ? value : value + (step - remainder);
}

double beatOfClock(std::int64_t clock) {
  return static_cast<double>(clock) / kClocksPerBeat;
}

} // namespace

std::expected<ClockTiming, std::string>
ClockTiming::create(const UncheckedTiming &timing) {
  const double clocks = timing.quantum * kClocksPerBeat;
  const bool wholeClocks =
      std::isfinite(clocks) && clocks >= 1.0 &&
      clocks <= std::numeric_limits<std::int32_t>::max() &&
      std::abs(clocks - std::round(clocks)) < kWholeNumberTolerance;
  if (!wholeClocks) {
    return std::unexpected(std::format(
        "the quantum must be a number of beats above 0 that holds a whole "
        "number of MIDI clocks, 24 per beat, not {}",
        timing.quantum));
  }
  if (timing.lookahead <= microseconds::zero()) {
    return std::unexpected(std::format(
        "the lookahead must be above 0 ms, not {} ms",
        std::chrono::duration<double, std::milli>{timing.lookahead}.count()));
  }
  return ClockTiming{timing, std::llround(clocks)};
}

std::vector<MidiEvent>
ClockScheduler::advance(const ableton::Link::SessionState &session,
                        microseconds now) {
  std::vector<MidiEvent> events;
  std::int64_t nextClock = 0;
  if (m_nextClock.has_value() && onGrid(session, now, *m_nextClock)) {
    nextClock = *m_nextClock;
  } else {
    const double beatNow =
        session.beatAtTime(now + m_timing.offset(), m_timing.quantum());
    nextClock =
        static_cast<std::int64_t>(std::floor(beatNow * kClocksPerBeat)) + 1;
    if (std::holds_alternative<Playing>(m_transport)) {
      events.push_back({.message = MidiMessage::Stop, .time = now});
    }
    m_transport = Stopped{};
  }
  followTransport(session, now, nextClock, events);
  m_nextClock = sendClocks(session, now, nextClock, events);
  return events;
}

std::optional<MidiEvent> ClockScheduler::finish(microseconds now) {
  if (!std::holds_alternative<Playing>(m_transport)) {
    return std::nullopt;
  }
  m_transport = Stopped{};
  return MidiEvent{.message = MidiMessage::Stop, .time = now};
}

bool ClockScheduler::onGrid(const ableton::Link::SessionState &session,
                            microseconds now, std::int64_t nextClock) const {
  const double quantum = m_timing.quantum();
  const double beatNow = session.beatAtTime(now + m_timing.offset(), quantum);
  const double beatHorizon = session.beatAtTime(
      now + m_timing.lookahead() + m_timing.offset(), quantum);
  const double lead = beatOfClock(nextClock) - beatNow;
  return lead >= -kJumpTolerance &&
         lead <= beatHorizon - beatNow + kJumpTolerance;
}

void ClockScheduler::followTransport(const ableton::Link::SessionState &session,
                                     microseconds now, std::int64_t nextClock,
                                     std::vector<MidiEvent> &events) {
  if (!session.isPlaying()) {
    if (std::holds_alternative<Playing>(m_transport)) {
      events.push_back(
          {.message = MidiMessage::Stop,
           .time =
               std::max(session.timeForIsPlaying() - m_timing.offset(), now)});
    }
    m_transport = Stopped{};
    return;
  }
  if (!std::holds_alternative<Stopped>(m_transport)) {
    return;
  }
  const double startBeat =
      session.beatAtTime(session.timeForIsPlaying(), m_timing.quantum());
  const auto startClock = static_cast<std::int64_t>(
      std::ceil((startBeat * kClocksPerBeat) - kClockTolerance));
  m_transport = Armed{.startClock = std::max(
                          ceilToMultiple(startClock, m_timing.clocksPerBar()),
                          ceilToMultiple(nextClock, m_timing.clocksPerBar()))};
}

std::int64_t
ClockScheduler::sendClocks(const ableton::Link::SessionState &session,
                           microseconds now, std::int64_t nextClock,
                           std::vector<MidiEvent> &events) {
  const auto horizon = now + m_timing.lookahead();
  for (;; ++nextClock) {
    const auto sendTime =
        session.timeAtBeat(beatOfClock(nextClock), m_timing.quantum()) -
        m_timing.offset();
    if (sendTime > horizon) {
      return nextClock;
    }
    const auto *armed = std::get_if<Armed>(&m_transport);
    const bool starts = armed != nullptr && armed->startClock == nextClock;
    events.push_back(
        {.message = starts ? MidiMessage::StartAndClock : MidiMessage::Clock,
         .time = std::max(sendTime, now)});
    if (starts) {
      m_transport = Playing{};
    }
  }
}

void startOnNextBar(ableton::Link::SessionState &session, microseconds now,
                    double quantum) {
  const double bar =
      std::ceil(session.beatAtTime(now + kStartLead, quantum) / quantum) *
      quantum;
  session.setIsPlaying(true, session.timeAtBeat(bar, quantum));
}

} // namespace link2midi
