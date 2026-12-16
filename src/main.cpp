// link2midi: an Ableton Link peer that drives MIDI beat clock on macOS
// (CoreMIDI). README.md describes the options and the commands on stdin.

#include "clock-scheduler.hpp"
#include "options.hpp"

#include <ableton/Link.hpp>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <pthread.h>

#include <array>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <format>
#include <iostream>
#include <print>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using link2midi::ClockScheduler;
using link2midi::Command;
using link2midi::MidiEvent;
using link2midi::MidiMessage;
using link2midi::Options;
using link2midi::Program;
using namespace std::chrono_literals;

constexpr std::uint8_t kTimingClock = 0xF8;
constexpr std::uint8_t kStart = 0xFA;
constexpr std::uint8_t kStop = 0xFC;
constexpr auto kWakeInterval = 1ms;
constexpr std::size_t kNameCapacity = 256;

// A MIDI 1.0 system message as a Universal MIDI Packet word: message type 1,
// group 0.
std::uint32_t umpWord(std::uint8_t status) {
  constexpr std::uint32_t kSystemMessage = 0x1000'0000;
  constexpr int kStatusShift = 16;
  return kSystemMessage | (std::uint32_t{status} << kStatusShift);
}

std::string displayName(MIDIEndpointRef endpoint) {
  CFStringRef name = nullptr;
  if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name) !=
          noErr ||
      name == nullptr) {
    return "?";
  }
  std::array<char, kNameCapacity> buffer{};
  const Boolean copied = CFStringGetCString(name, buffer.data(), buffer.size(),
                                            kCFStringEncodingUTF8);
  CFRelease(name);
  return copied != 0 ? std::string{buffer.data()} : std::string{"?"};
}

class MidiOut {
public:
  static std::expected<MidiOut, std::string>
  create(std::chrono::microseconds lookahead) {
    MIDIClientRef client = 0;
    if (const OSStatus status =
            MIDIClientCreate(CFSTR("link2midi"), nullptr, nullptr, &client);
        status != noErr) {
      return std::unexpected(
          std::format("MIDIClientCreate failed with OSStatus {}", status));
    }
    MIDIPortRef port = 0;
    if (const OSStatus status =
            MIDIOutputPortCreate(client, CFSTR("clock out"), &port);
        status != noErr) {
      return std::unexpected(
          std::format("MIDIOutputPortCreate failed with OSStatus {}", status));
    }
    return MidiOut{port, lookahead};
  }

  void add(MIDIEndpointRef destination) {
    m_destinations.push_back(destination);
  }

  [[nodiscard]] bool empty() const { return m_destinations.empty(); }

  /// The times of the events that go to CoreMIDI at now.
  [[nodiscard]] link2midi::Window window(std::chrono::microseconds now) const {
    return {.begin = now, .end = now + m_lookahead};
  }

  void send(const MidiEvent &event, const ableton::Link::Clock &clock) const {
    const MIDITimeStamp when = clock.microsToTicks(event.time);
    switch (event.message) {
    case MidiMessage::Clock:
      sendWords(std::array{umpWord(kTimingClock)}, when);
      return;
    case MidiMessage::StartAndClock:
      // A receiver counts the first clock after Start as the first of the song.
      sendWords(std::array{umpWord(kStart), umpWord(kTimingClock)}, when);
      return;
    case MidiMessage::Stop:
      sendWords(std::array{umpWord(kStop)}, when);
      return;
    }
  }

private:
  MidiOut(MIDIPortRef port, std::chrono::microseconds lookahead)
      : m_port{port}, m_lookahead{lookahead} {}

  void sendWords(std::span<const std::uint32_t> words,
                 MIDITimeStamp when) const {
    MIDIEventList list{
        .protocol = kMIDIProtocol_1_0, .numPackets = 0, .packet = {}};
    MIDIEventPacket *const first = MIDIEventListInit(&list, kMIDIProtocol_1_0);
    [[maybe_unused]] const MIDIEventPacket *const added = MIDIEventListAdd(
        &list, sizeof list, first, when, words.size(), words.data());
    assert(added != nullptr && "one MIDIEventList holds the words of an event");
    for (const auto destination : m_destinations) {
      // A destination that went away rejects the list; the others still get it.
      static_cast<void>(MIDISendEventList(m_port, destination, &list));
    }
  }

  MIDIPortRef m_port;
  std::chrono::microseconds m_lookahead;
  std::vector<MIDIEndpointRef> m_destinations;
};

