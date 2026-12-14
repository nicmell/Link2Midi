// link2midi: an Ableton Link peer that drives MIDI beat clock on macOS
// (CoreMIDI).
//
//   link2midi --list                     list MIDI destinations
//   link2midi --dest "Digitakt" [...]    send clock to destinations whose name
//   contains it link2midi --all                      send clock to every
//   destination
//
// Options: --bpm, --quantum, --lookahead-ms, --offset-ms (defaults: struct
// Options). Commands on stdin: Enter = play/stop, "+" / "-" = tempo +/- 1, a
// number = tempo, "q" = quit.

#include <ableton/Link.hpp>

#include <CoreMIDI/CoreMIDI.h>
#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using std::chrono::microseconds;
using std::chrono::milliseconds;

namespace {

constexpr int kPpqn =
    24; // MIDI clocks per quarter note; one Link beat is one quarter note
constexpr std::uint8_t kClock = 0xF8;
constexpr std::uint8_t kStart = 0xFA;
constexpr std::uint8_t kStop = 0xFC;

struct Options {
  double bpm = 120.0;
  double quantum = 4.0;
  microseconds lookahead{
      20000}; // at 5 ms, clocks left up to 13 ms late when the thread stalled
  microseconds offset{0}; // positive: send earlier, to compensate a slow device
  std::vector<std::string> dests;
  bool all = false;
  bool list = false;
};

std::string displayName(MIDIEndpointRef endpoint) {
  CFStringRef name = nullptr;
  char buf[256] = "?";
  if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &name) ==
          noErr &&
      name) {
    CFStringGetCString(name, buf, sizeof buf, kCFStringEncodingUTF8);
    CFRelease(name);
  }
  return buf;
}

bool containsNoCase(std::string haystack, std::string needle) {
  const auto lower = [](std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return s;
  };
  return lower(std::move(haystack)).find(lower(std::move(needle))) !=
         std::string::npos;
}

class MidiOut {
public:
  MidiOut() {
    MIDIClientCreate(CFSTR("link2midi"), nullptr, nullptr, &mClient);
    MIDIOutputPortCreate(mClient, CFSTR("clock out"), &mPort);
  }

  void add(MIDIEndpointRef dest) { mDests.push_back(dest); }
  bool empty() const { return mDests.empty(); }

  // Sends MIDI 1.0 status bytes as UMP words (message type 1, group 0), all
  // with one timestamp. CoreMIDI holds events with a future timestamp and
  // delivers them on time.
  void send(std::initializer_list<std::uint8_t> statusBytes,
            MIDITimeStamp when) const {
    std::uint32_t words[4];
    std::uint32_t count = 0;
    for (const auto status : statusBytes) {
      words[count++] = 0x10000000u | (std::uint32_t{status} << 16);
    }
    MIDIEventList list;
    auto *packet = MIDIEventListInit(&list, kMIDIProtocol_1_0);
    MIDIEventListAdd(&list, sizeof list, packet, when, count, words);
    for (const auto dest : mDests) {
      MIDISendEventList(mPort, dest, &list);
    }
  }

private:
  MIDIClientRef mClient = 0;
  MIDIPortRef mPort = 0;
  std::vector<MIDIEndpointRef> mDests;
};

std::int64_t ceilToMultiple(std::int64_t k, std::int64_t m) {
  const auto r = ((k % m) + m) % m;
  return r == 0 ? k : k + (m - r);
}

