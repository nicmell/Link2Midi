#include "options.hpp"

#include "clock-scheduler.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <expected>
#include <format>
#include <memory>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace link2midi {

namespace {

using std::chrono::microseconds;
using namespace std::chrono_literals;

constexpr double kMinBpm = 20.0;
constexpr double kMaxBpm = 999.0;
constexpr double kMaxMilliseconds = 1000.0;

constexpr std::string_view kCoreMidiUsage =
    "link2midi takes --list, --all, --dest NAME, --bpm BPM, --quantum BEATS, "
    "--lookahead-ms MS and --offset-ms MS";

constexpr std::string_view kJackUsage =
    "link2midi-jack takes --list, --all, --dest NAME, --bpm BPM, "
    "--quantum BEATS and --offset-ms MS";

struct UncheckedOptions {
  Command command = Command::Run;
  double bpm = 120.0;
  UncheckedTiming timing{.quantum = 4.0, .offset = 0us};
  microseconds lookahead = 20ms;
  bool allDestinations = false;
  std::vector<std::string> destinationNames;
};

std::expected<double, std::string> parseNumber(std::string_view name,
                                               std::string_view text) {
  double value = 0.0;
  const char *const first = std::to_address(text.begin());
  const char *const end = std::to_address(text.end());
  const auto [last, error] = std::from_chars(first, end, value);
  if (error != std::errc{} || last != end || !std::isfinite(value)) {
    return std::unexpected(
        std::format("{} must be a number, not \"{}\"", name, text));
  }
  return value;
}

std::expected<microseconds, std::string>
parseMilliseconds(std::string_view name, std::string_view text) {
  return parseNumber(name, text)
      .and_then(
          [&](double milliseconds) -> std::expected<microseconds, std::string> {
            if (std::abs(milliseconds) > kMaxMilliseconds) {
              return std::unexpected(
                  std::format("{} must be from -{} to {} ms, not \"{}\"", name,
                              kMaxMilliseconds, kMaxMilliseconds, text));
            }
            return std::chrono::round<microseconds>(
                std::chrono::duration<double, std::milli>{milliseconds});
          });
}

bool containsIgnoringCase(std::string_view haystack, std::string_view needle) {
  const auto equalIgnoringCase = [](unsigned char left, unsigned char right) {
    return std::tolower(left) == std::tolower(right);
  };
  return needle.empty() ||
         !std::ranges::search(haystack, needle, equalIgnoringCase).empty();
}

std::string_view usage(Program program) {
  return program == Program::CoreMidi ? kCoreMidiUsage : kJackUsage;
}

bool takesValue(std::string_view name, Program program) {
  return name == "--dest" || name == "--bpm" || name == "--quantum" ||
         name == "--offset-ms" ||
         (name == "--lookahead-ms" && program == Program::CoreMidi);
}

std::expected<void, std::string> readValue(UncheckedOptions &options,
                                           std::string_view name,
                                           std::string_view value) {
  if (name == "--dest") {
    options.destinationNames.emplace_back(value);
    return {};
  }
  if (name == "--bpm") {
    return parseTempo(value).transform([&](double bpm) { options.bpm = bpm; });
  }
  if (name == "--quantum") {
    return parseNumber(name, value).transform([&](double quantum) {
      options.timing.quantum = quantum;
    });
  }
  if (name == "--lookahead-ms") {
    return parseMilliseconds(name, value)
        .transform(
            [&](microseconds lookahead) { options.lookahead = lookahead; });
  }
  return parseMilliseconds(name, value).transform([&](microseconds offset) {
    options.timing.offset = offset;
  });
}

} // namespace

std::expected<Options, std::string>
Options::parse(std::span<const std::string_view> arguments, Program program) {
  UncheckedOptions unchecked;
  std::size_t index = 0;
  while (index < arguments.size()) {
    const std::string_view name = arguments[index];
    index += 1;
    if (name == "--list") {
      unchecked.command = Command::List;
    } else if (name == "--all") {
      unchecked.allDestinations = true;
    } else if (!takesValue(name, program)) {
      return std::unexpected(
          std::format("unknown option {}: {}", name, usage(program)));
    } else if (index == arguments.size()) {
      return std::unexpected(std::format("{} needs a value", name));
    } else {
      auto read = readValue(unchecked, name, arguments[index]);
      index += 1;
      if (!read) {
        return std::unexpected(read.error());
      }
    }
  }
  if (unchecked.lookahead <= microseconds::zero()) {
    return std::unexpected(std::format(
        "the lookahead must be above 0 ms, not {} ms",
        std::chrono::duration<double, std::milli>{unchecked.lookahead}
            .count()));
  }
  return ClockTiming::create(unchecked.timing)
      .transform([&](ClockTiming timing) {
        Options options{timing};
        options.m_command = unchecked.command;
        options.m_bpm = unchecked.bpm;
        options.m_lookahead = unchecked.lookahead;
        options.m_allDestinations = unchecked.allDestinations;
        options.m_destinationNames = std::move(unchecked.destinationNames);
        return options;
      });
}

bool Options::selects(std::span<const std::string_view> names) const {
  return m_allDestinations ||
         std::ranges::any_of(m_destinationNames, [&](const std::string &dest) {
           return std::ranges::any_of(names, [&](std::string_view name) {
             return containsIgnoringCase(name, dest);
           });
         });
}

std::expected<double, std::string> parseTempo(std::string_view text) {
  return parseNumber("the tempo", text)
      .and_then([&](double bpm) -> std::expected<double, std::string> {
        if (bpm < kMinBpm || bpm > kMaxBpm) {
          return std::unexpected(
              std::format("the tempo must be from {} to {} BPM, not \"{}\"",
                          kMinBpm, kMaxBpm, text));
        }
        return bpm;
      });
}

} // namespace link2midi