void runClock(const ableton::Link &link, const MidiOut &out,
              ClockScheduler &scheduler, const std::stop_token &stop) {
  // On failure the thread keeps its default priority, and the lookahead
  // absorbs the later wake-ups.
  static_cast<void>(
      pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0));
  const auto clock = link.clock();
  while (!stop.stop_requested()) {
    const auto now = clock.micros();
    const auto session = link.captureAppSessionState();
    for (const auto &event : scheduler.advance(session, out.window(now))) {
      out.send(event, clock);
    }
    std::this_thread::sleep_for(kWakeInterval);
  }
  if (const auto stopEvent = scheduler.finish(clock.micros())) {
    out.send(*stopEvent, clock);
  }
}

void handleCommand(ableton::Link &link, std::string_view line, double quantum) {
  auto session = link.captureAppSessionState();
  const auto now = link.clock().micros();
  if (line.empty()) {
    if (session.isPlaying()) {
      session.setIsPlaying(false, now);
    } else {
      link2midi::startOnNextBar(session, now, quantum);
    }
  } else if (line == "+" || line == "-") {
    session.setTempo(session.tempo() + (line == "+" ? 1.0 : -1.0), now);
  } else if (const auto bpm = link2midi::parseTempo(line); bpm.has_value()) {
    session.setTempo(*bpm, now);
  } else {
    std::println(stderr, "{}", bpm.error());
    return;
  }
  link.commitAppSessionState(session);
}

std::expected<MidiOut, std::string> selectDestinations(const Options &options) {
  auto out = MidiOut::create(options.lookahead());
  if (!out) {
    return out;
  }
  for (ItemCount index = 0; index < MIDIGetNumberOfDestinations(); ++index) {
    const MIDIEndpointRef destination = MIDIGetDestination(index);
    const std::string name = displayName(destination);
    const bool chosen = options.selects(std::array{std::string_view{name}});
    if (options.command() == Command::List || chosen) {
      std::println("{} {}", chosen ? "->" : "  ", name);
    }
    if (chosen) {
      out->add(destination);
    }
  }
  return out;
}

int run(const Options &options) {
  auto out = selectDestinations(options);
  if (!out) {
    std::println(stderr, "{}", out.error());
    return 1;
  }
  if (options.command() == Command::List) {
    return 0;
  }
  if (out->empty()) {
    std::println(stderr,
                 "no MIDI destination selected: use --dest NAME or --all");
    return 1;
  }

  ableton::Link link{options.bpm()};
  link.enableStartStopSync(true);
  link.setNumPeersCallback(
      [](std::size_t peers) { std::println("peers: {}", peers); });
  link.setTempoCallback(
      [](double bpm) { std::println("tempo: {:.2f} BPM", bpm); });
  link.setStartStopCallback([](bool playing) {
    std::println("{}", playing ? "playing" : "stopped");
  });
  link.enable(true);

  ClockScheduler scheduler{options.timing()};
  std::jthread clockThread{[&](const std::stop_token &stop) {
    runClock(link, *out, scheduler, stop);
  }};
  std::string line;
  while (std::getline(std::cin, line) && line != "q") {
    handleCommand(link, line, options.timing().quantum());
  }
  clockThread.request_stop();
  clockThread.join();
  return 0;
}

// Prints a failure to stderr through the C library, which throws nothing. what
// comes from std::exception::what(), a NUL-terminated string.
#pragma clang unsafe_buffer_usage begin
void reportFailure(const char *what) {
  static_cast<void>(std::fputs("link2midi: ", stderr));
  static_cast<void>(std::fputs(what, stderr));
  static_cast<void>(std::fputs("\n", stderr));
}
#pragma clang unsafe_buffer_usage end

} // namespace

int main(int argc, char **argv) {
  try {
    // Line buffering lets a pipe read each line at once. On failure stdout
    // keeps its buffering, and the lines arrive later.
    static_cast<void>(std::setvbuf(stdout, nullptr, _IOLBF, 0));
    // argv holds argc strings: the bounds come from the C runtime.
#pragma clang unsafe_buffer_usage begin
    const std::span<char *> arguments{argv, static_cast<std::size_t>(argc)};
#pragma clang unsafe_buffer_usage end
    const std::vector<std::string_view> words{arguments.begin() + 1,
                                              arguments.end()};
    const auto options = Options::parse(words, Program::CoreMidi);
    if (!options) {
      std::println(stderr, "{}", options.error());
      return 2;
    }
    return run(*options);
  } catch (const std::exception &error) {
    reportFailure(error.what());
  } catch (...) {
    reportFailure("an exception of unknown type");
  }
  return 1;
}
