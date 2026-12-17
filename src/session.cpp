#include "session.hpp"

#include "clock-scheduler.hpp"
#include "options.hpp"

#include <ableton/Link.hpp>

#include <cstddef>
#include <cstdio>
#include <iostream>
#include <print>
#include <string>
#include <string_view>

namespace link2midi {

namespace {

void handleCommand(ableton::Link &link, std::string_view line, double quantum) {
  auto session = link.captureAppSessionState();
  const auto now = link.clock().micros();
  if (line.empty()) {
    if (session.isPlaying()) {
      session.setIsPlaying(false, now);
    } else {
      startOnNextBar(session, now, quantum);
    }
  } else if (line == "+" || line == "-") {
    session.setTempo(session.tempo() + (line == "+" ? 1.0 : -1.0), now);
  } else if (const auto bpm = parseTempo(line); bpm.has_value()) {
    session.setTempo(*bpm, now);
  } else {
    std::println(stderr, "{}", bpm.error());
    return;
  }
  link.commitAppSessionState(session);
}

} // namespace

void joinSession(ableton::Link &link) {
  link.enableStartStopSync(true);
  link.setNumPeersCallback(
      [](std::size_t peers) { std::println("peers: {}", peers); });
  link.setTempoCallback(
      [](double bpm) { std::println("tempo: {:.2f} BPM", bpm); });
  link.setStartStopCallback([](bool playing) {
    std::println("{}", playing ? "playing" : "stopped");
  });
  link.enable(true);
}

void readCommands(ableton::Link &link, double quantum) {
  std::string line;
  while (std::getline(std::cin, line) && line != "q") {
    handleCommand(link, line, quantum);
  }
}

} // namespace link2midi
