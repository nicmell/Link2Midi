// clockprobe: a Link peer that measures how far incoming MIDI clocks and UDP
// messages land from its own Link beat grid. README.md describes its use.
//
//   clockprobe [seconds=30] [linkDelaySeconds=3]

#include "clock-scheduler.hpp"

#include <ableton/Link.hpp>

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <format>
#include <limits>
#include <memory>
#include <numeric>
#include <optional>
#include <print>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace {

using SessionState = ableton::Link::SessionState;
using std::chrono::microseconds;
using namespace std::chrono_literals;

constexpr double kQuantum = 4.0;
constexpr double kInitialBpm = 100.0;
constexpr double kMicrosecondsPerMinute = 60e6;
constexpr double kClockBeats = 1.0 / link2midi::kClocksPerBeat;
constexpr double kLateClockMicroseconds = 300.0;
constexpr double kMedian = 0.5;
constexpr double kPercentile99 = 0.99;
constexpr auto kSettleTime = 2s;
constexpr std::uint16_t kOscPort = 57999;
constexpr int kReceiveTimeoutMicroseconds = 200'000;
constexpr std::size_t kMaxDatagram = 512;
constexpr std::size_t kQueueCapacity = 4096;
constexpr auto kDrainInterval = 1ms;

constexpr std::uint32_t kSystemMessageType = 0x1;
constexpr int kMessageTypeShift = 28;
constexpr int kStatusShift = 16;
constexpr std::uint32_t kStatusMask = 0xFF;
constexpr std::uint32_t kTimingClock = 0xF8;
constexpr std::uint32_t kStart = 0xFA;
constexpr std::uint32_t kStop = 0xFC;

// One thread adds to a Series, and report() runs after that thread ends.
class Series {
public:
  void add(double value) { m_values.push_back(value); }

  void report(std::string_view name) const {
    if (m_values.empty()) {
      std::println("{:<28} n=0", name);
      return;
    }
    auto sorted = m_values;
    std::ranges::sort(sorted);
    const auto count = static_cast<double>(sorted.size());
    const double mean = std::reduce(sorted.begin(), sorted.end(), 0.0) / count;
    double squares = 0.0;
    for (const double value : sorted) {
      squares += (value - mean) * (value - mean);
    }
    const auto percentile = [&](double fraction) {
      return sorted[static_cast<std::size_t>(
          std::lround(fraction * (count - 1.0)))];
    };
    std::println("{:<28} n={:5} mean={:8.1f} sd={:7.1f} min={:8.1f} "
                 "p50={:8.1f} p99={:8.1f} max={:8.1f} us",
                 name, sorted.size(), mean, std::sqrt(squares / count),
                 sorted.front(), percentile(kMedian), percentile(kPercentile99),
                 sorted.back());
  }

private:
  std::vector<double> m_values;
};

// A MIDI system message as the receive block of CoreMIDI saw it.
struct Received {
  std::uint32_t status = 0;
  microseconds arrival{};
  MIDITimeStamp timeStamp = 0;
};

// A queue with one thread that pushes and one that pops, and no lock.
class ReceivedQueue {
public:
  [[nodiscard]] bool push(const Received &item) {
    const auto tail = m_tail.load(std::memory_order_relaxed);
    const auto next = (tail + 1) % kQueueCapacity;
    if (next == m_head.load(std::memory_order_acquire)) {
      return false;
    }
    m_items[tail] = item;
    m_tail.store(next, std::memory_order_release);
    return true;
  }

  [[nodiscard]] std::optional<Received> pop() {
    const auto head = m_head.load(std::memory_order_relaxed);
    if (head == m_tail.load(std::memory_order_acquire)) {
      return std::nullopt;
    }
    const Received item = m_items[head];
    m_head.store((head + 1) % kQueueCapacity, std::memory_order_release);
    return item;
  }

private:
  std::array<Received, kQueueCapacity> m_items{};
  std::atomic<std::size_t> m_head{0};
  std::atomic<std::size_t> m_tail{0};
};

