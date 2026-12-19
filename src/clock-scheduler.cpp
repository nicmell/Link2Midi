#include "clock-scheduler.hpp"

#include <ableton/Link.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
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

constexpr std::size_t kEventCapacity = 512;

constexpr std::uint8_t kTimingClock = 0xF8;
constexpr std::uint8_t kStart = 0xFA;
constexpr std::uint8_t kStop = 0xFC;

std::int64_t ceilToMultiple(std::int64_t value, std::int64_t step) {
  const auto remainder = ((value % step) + step) % step;
  return remainder == 0 ? value : value + (step - remainder);
}

double beatOfClock(std::int64_t clock) {
  return static_cast<double>(clock) / kClocksPerBeat;
}

} // namespace

std::uint8_t statusByte(MidiMessage message) {
  switch (message) {
  case MidiMessage::Clock:
    return kTimingClock;
  case MidiMessage::Start:
    return kStart;
  case MidiMessage::Stop:
    return kStop;
  }
  std::unreachable();
}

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
  return ClockTiming{timing, std::llround(clocks)};
}

ClockScheduler::ClockScheduler(const ClockTiming &timing) : m_timing{timing} {
  m_events.reserve(kEventCapacity);
  m_waiting.reserve(kEventCapacity);
}

std::span<const MidiEvent>
ClockScheduler::advance(const ableton::Link::SessionState &session,
                        Window window) {
  m_events.assign(m_waiting.begin(), m_waiting.end());
  m_waiting.clear();
  const auto waited = std::ssize(m_events);
  std::int64_t nextClock = 0;
  if (m_nextClock.has_value() && onGrid(session, window, *m_nextClock)) {
    nextClock = *m_nextClock;
  } else {
    const double beatNow = session.beatAtTime(window.begin + m_timing.offset(),
                                              m_timing.quantum());
    nextClock =
        static_cast<std::int64_t>(std::floor(beatNow * kClocksPerBeat)) + 1;
    if (std::holds_alternative<Playing>(m_transport)) {
      m_events.push_back({.message = MidiMessage::Stop, .time = window.begin});
    }
    m_transport = Stopped{};
  }
  const auto stop = followTransport(session, window, nextClock);
  m_nextClock = sendClocks(session, window, nextClock);
  if (stop.has_value()) {
    m_events.insert(std::ranges::lower_bound(m_events.begin() + waited,
                                             m_events.end(), stop->time, {},
                                             &MidiEvent::time),
                    *stop);
  }
  keepGaps(window);
  return m_events;
}

std::optional<MidiEvent> ClockScheduler::finish(microseconds now) {
  const bool stopWaits =
      std::ranges::contains(m_waiting, MidiMessage::Stop, &MidiEvent::message);
  if (!std::holds_alternative<Playing>(m_transport) && !stopWaits) {
    return std::nullopt;
  }
  m_waiting.clear();
  m_transport = Stopped{};
  const auto time = afterLastEvent(now);
  m_lastTime = time;
  return MidiEvent{.message = MidiMessage::Stop, .time = time};
}

bool ClockScheduler::onGrid(const ableton::Link::SessionState &session,
                            Window window, std::int64_t nextClock) const {
  const double quantum = m_timing.quantum();
  const double beatNow =
      session.beatAtTime(window.begin + m_timing.offset(), quantum);
  const double beatHorizon =
      session.beatAtTime(window.end + m_timing.offset(), quantum);
  const double lead = beatOfClock(nextClock) - beatNow;
  return lead >= -kJumpTolerance &&
         lead <= beatHorizon - beatNow + kJumpTolerance;
}

std::optional<MidiEvent>
ClockScheduler::followTransport(const ableton::Link::SessionState &session,
                                Window window, std::int64_t nextClock) {
  if (!session.isPlaying()) {
    if (!std::holds_alternative<Playing>(m_transport)) {
      m_transport = Stopped{};
      return std::nullopt;
    }
    const auto stopTime = session.timeForIsPlaying() - m_timing.offset();
    if (stopTime >= window.end) {
      return std::nullopt;
    }
    m_transport = Stopped{};
    return MidiEvent{.message = MidiMessage::Stop,
                     .time = std::max(stopTime, window.begin)};
  }
  if (!std::holds_alternative<Stopped>(m_transport)) {
    return std::nullopt;
  }
  const double startBeat =
      session.beatAtTime(session.timeForIsPlaying(), m_timing.quantum());
  const auto startClock = static_cast<std::int64_t>(
      std::ceil((startBeat * kClocksPerBeat) - kClockTolerance));
  m_transport = Armed{.startClock = std::max(
                          ceilToMultiple(startClock, m_timing.clocksPerBar()),
                          ceilToMultiple(nextClock, m_timing.clocksPerBar()))};
  return std::nullopt;
}

std::int64_t
ClockScheduler::sendClocks(const ableton::Link::SessionState &session,
                           Window window, std::int64_t nextClock) {
  for (;; ++nextClock) {
    const auto sendTime =
        session.timeAtBeat(beatOfClock(nextClock), m_timing.quantum()) -
        m_timing.offset();
    if (const auto *armed = std::get_if<Armed>(&m_transport);
        armed != nullptr && armed->startClock == nextClock) {
      // A receiver counts the first clock after Start as the first of the
      // song.
      const auto startTime = sendTime - kMinimumGap;
      if (startTime >= window.end) {
        return nextClock;
      }
      m_events.push_back({.message = MidiMessage::Start,
                          .time = std::max(startTime, window.begin)});
      m_transport = Playing{};
    }
    if (sendTime >= window.end) {
      return nextClock;
    }
    m_events.push_back({.message = MidiMessage::Clock,
                        .time = std::max(sendTime, window.begin)});
  }
}

void ClockScheduler::keepGaps(Window window) {
  for (auto event = m_events.begin(); event != m_events.end(); ++event) {
    const auto time = afterLastEvent(std::max(event->time, window.begin));
    if (time >= window.end) {
      m_waiting.assign(event, m_events.end());
      m_events.erase(event, m_events.end());
      return;
    }
    event->time = time;
    m_lastTime = time;
  }
}

microseconds ClockScheduler::afterLastEvent(microseconds time) const {
  return m_lastTime.has_value() ? std::max(time, *m_lastTime + kMinimumGap)
                                : time;
}

void startOnNextBar(ableton::Link::SessionState &session, microseconds now,
                    double quantum) {
  const double bar =
      std::ceil(session.beatAtTime(now + kStartLead, quantum) / quantum) *
      quantum;
  session.setIsPlaying(true, session.timeAtBeat(bar, quantum));
}

} // namespace link2midi
