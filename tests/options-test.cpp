#include "options.hpp"

#include <catch.hpp>

#include <initializer_list>
#include <string_view>
#include <vector>

namespace {

bool accepts(std::initializer_list<std::string_view> arguments) {
  const std::vector<std::string_view> list{arguments};
  return link2midi::Options::parse(list).has_value();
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

TEST_CASE("A tempo outside the 20 to 999 BPM of Link is rejected") {
  CHECK_FALSE(accepts({"--all", "--bpm", "19"}));
  CHECK_FALSE(accepts({"--all", "--bpm", "1000"}));
}
