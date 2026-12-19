#include "allocation-count.hpp"
#include "clock-scheduler.hpp"

#include <ableton/Link.hpp>
#include <catch.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace {

using link2midi::ClockScheduler;
using link2midi::ClockTiming;
using link2midi::MidiEvent;
using link2midi::MidiMessage;
using link2midi::tests::allocationsOfThisThread;
using SessionState = ableton::Link::SessionState;
using std::chrono::microseconds;
using namespace std::chrono_literals;

constexpr double kQuantum = 4.0;
constexpr microseconds kLookahead = 20ms;
constexpr microseconds kGap = 2ms;

ClockTiming timing(microseconds offset) {
  auto result = ClockTiming::create({.quantum = kQuantum, .offset = offset});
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
    std::ranges::copy(
        scheduler.advance(session, {.begin = now, .end = now + kLookahead}),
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

std::vector<MidiEvent> runCycles(ClockScheduler &scheduler,
                                 const SessionState &session,
                                 std::pair<microseconds, microseconds> interval,
                                 microseconds length) {
  std::vector<MidiEvent> events;
  for (auto begin = interval.first; begin < interval.second; begin += length) {
    const link2midi::Window window{.begin = begin, .end = begin + length};
    for (const auto &event : scheduler.advance(session, window)) {
      CHECK(event.time >= window.begin);
      CHECK(event.time < window.end);
      events.push_back(event);
    }
  }
  return events;
}

std::vector<MidiEvent> only(const std::vector<MidiEvent> &events,
                            MidiMessage message) {
  std::vector<MidiEvent> matching;
  std::ranges::copy_if(
      events, std::back_inserter(matching),
      [message](const MidiEvent &event) { return event.message == message; });
  return matching;
}

} // namespace

TEST_CASE("A quantum of zero beats is rejected") {
  CHECK_FALSE(ClockTiming::create({.quantum = 0.0, .offset = 0us}).has_value());
}

TEST_CASE("A quantum that is not a whole number of clocks is rejected") {
  CHECK_FALSE(ClockTiming::create({.quantum = 4.1, .offset = 0us}).has_value());
}

TEST_CASE("Start goes out once, 2 ms before the clock of the first bar line "
          "after the transport start, which stays on the bar line, both "
          "earlier by the offset") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(5ms)};
  session.setIsPlaying(true, session.timeAtBeat(8.5, kQuantum));

  const auto events = runEveryMillisecond(scheduler, session, 5.0, 13.0);

  REQUIRE(only(events, MidiMessage::Start).size() == 1);
  const auto start =
      std::ranges::find(events, MidiMessage::Start, &MidiEvent::message);
  const auto bar = session.timeAtBeat(12.0, kQuantum) - 5ms;
  CHECK(start->time == bar - kGap);
  REQUIRE(std::next(start) != events.end());
  CHECK(std::next(start)->message == MidiMessage::Clock);
  CHECK(std::next(start)->time == bar);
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
               MidiMessage::Start)
              .size() == 1);

  const auto jumpTime = session.timeAtBeat(5.0, kQuantum);
  session.forceBeatAtTime(5.0 + jump, jumpTime, kQuantum);
  const auto events =
      runEveryMillisecond(scheduler, session, 5.0 + jump + 0.001, 9.0);

  REQUIRE_FALSE(events.empty());
  CHECK(events.front().message == MidiMessage::Stop);
  const auto starts = only(events, MidiMessage::Start);
  REQUIRE(starts.size() == 1);
  CHECK(starts.front().time == session.timeAtBeat(8.0, kQuantum) - kGap);
}

TEST_CASE("A transport stop goes out in the window that holds its time, "
          "earlier by the offset") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(5ms)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 5.0),
               MidiMessage::Start)
              .size() == 1);

  session.setIsPlaying(false, session.timeAtBeat(10.0, kQuantum));
  const auto early = only(runEveryMillisecond(scheduler, session, 5.001, 9.9),
                          MidiMessage::Stop);
  const auto stops = only(runEveryMillisecond(scheduler, session, 9.901, 10.5),
                          MidiMessage::Stop);

  CHECK(early.empty());
  REQUIRE(stops.size() == 1);
  CHECK(stops.front().time == session.timeAtBeat(10.0, kQuantum) - 5ms);
}