// The link comes last: it stops calling back before the rest goes away.
struct Probe {
  ableton::Link::Clock clock;
  microseconds start = clock.micros();
  std::atomic<std::int64_t> recordFrom{
      std::numeric_limits<std::int64_t>::max()};
  std::atomic<std::int64_t> clocks{0};
  std::atomic<std::int64_t> dropped{0};
  ReceivedQueue received;
  Series clockArrival;
  Series clockStamp;
  Series pingArrival;
  ableton::Link link{kInitialBpm};
};

double secondsSince(const Probe &probe, microseconds time) {
  return std::chrono::duration<double>{time - probe.start}.count();
}

bool recording(const Probe &probe, microseconds time) {
  return time.count() >= probe.recordFrom.load();
}

double microsecondsPerBeat(const SessionState &session) {
  return kMicrosecondsPerMinute / session.tempo();
}

// Signed distance in microseconds from time to the nearest multiple of
// gridBeats.
double gridError(const SessionState &session, microseconds time,
                 double gridBeats) {
  const double units = session.beatAtTime(time, kQuantum) / gridBeats;
  return (units - std::round(units)) * gridBeats * microsecondsPerBeat(session);
}

// Signed distance in microseconds from time to the nearest bar line.
double barError(const SessionState &session, microseconds time) {
  double phase = session.phaseAtTime(time, kQuantum);
  if (phase > kQuantum / 2) {
    phase -= kQuantum;
  }
  return phase * microsecondsPerBeat(session);
}

std::span<const UInt32> wordsOf(const MIDIEventPacket &packet) {
  return std::span{packet.words}.first(packet.wordCount);
}

void measure(Probe &probe, const Received &message) {
  const auto session = probe.link.captureAppSessionState();
  if (message.status == kTimingClock) {
    const double late = gridError(session, message.arrival, kClockBeats);
    probe.clockArrival.add(late);
    probe.clockStamp.add(gridError(
        session, probe.clock.ticksToMicros(message.timeStamp), kClockBeats));
    probe.clocks += 1;
    if (std::abs(late) > kLateClockMicroseconds) {
      std::println("[{:6.2f}] MIDI clock {:+.1f} us off the grid",
                   secondsSince(probe, message.arrival), late);
    }
  } else if (message.status == kStart || message.status == kStop) {
    std::println("[{:6.2f}] MIDI {}: {:+.1f} us from the nearest bar line, "
                 "tempo {:.2f}",
                 secondsSince(probe, message.arrival),
                 message.status == kStart ? "Start" : "Stop ",
                 barError(session, message.arrival), session.tempo());
  }
}

// Runs in the receive block of CoreMIDI: it takes no lock and prints nothing.
void onMidi(Probe &probe, const MIDIEventList &list) {
  const auto arrival = probe.clock.micros();
  if (!recording(probe, arrival)) {
    return;
  }
  const MIDIEventPacket *packet = &list.packet[0];
  for (UInt32 index = 0; index < list.numPackets; ++index) {
    for (const UInt32 word : wordsOf(*packet)) {
      if ((word >> kMessageTypeShift) == kSystemMessageType &&
          !probe.received.push({.status = (word >> kStatusShift) & kStatusMask,
                                .arrival = arrival,
                                .timeStamp = packet->timeStamp})) {
        probe.dropped += 1;
      }
    }
    packet = MIDIEventPacketNext(packet);
  }
}

void measureMidi(Probe &probe, const std::stop_token &stop) {
  for (;;) {
    const bool stopping = stop.stop_requested();
    while (const auto message = probe.received.pop()) {
      measure(probe, *message);
    }
    if (stopping) {
      return;
    }
    std::this_thread::sleep_for(kDrainInterval);
  }
}

