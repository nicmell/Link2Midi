#include "clock-scheduler.hpp"

#include <catch.hpp>

#include <charconv>
#include <chrono>
#include <cmath>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>

namespace {

// The number between `marker` and the next ';' in a file of the repository.
double numberAfter(const std::string &relativePath, std::string_view marker) {
  const std::ifstream file{std::string{LINK2MIDI_SOURCE_DIR} + "/" +
                           relativePath};
  std::stringstream contents;
  contents << file.rdbuf();
  const std::string text = contents.str();
  const auto start = text.find(marker);
  REQUIRE(start != std::string::npos);
  const auto valueStart = start + marker.size();
  const auto valueEnd = text.find(';', valueStart);
  REQUIRE(valueEnd != std::string::npos);
  const std::string_view value =
      std::string_view{text}.substr(valueStart, valueEnd - valueStart);
  double number = 0.0;
  const auto parsed = std::from_chars(std::to_address(value.begin()),
                                      std::to_address(value.end()), number);
  REQUIRE(parsed.ec == std::errc{});
  return number;
}

} // namespace

TEST_CASE("link2midi and the sclang scripts start on the same bar line") {
  const auto lead = std::chrono::duration<double>{link2midi::kStartLead};
  CHECK(numberAfter("examples/sync.scd", "startLead = ") ==
        Approx(lead.count()));
  CHECK(numberAfter("tools/linkclock-test.scd", "startLead = ") ==
        Approx(lead.count()));
}

TEST_CASE("clockprobe and the sclang test script use the same OSC port") {
  CHECK(std::llround(numberAfter("tools/clockprobe.cpp", "kOscPort = ")) ==
        std::llround(numberAfter("tools/linkclock-test.scd", "probePort = ")));
}