TEST_CASE("The clocks before a stop inside a window come before it") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 7.9),
               MidiMessage::Start)
              .size() == 1);

  session.setIsPlaying(false, session.timeAtBeat(8.0, kQuantum));
  std::vector<MidiEvent> events;
  std::ranges::copy(
      scheduler.advance(session, {.begin = session.timeAtBeat(7.95, kQuantum),
                                  .end = session.timeAtBeat(8.1, kQuantum)}),
      std::back_inserter(events));

  const auto stops = only(events, MidiMessage::Stop);
  REQUIRE(stops.size() == 1);
  CHECK(stops.front().time == session.timeAtBeat(8.0, kQuantum));
  CHECK(events.front().message == MidiMessage::Clock);
  CHECK(std::ranges::is_sorted(events, {}, &MidiEvent::time));
}

TEST_CASE("A Stop due 0.5 ms after a clock goes out 2 ms after the clock") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 7.9),
               MidiMessage::Start)
              .size() == 1);

  const auto clockTime = session.timeAtBeat(8.0, kQuantum);
  session.setIsPlaying(false, clockTime + 500us);
  const auto events =
      scheduler.advance(session, {.begin = session.timeAtBeat(7.95, kQuantum),
                                  .end = session.timeAtBeat(8.1, kQuantum)}) |
      std::ranges::to<std::vector>();

  const auto stops = only(events, MidiMessage::Stop);
  REQUIRE(stops.size() == 1);
  CHECK(stops.front().time == clockTime + kGap);
}

TEST_CASE("A clock due at the end of a window goes out in the next window") {
  const ableton::Link link{120.0};
  const auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  const auto clockTime = session.timeAtBeat(2.0, kQuantum);

  const auto before = scheduler.advance(session, {.begin = clockTime - 20ms,
                                                  .end = clockTime - 10ms}) |
                      std::ranges::to<std::vector>();
  const auto ending = scheduler.advance(session, {.begin = clockTime - 10ms,
                                                  .end = clockTime}) |
                      std::ranges::to<std::vector>();
  const auto next = scheduler.advance(session, {.begin = clockTime,
                                                .end = clockTime + 10ms}) |
                    std::ranges::to<std::vector>();

  CHECK(before.empty());
  CHECK(ending.empty());
  REQUIRE(next.size() == 1);
  CHECK(next.front().time == clockTime);
}

TEST_CASE("Windows with a gap between them send the clocks of the gap from the "
          "start of the next window, 2 ms apart") {
  const ableton::Link link{120.0};
  const auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  // One period of 1024 frames at 48 kHz. At 120 BPM a clock comes every
  // 20833 us.
  constexpr microseconds kPeriod = 21333us;
  const auto start = session.timeAtBeat(1.0, kQuantum);
  const auto resume = start + (4 * kPeriod);

  static_cast<void>(
      scheduler.advance(session, {.begin = start, .end = start + kPeriod}));
  std::vector<MidiEvent> events;
  std::ranges::copy(
      scheduler.advance(session, {.begin = resume, .end = resume + kPeriod}),
      std::back_inserter(events));

  // The clocks 2, 3 and 4 after beat 1 fall in the gap, and the clock 5 in
  // the window.
  REQUIRE(events.size() == 4);
  CHECK(std::ranges::all_of(events, [](const MidiEvent &event) {
    return event.message == MidiMessage::Clock;
  }));
  CHECK(events[0].time == resume);
  CHECK(events[1].time == resume + kGap);
  CHECK(events[2].time == resume + (2 * kGap));
  CHECK(events[3].time == session.timeAtBeat(1.0 + (5.0 / 24.0), kQuantum));
}

