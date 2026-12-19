#pragma once

#include <ableton/Link.hpp>

#include <chrono>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace link2midi {

/// MIDI clocks per quarter note. One Link beat is one quarter note.
inline constexpr int kClocksPerBeat = 24;

/// The least time from a start request to the bar line where the transport
/// starts.
inline constexpr std::chrono::milliseconds kStartLead{300};

/// The time from Start to the clock of the start bar.
inline constexpr std::chrono::milliseconds kMinimumGap{2};

/// The values of a ClockTiming before ClockTiming::create checks them.
struct UncheckedTiming {
  double quantum;
  std::chrono::microseconds offset;
};

/// The quantum in beats, and how much earlier than the Link timeline the
/// events reach the devices.
class ClockTiming {
public:
  [[nodiscard]] static std::expected<ClockTiming, std::string>
  create(const UncheckedTiming &timing);

  [[nodiscard]] double quantum() const { return m_timing.quantum; }
  [[nodiscard]] std::int64_t clocksPerBar() const { return m_clocksPerBar; }
  [[nodiscard]] std::chrono::microseconds offset() const {
    return m_timing.offset;
  }

private:
  ClockTiming(const UncheckedTiming &timing, std::int64_t clocksPerBar)
      : m_timing{timing}, m_clocksPerBar{clocksPerBar} {}

  UncheckedTiming m_timing;
  std::int64_t m_clocksPerBar;
};

/// A MIDI message that link2midi sends.
enum class MidiMessage : std::uint8_t { Clock, Start, Stop };

/// The status byte of the message.
[[nodiscard]] std::uint8_t statusByte(MidiMessage message);

/// A MIDI message and the host time at which it reaches the devices.
struct MidiEvent {
  MidiMessage message;
  std::chrono::microseconds time;
};

/// The host times from begin up to end, without end.
struct Window {
  std::chrono::microseconds begin;
  std::chrono::microseconds end;
};

/// Turns the timeline and the transport of a Link session into MIDI clock,
/// Start and Stop events.
class ClockScheduler {
public:
  explicit ClockScheduler(const ClockTiming &timing);

  /// The events due before the end of the window that no earlier call
  /// returned, in time order. An event due before the window goes at its
  /// begin. The span is valid until the next call.
  [[nodiscard]] std::span<const MidiEvent>
  advance(const ableton::Link::SessionState &session, Window window);

  /// The Stop at now that ends the playback of the device, if it plays.
  [[nodiscard]] std::optional<MidiEvent> finish(std::chrono::microseconds now);

private:
  struct Stopped {};
  struct Armed {
    std::int64_t startClock;
  };
  struct Playing {};

  [[nodiscard]] bool onGrid(const ableton::Link::SessionState &session,
                            Window window, std::int64_t nextClock) const;
  /// Updates the transport of the device to the session, and returns the
  /// Stop that the window holds.
  [[nodiscard]] std::optional<MidiEvent>
  followTransport(const ableton::Link::SessionState &session, Window window,
                  std::int64_t nextClock);
  [[nodiscard]] std::int64_t
  sendClocks(const ableton::Link::SessionState &session, Window window,
             std::int64_t nextClock);

  ClockTiming m_timing;
  std::optional<std::int64_t> m_nextClock;
  std::variant<Stopped, Armed, Playing> m_transport;
  std::vector<MidiEvent> m_events;
};

/// Starts the transport of the session on the first bar line at least
/// kStartLead after now.
void startOnNextBar(ableton::Link::SessionState &session,
                    std::chrono::microseconds now, double quantum);

} // namespace link2midi