// Sends one MIDI clock per 1/24 Link beat, Start on a bar line and Stop, until
// `running` clears.
void runClock(ableton::Link &link, const MidiOut &out, const Options &opt,
              const std::atomic<bool> &running) {
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
  const auto clock = link.clock();
  const double q = opt.quantum;
  const auto ticksPerBar = static_cast<std::int64_t>(std::llround(q * kPpqn));
  const auto stamp = [&](microseconds t) {
    return MIDITimeStamp{clock.microsToTicks(t)};
  };

  bool synced = false;
  std::int64_t next = 0; // next tick to schedule
  bool playing = false;  // Start sent, Stop not sent yet
  bool armed = false;    // Start waits for startTick
  std::int64_t startTick = 0;

  while (running) {
    const auto now = clock.micros();
    const auto session = link.captureAppSessionState();
    const auto horizon = now + opt.lookahead;
    const double beatNow = session.beatAtTime(now + opt.offset, q);
    const double beatHorizon = session.beatAtTime(horizon + opt.offset, q);

    // The timeline jumps when this peer joins a session or a peer forces the
    // beat.
    const double lead = static_cast<double>(next) / kPpqn - beatNow;
    if (!synced || lead < -0.25 || lead > beatHorizon - beatNow + 0.25) {
      next = static_cast<std::int64_t>(std::floor(beatNow * kPpqn)) + 1;
      armed = false;
      if (playing) {
        out.send({kStop}, stamp(now));
        playing = false;
      }
      synced = true;
    }

    if (session.isPlaying() && !playing && !armed) {
      const double startBeat =
          session.beatAtTime(session.timeForIsPlaying(), q);
      startTick = ceilToMultiple(
          static_cast<std::int64_t>(std::ceil(startBeat * kPpqn - 1e-3)),
          ticksPerBar);
      startTick = std::max(startTick, ceilToMultiple(next, ticksPerBar));
      armed = true;
    }
    if (!session.isPlaying()) {
      armed = false;
      if (playing) {
        out.send({kStop},
                 stamp(std::max(session.timeForIsPlaying() - opt.offset, now)));
        playing = false;
      }
    }

    for (;;) {
      const auto sendTime =
          session.timeAtBeat(static_cast<double>(next) / kPpqn, q) - opt.offset;
      if (sendTime > horizon) {
        break;
      }
      const auto when = stamp(std::max(sendTime, now));
      if (armed && next == startTick) {
        out.send({kStart, kClock},
                 when); // the receiver counts its first clock here
        playing = true;
        armed = false;
      } else {
        out.send({kClock}, when);
      }
      ++next;
    }

    std::this_thread::sleep_for(milliseconds(1));
  }

  if (playing) {
    out.send({kStop}, 0);
  }
}

Options parseOptions(int argc, char **argv) {
  Options opt;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    const auto value = [&]() -> std::string {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "missing value after %s\n", arg.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (arg == "--list")
      opt.list = true;
    else if (arg == "--all")
      opt.all = true;
    else if (arg == "--dest")
      opt.dests.push_back(value());
    else if (arg == "--bpm")
      opt.bpm = std::atof(value().c_str());
    else if (arg == "--quantum")
      opt.quantum = std::atof(value().c_str());
    else if (arg == "--lookahead-ms")
      opt.lookahead =
          microseconds{std::llround(std::atof(value().c_str()) * 1000)};
    else if (arg == "--offset-ms")
      opt.offset =
          microseconds{std::llround(std::atof(value().c_str()) * 1000)};
    else {
      std::fprintf(stderr, "unknown option %s\n", arg.c_str());
      std::exit(2);
    }
  }
  return opt;
}

} // namespace

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const Options opt = parseOptions(argc, argv);

  MidiOut out;
  for (ItemCount i = 0; i < MIDIGetNumberOfDestinations(); ++i) {
    const auto dest = MIDIGetDestination(i);
    const auto name = displayName(dest);
    const bool chosen =
        opt.all || std::any_of(opt.dests.begin(), opt.dests.end(),
                               [&](const std::string &d) {
                                 return containsNoCase(name, d);
                               });
    if (opt.list || chosen)
      std::printf("%s %s\n", chosen ? "->" : "  ", name.c_str());
    if (chosen)
      out.add(dest);
  }
  if (opt.list)
    return 0;
  if (out.empty()) {
    std::fprintf(stderr,
                 "no MIDI destination selected: use --dest NAME or --all\n");
    return 1;
  }

  ableton::Link link(opt.bpm);
  link.enableStartStopSync(true);
  link.setNumPeersCallback(
      [](std::size_t n) { std::printf("peers: %zu\n", n); });
  link.setTempoCallback(
      [](double bpm) { std::printf("tempo: %.2f BPM\n", bpm); });
  link.setStartStopCallback(
      [](bool on) { std::printf("%s\n", on ? "playing" : "stopped"); });
  link.enable(true);

  std::atomic<bool> running{true};
  std::thread clockThread([&] { runClock(link, out, opt, running); });

  const double q = opt.quantum;
  std::string line;
  while (std::getline(std::cin, line) && line != "q") {
    auto session = link.captureAppSessionState();
    const auto now = link.clock().micros();
    if (line.empty()) {
      if (session.isPlaying()) {
        session.setIsPlaying(false, now);
      } else {
        // sync.scd hard-codes these 300 ms to find the same bar.
        const double bar =
            std::ceil(session.beatAtTime(now + milliseconds(300), q) / q) * q;
        session.setIsPlaying(true, session.timeAtBeat(bar, q));
      }
    } else if (line == "+" || line == "-") {
      session.setTempo(session.tempo() + (line == "+" ? 1.0 : -1.0), now);
    } else {
      char *end = nullptr;
      const double bpm = std::strtod(line.c_str(), &end);
      if (end == line.c_str())
        continue;
      session.setTempo(bpm, now);
    }
    link.commitAppSessionState(session);
  }

  running = false;
  clockThread.join();
  return 0;
}