TEST_CASE("After a jump of 0.2 beat, with windows of 1 ms, the clocks that "
          "catch up go out 2 ms apart, and none is lost") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  const auto jumpTime = session.timeAtBeat(5.0, kQuantum);
  static_cast<void>(runCycles(
      scheduler, session, {session.timeAtBeat(4.0, kQuantum), jumpTime}, 1ms));

  session.forceBeatAtTime(5.2, jumpTime, kQuantum);
  const auto clocks =
      runCycles(scheduler, session, {jumpTime, jumpTime + 50ms}, 1ms);

  // The clocks of beat 5 to beat 5 + 4/24 fall behind the jump. The clock of
  // beat 5 + 5/24 is due 4.2 ms after it, and the next two on the grid.
  REQUIRE(clocks.size() == 8);
  CHECK(clocks.front().time == jumpTime);
  for (std::size_t index = 1; index < clocks.size(); ++index) {
    CHECK(clocks[index].time - clocks[index - 1].time >= kGap);
  }
  CHECK(clocks[6].time == session.timeAtBeat(5.25, kQuantum));
}

TEST_CASE("Finishing 0.5 ms after a clock stops the device 2 ms after the "
          "clock") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 5.0),
               MidiMessage::Start)
              .size() == 1);

  const auto clockTime = session.timeAtBeat(5.0, kQuantum);
  const auto stop = scheduler.finish(clockTime + 500us);

  REQUIRE(stop.has_value());
  CHECK(stop->message == MidiMessage::Stop);
  CHECK(stop->time == clockTime + kGap);
}

TEST_CASE("Finishing sends the Stop that waits for the next window") {
  const ableton::Link link{120.0};
  auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  session.setIsPlaying(true, session.timeAtBeat(4.0, kQuantum));
  REQUIRE(only(runEveryMillisecond(scheduler, session, 3.0, 7.9),
               MidiMessage::Start)
              .size() == 1);

  const auto clockTime = session.timeAtBeat(8.0, kQuantum);
  session.setIsPlaying(false, clockTime + 500us);
  const auto events = scheduler.advance(session, {.begin = clockTime - 10ms,
                                                  .end = clockTime + 1ms}) |
                      std::ranges::to<std::vector>();
  const auto stop = scheduler.finish(clockTime + 1ms);

  CHECK(only(events, MidiMessage::Stop).empty());
  REQUIRE(stop.has_value());
  CHECK(stop->message == MidiMessage::Stop);
  CHECK(stop->time == clockTime + kGap);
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

TEST_CASE("advance over a window of one second at 999 BPM allocates no "
          "memory") {
  const ableton::Link link{999.0};
  const auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  const auto begin = session.timeAtBeat(1.0, kQuantum);
  auto &allocations = allocationsOfThisThread();

  allocations = {.counting = true, .count = 0};
  const auto events =
      scheduler.advance(session, {.begin = begin, .end = begin + 1s});
  allocations.counting = false;

  // 999 BPM gives 399.6 clocks a second.
  CHECK(events.size() >= 399);
  CHECK(allocations.count == 0);
}

TEST_CASE("An advance that holds clocks for the next window allocates no "
          "memory") {
  const ableton::Link link{120.0};
  const auto session = link.captureAppSessionState();
  ClockScheduler scheduler{timing(0us)};
  const auto start = session.timeAtBeat(1.0, kQuantum);
  const auto resume = start + 100ms;
  static_cast<void>(
      scheduler.advance(session, {.begin = start, .end = start + 1ms}));
  auto &allocations = allocationsOfThisThread();

  allocations = {.counting = true, .count = 0};
  const auto first =
      scheduler.advance(session, {.begin = resume, .end = resume + 1ms}).size();
  const auto second =
      scheduler.advance(session, {.begin = resume + 2ms, .end = resume + 3ms})
          .size();
  allocations.counting = false;

  // Four clocks fall in the 100 ms before resume, and go out 2 ms apart.
  CHECK(first == 1);
  CHECK(second == 1);
  CHECK(allocations.count == 0);
}
