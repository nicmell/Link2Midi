#include "clock-scheduler.hpp"

#include <ableton/Link.hpp>
#include <catch.hpp>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using link2midi::ClockScheduler;
using link2midi::ClockTiming;
using link2midi::MidiEvent;
using link2midi::MidiMessage;
using SessionState = ableton::Link::SessionState;
using std::chrono::microseconds;
using namespace std::chrono_literals;

constexpr double kQuantum = 4.0;

ClockTiming timing(microseconds offset) {
  auto result = ClockTiming::create(
      {.quantum = kQuantum, .lookahead = 20ms, .offset = offset});
  REQUIRE(result.has_value());
  return *result;
}

std::vector<MidiEvent> run(ClockScheduler &scheduler,
                           const SessionState &session,
                           std::pair<microseconds, microseconds> interval,
                           std::span<const microseconds> steps) {
  std::vector<MidiEvent> events;
  std::size_t step = 0;
  for (auto now = interval.first; now <= interval.second;
       now += steps[step++ % steps.size()]) {
    std::ranges::copy(scheduler.advance(session, now),
                      std::back_inserter(events));
  }
  return events;
}

std::vector<MidiEvent> runEveryMillisecond(ClockScheduler &scheduler,
                                           const SessionState &session,
                                           double fromBeat, double toBeat) {
  constexpr std::array steps{microseconds{1ms}};
  return run(scheduler, session,
             {session.timeAtBeat(fromBeat, kQuantum),
              session.timeAtBeat(toBeat, kQuantum)},
             steps);
}

std::vector<MidiEvent> only(const std::vector<MidiEvent> &events,
                            MidiMessage message) {
  std::vector<MidiEvent> matching;
  std::ranges::copy_if(
      events, std::back_inserter(matching),
      [message](const MidiEvent &event) { return event.message == message; });
  return matching;
}

double startLeadOf(const std::string &relativePath) {
  const std::ifstream file{std::string{LINK2MIDI_SOURCE_DIR} + "/" +
                           relativePath};
  std::stringstream contents;
  contents << file.rdbuf();
  const std::string text = contents.str();
  constexpr std::string_view assignment = "startLead = ";
  const auto start = text.find(assignment);
  REQUIRE(start != std::string::npos);
  const auto valueStart = start + assignment.size();
  const auto valueEnd = text.find(';', valueStart);
  REQUIRE(valueEnd != std::string::npos);
  double seconds = 0.0;
  const std::string_view value =
      std::string_view{text}.substr(valueStart, valueEnd - valueStart);
  const auto parsed = std::from_chars(std::to_address(value.begin()),
                                      std::to_address(value.end()), seconds);
  REQUIRE(parsed.ec == std::errc{});
  return seconds;
}

} // namespace

TEST_CASE("A quantum of zero beats is rejected") {
  CHECK_FALSE(
      ClockTiming::create({.quantum = 0.0, .lookahead = 20ms, .offset = 0us})
          .has_value());
}

TEST_CASE("A quantum that is not a whole number of clocks is rejected") {
  CHECK_FALSE(
      ClockTiming::create({.quantum = 4.1, .lookahead = 20ms, .offset = 0us})
          .has_value());
}

TEST_CASE("A lookahead of zero or less is rejected") {
  CHECK_FALSE(ClockTiming::create(
                  {.quantum = kQuantum, .lookahead = 0us, .offset = 0us})
                  .has_value());
  CHECK_FALSE(ClockTiming::create(
                  {.quantum = kQuantum, .lookahead = -5ms, .offset = 0us})
                  .has_value());
}

TEST_CASE("Start goes out once, with the clock of the first bar line after "
          "the transport start, earlier by the offset") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(5ms)};
  session.setIsPlaying(true, session.timeAtBeat(8.5, kQuantum));

  const auto starts = only(runEveryMillisecond(scheduler, session, 5.0, 13.0),
                           MidiMessage::StartAndClock);

  REQUIRE(starts.size() == 1);
  CHECK(starts.front().time == session.timeAtBeat(12.0, kQuantum) - 5ms);
}

TEST_CASE("Steps of any length below the lookahead send each clock once, "
          "20833 us apart at 120 BPM") {
  const ableton::Link link{120.0};
  const auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  constexpr std::array steps{microseconds{1ms}, microseconds{7ms},
                             microseconds{300us}, microseconds{19ms}};

  const auto events = run(
      scheduler, session,
      {session.timeAtBeat(1.0, kQuantum), session.timeAtBeat(3.0, kQuantum)},
      steps);

  std::vector<microseconds> times;
  for (const auto &event : only(events, MidiMessage::Clock)) {
    if (event.time >= session.timeAtBeat(1.5, kQuantum) &&
        event.time < session.timeAtBeat(2.5, kQuantum)) {
      times.push_back(event.time);
    }
  }
  REQUIRE(times.size() == 24);
  for (std::size_t index = 1; index < times.size(); ++index) {
    const auto gap = times[index] - times[index - 1];
    CHECK(gap >= 20832us);
    CHECK(gap <= 20834us);
  }
}

TEST_CASE("A jump of the timeline while the device plays stops it and starts "
          "it again on the next bar line") {
  const double jump = GENERATE(1.0, -1.0);
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 5.0),
               MidiMessage::StartAndClock)
              .size() == 1);

  const auto jumpTime = session.timeAtBeat(5.0, kQuantum);
  session.forceBeatAtTime(5.0 + jump, jumpTime, kQuantum);
  const auto events =
      runEveryMillisecond(scheduler, session, 5.0 + jump + 0.001, 9.0);

  REQUIRE_FALSE(events.empty());
  CHECK(events.front().message == MidiMessage::Stop);
  const auto starts = only(events, MidiMessage::StartAndClock);
  REQUIRE(starts.size() == 1);
  CHECK(starts.front().time == session.timeAtBeat(8.0, kQuantum));
}

TEST_CASE("A transport stop goes out at the stop time, earlier by the offset") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(5ms)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 5.0),
               MidiMessage::StartAndClock)
              .size() == 1);

  session.setIsPlaying(false, session.timeAtBeat(10.0, kQuantum));
  const auto stops = only(runEveryMillisecond(scheduler, session, 5.001, 6.0),
                          MidiMessage::Stop);

  REQUIRE(stops.size() == 1);
  CHECK(stops.front().time == session.timeAtBeat(10.0, kQuantum) - 5ms);
}

TEST_CASE("Finishing while the device plays stops it") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 5.0),
               MidiMessage::StartAndClock)
              .size() == 1);

  const auto now = session.timeAtBeat(5.001, kQuantum);
  const auto stop = scheduler.finish(now);

  REQUIRE(stop.has_value());
  CHECK(stop->message == MidiMessage::Stop);
  CHECK(stop->time == now);
}

TEST_CASE("A start requested 250 ms before a bar line waits for the next "
          "bar line") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();

  link2midi::startOnNextBar(session, session.timeAtBeat(3.5, kQuantum),
                            kQuantum);

  CHECK(session.isPlaying());
  CHECK(session.timeForIsPlaying() == session.timeAtBeat(8.0, kQuantum));
}

TEST_CASE("link2midi and the sclang scripts start on the same bar line") {
  const auto lead = std::chrono::duration<double>{link2midi::kStartLead};
  CHECK(startLeadOf("examples/sync.scd") == Approx(lead.count()));
  CHECK(startLeadOf("tools/linkclock-test.scd") == Approx(lead.count()));
}