class UdpSocket {
public:
  UdpSocket() : m_descriptor{socket(AF_INET, SOCK_DGRAM, 0)} {}
  UdpSocket(const UdpSocket &) = delete;
  UdpSocket(UdpSocket &&) = delete;
  UdpSocket &operator=(const UdpSocket &) = delete;
  UdpSocket &operator=(UdpSocket &&) = delete;
  // A failed close at exit leaves nothing to clean up.
  ~UdpSocket() { static_cast<void>(close(m_descriptor)); }

  [[nodiscard]] int descriptor() const { return m_descriptor; }

private:
  int m_descriptor;
};

std::expected<void, std::string> listen(const UdpSocket &socket) {
  if (socket.descriptor() < 0) {
    return std::unexpected(std::format("socket failed: {}",
                                       std::generic_category().message(errno)));
  }
  const sockaddr_in address{.sin_len = sizeof(sockaddr_in),
                            .sin_family = AF_INET,
                            .sin_port = htons(kOscPort),
                            .sin_addr = {.s_addr = htonl(INADDR_LOOPBACK)},
                            .sin_zero = {}};
  // bind() takes every address family as a sockaddr.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  if (bind(socket.descriptor(), reinterpret_cast<const sockaddr *>(&address),
           sizeof address) != 0) {
    return std::unexpected(std::format("bind to port {} failed: {}", kOscPort,
                                       std::generic_category().message(errno)));
  }
  const timeval timeout{.tv_sec = 0, .tv_usec = kReceiveTimeoutMicroseconds};
  if (setsockopt(socket.descriptor(), SOL_SOCKET, SO_RCVTIMEO, &timeout,
                 sizeof timeout) != 0) {
    return std::unexpected(std::format("SO_RCVTIMEO failed: {}",
                                       std::generic_category().message(errno)));
  }
  return {};
}

void receiveOsc(Probe &probe, const std::stop_token &stop) {
  const UdpSocket socket;
  if (const auto listening = listen(socket); !listening) {
    std::println(stderr, "{}", listening.error());
    return;
  }
  std::array<char, kMaxDatagram> buffer{};
  while (!stop.stop_requested()) {
    const auto received =
        recv(socket.descriptor(), buffer.data(), buffer.size(), 0);
    if (received <= 0) {
      continue;
    }
    const auto arrival = probe.clock.micros();
    const std::string_view datagram{buffer.data(),
                                    static_cast<std::size_t>(received)};
    // An OSC message starts with its address, which a NUL ends.
    const auto address = datagram.substr(0, datagram.find('\0'));
    const auto session = probe.link.captureAppSessionState();
    if (address == "/beat" && recording(probe, arrival)) {
      probe.pingArrival.add(gridError(session, arrival, 1.0));
    } else if (address == "/start") {
      std::println("[{:6.2f}] sclang /start: {:+.1f} us from the nearest bar "
                   "line",
                   secondsSince(probe, arrival), barError(session, arrival));
    }
  }
}

std::expected<double, std::string> parseSeconds(std::string_view text) {
  double seconds = 0.0;
  const char *const end = std::to_address(text.end());
  const auto [last, error] =
      std::from_chars(std::to_address(text.begin()), end, seconds);
  if (error != std::errc{} || last != end || !std::isfinite(seconds) ||
      seconds < 0.0) {
    return std::unexpected(std::format(
        "the durations must be numbers of seconds from 0, not \"{}\"", text));
  }
  return seconds;
}

struct Durations {
  double total = 30.0;
  double linkDelay = 3.0;
};

std::expected<Durations, std::string>
parseDurations(std::span<const std::string_view> arguments) {
  Durations durations;
  if (arguments.size() > 2) {
    return std::unexpected(
        std::string{"usage: clockprobe [seconds=30] [linkDelaySeconds=3]"});
  }
  if (!arguments.empty()) {
    const auto total = parseSeconds(arguments.front());
    if (!total) {
      return std::unexpected(total.error());
    }
    durations.total = *total;
  }
  if (arguments.size() == 2) {
    const auto linkDelay = parseSeconds(arguments.back());
    if (!linkDelay) {
      return std::unexpected(linkDelay.error());
    }
    durations.linkDelay = *linkDelay;
  }
  return durations;
}

