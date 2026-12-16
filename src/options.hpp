#pragma once

#include "clock-scheduler.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace link2midi {

/// What link2midi does with the MIDI destinations.
enum class Command : std::uint8_t {
  /// Print the destinations and exit.
  List,
  /// Send the clock to the selected destinations.
  Run,
};

/// The program whose command line Options reads.
enum class Program : std::uint8_t {
  /// link2midi, which sends the clock through CoreMIDI.
  CoreMidi,
  /// link2midi-jack, a client of JACK.
  Jack,
};

/// The command line of link2midi or link2midi-jack, checked.
class Options {
public:
  /// Reads the arguments that follow the program name.
  [[nodiscard]] static std::expected<Options, std::string>
  parse(std::span<const std::string_view> arguments, Program program);

  [[nodiscard]] Command command() const { return m_command; }
  [[nodiscard]] double bpm() const { return m_bpm; }
  [[nodiscard]] const ClockTiming &timing() const { return m_timing; }
  /// How far ahead link2midi gives the events to CoreMIDI.
  [[nodiscard]] std::chrono::microseconds lookahead() const {
    return m_lookahead;
  }

  /// Whether --all, or a --dest that one of the names contains, selects the
  /// destination with these names: the name of a destination of CoreMIDI, or
  /// the name and the aliases of a port of JACK.
  [[nodiscard]] bool selects(std::span<const std::string_view> names) const;

private:
  explicit Options(const ClockTiming &timing) : m_timing{timing} {}

  Command m_command = Command::Run;
  double m_bpm = 0.0;
  ClockTiming m_timing;
  std::chrono::microseconds m_lookahead{};
  bool m_allDestinations = false;
  std::vector<std::string> m_destinationNames;
};

/// Reads a tempo in BPM, from 20 to 999 like Link.
[[nodiscard]] std::expected<double, std::string>
parseTempo(std::string_view text);

} // namespace link2midi
