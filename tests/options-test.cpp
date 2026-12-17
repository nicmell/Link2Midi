#include "options.hpp"

#include <catch.hpp>

#include <array>
#include <initializer_list>
#include <string_view>
#include <vector>

namespace {

using link2midi::Options;
using link2midi::Program;

bool accepts(std::initializer_list<std::string_view> arguments,
             Program program = Program::CoreMidi) {
  const std::vector<std::string_view> list{arguments};
  return Options::parse(list, program).has_value();
}

} // namespace

TEST_CASE("A tempo that is not a number is rejected") {
  CHECK(accepts({"--all", "--bpm", "120"}));
  CHECK_FALSE(accepts({"--all", "--bpm", "abc"}));
  CHECK_FALSE(accepts({"--all", "--bpm", "120x"}));
}

TEST_CASE("A lookahead of zero or less is rejected") {
  CHECK(accepts({"--all", "--lookahead-ms", "20"}));
  CHECK_FALSE(accepts({"--all", "--lookahead-ms", "0"}));
  CHECK_FALSE(accepts({"--all", "--lookahead-ms", "-5"}));
}

TEST_CASE("link2midi-jack refuses --lookahead-ms") {
  CHECK(accepts({"--all", "--offset-ms", "5"}, Program::Jack));
  CHECK_FALSE(accepts({"--all", "--lookahead-ms", "20"}, Program::Jack));
}

TEST_CASE("A tempo outside the 20 to 999 BPM of Link is rejected") {
  CHECK_FALSE(accepts({"--all", "--bpm", "19"}));
  CHECK_FALSE(accepts({"--all", "--bpm", "1000"}));
}

TEST_CASE("A --dest that an alias of a port contains selects the port") {
  const std::vector<std::string_view> arguments{"--dest", "Midi-Through"};
  const auto options = Options::parse(arguments, Program::Jack);
  REQUIRE(options.has_value());
  constexpr std::array<std::string_view, 3> through{
      "system:midi_playback_1", "alsa_pcm:Midi-Through/midi_capture_1",
      "Midi-Through:midi/capture_1"};
  constexpr std::array<std::string_view, 3> adapter{
      "system:midi_playback_2", "alsa_pcm:USB-MIDI/midi_capture_1",
      "USB-MIDI:midi/capture_1"};

  CHECK(options->selects(through));
  CHECK_FALSE(options->selects(adapter));
}