void printTransport(Probe &probe) {
  probe.link.setNumPeersCallback([&probe](std::size_t peers) {
    std::println("[{:6.2f}] probe peers: {}",
                 secondsSince(probe, probe.clock.micros()), peers);
  });
  probe.link.setTempoCallback([&probe](double bpm) {
    std::println("[{:6.2f}] probe tempo: {:.2f} BPM",
                 secondsSince(probe, probe.clock.micros()), bpm);
  });
  probe.link.setStartStopCallback([&probe](bool playing) {
    std::println("[{:6.2f}] probe transport: {}",
                 secondsSince(probe, probe.clock.micros()),
                 playing ? "playing" : "stopped");
  });
}

int run(const Durations &durations) {
  Probe probe;
  probe.link.enableStartStopSync(true);
  printTransport(probe);

  MIDIClientRef client = 0;
  if (const OSStatus status =
          MIDIClientCreate(CFSTR("clockprobe"), nullptr, nullptr, &client);
      status != noErr) {
    std::println(stderr, "MIDIClientCreate failed with OSStatus {}", status);
    return 1;
  }
  MIDIEndpointRef destination = 0;
  Probe *const probePointer = &probe;
  // CoreMIDI declares the block nonblocking. onMidi blocks nowhere, but it
  // calls functions that the compiler cannot check, such as mach_absolute_time.
  // One thread at a time calls the block, as ReceivedQueue needs.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wfunction-effects"
  const OSStatus status = MIDIDestinationCreateWithProtocol(
      client, CFSTR("Link Probe"), kMIDIProtocol_1_0, &destination,
      ^(const MIDIEventList *list, void *) {
        onMidi(*probePointer, *list);
      });
#pragma clang diagnostic pop
  if (status != noErr) {
    std::println(stderr,
                 "MIDIDestinationCreateWithProtocol failed with OSStatus {}",
                 status);
    return 1;
  }

  {
    const std::jthread midi{
        [&probe](const std::stop_token &stop) { measureMidi(probe, stop); }};
    const std::jthread udp{
        [&probe](const std::stop_token &stop) { receiveOsc(probe, stop); }};
    std::this_thread::sleep_for(
        std::chrono::duration<double>{durations.linkDelay});
    probe.link.enable(true);
    std::println("[{:6.2f}] probe Link enabled",
                 secondsSince(probe, probe.clock.micros()));
    probe.recordFrom = (probe.clock.micros() + kSettleTime).count();
    std::this_thread::sleep_for(
        std::chrono::duration<double>{durations.total - durations.linkDelay});
    // At exit the system removes the destination anyway.
    static_cast<void>(MIDIEndpointDispose(destination));
  }

  std::println("MIDI clocks received: {}", probe.clocks.load());
  std::println("MIDI messages dropped by a full queue: {}",
               probe.dropped.load());
  probe.clockArrival.report("MIDI clock, arrival");
  probe.clockStamp.report("MIDI clock, timestamp");
  probe.pingArrival.report("sclang /beat, arrival");
  return 0;
}

// Prints a failure to stderr through the C library, which throws nothing. what
// comes from std::exception::what(), a NUL-terminated string.
#pragma clang unsafe_buffer_usage begin
void reportFailure(const char *what) {
  static_cast<void>(std::fputs("clockprobe: ", stderr));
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
    const auto durations = parseDurations(words);
    if (!durations) {
      std::println(stderr, "{}", durations.error());
      return 2;
    }
    return run(*durations);
  } catch (const std::exception &error) {
    reportFailure(error.what());
  } catch (...) {
    reportFailure("an exception of unknown type");
  }
  return 1;
}
