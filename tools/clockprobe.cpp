// clockprobe: a Link peer that measures how far incoming MIDI clocks and UDP
// messages land from its own Link beat grid. Test tool for link2midi and
// sclang's LinkClock.
//
//   clockprobe [seconds=30] [linkDelaySeconds=3]
//
// Creates the virtual MIDI destination "Link Probe" at once, enables Link after
// the delay, listens for OSC on 127.0.0.1:57999 (/beat, /start) and prints
// statistics.

#include <ableton/Link.hpp>

#include <CoreMIDI/CoreMIDI.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using std::chrono::microseconds;

namespace {

struct Series {
  std::mutex mutex;
  std::vector<double> values;

  void add(double x) {
    std::lock_guard<std::mutex> lock(mutex);
    values.push_back(x);
  }

  void report(const char *name) {
    std::lock_guard<std::mutex> lock(mutex);
    if (values.empty()) {
      std::printf("%-28s n=0\n", name);
      return;
    }
    auto s = values;
    std::sort(s.begin(), s.end());
    double mean = 0;
    for (const double x : s)
      mean += x;
    mean /= static_cast<double>(s.size());
    double var = 0;
    for (const double x : s)
      var += (x - mean) * (x - mean);
    var /= static_cast<double>(s.size());
    const auto pct = [&](double p) {
      return s[static_cast<std::size_t>(
          std::lround(p * static_cast<double>(s.size() - 1)))];
    };
    std::printf("%-28s n=%5zu mean=%8.1f sd=%7.1f min=%8.1f p50=%8.1f "
                "p99=%8.1f max=%8.1f us\n",
                name, s.size(), mean, std::sqrt(var), s.front(), pct(0.5),
                pct(0.99), s.back());
  }
};

// Signed distance in microseconds from t to the nearest multiple of `grid`
// beats.
double gridError(const ableton::Link::SessionState &st, microseconds t,
                 double grid, double q) {
  const double units = st.beatAtTime(t, q) / grid;
  return (units - std::round(units)) * grid * 60e6 / st.tempo();
}

// Signed distance in microseconds from t to the nearest bar line (phase 0).
double barError(const ableton::Link::SessionState &st, microseconds t,
                double q) {
  double phase = st.phaseAtTime(t, q);
  if (phase > q / 2)
    phase -= q;
  return phase * 60e6 / st.tempo();
}

} // namespace

int main(int argc, char **argv) {
  std::setvbuf(stdout, nullptr, _IOLBF, 0);
  const double seconds = argc > 1 ? std::atof(argv[1]) : 30.0;
  const double linkDelay = argc > 2 ? std::atof(argv[2]) : 3.0;
  const double q = 4.0;

  ableton::Link link(100.0);
  auto *pLink = &link;
  const auto clock = link.clock();
  const auto t0 = clock.micros();
  const auto since = [t0](microseconds t) {
    return static_cast<double>((t - t0).count()) / 1e6;
  };

  link.enableStartStopSync(true);
  link.setNumPeersCallback([=](std::size_t n) {
    std::printf("[%6.2f] probe peers: %zu\n", since(clock.micros()), n);
  });
  link.setTempoCallback([=](double bpm) {
    std::printf("[%6.2f] probe tempo: %.2f BPM\n", since(clock.micros()), bpm);
  });
  link.setStartStopCallback([=](bool on) {
    std::printf("[%6.2f] probe transport: %s\n", since(clock.micros()),
                on ? "playing" : "stopped");
  });

  Series clockArrival, clockStamp, pingArrival;
  auto *pClockArrival = &clockArrival;
  auto *pClockStamp = &clockStamp;
  std::atomic<long> clocks{0};
  auto *pClocks = &clocks;
  std::atomic<std::int64_t> recordFrom{INT64_MAX};
  auto *pRecordFrom = &recordFrom;

  MIDIClientRef client = 0;
  MIDIClientCreate(CFSTR("clockprobe"), nullptr, nullptr, &client);
  MIDIEndpointRef dest = 0;
  const OSStatus err = MIDIDestinationCreateWithProtocol(
      client, CFSTR("Link Probe"), kMIDIProtocol_1_0, &dest,
      ^(const MIDIEventList *list, void *) {
        const auto arrival = clock.micros();
        if (arrival.count() < pRecordFrom->load())
          return;
        const auto st = pLink->captureAppSessionState();
        const MIDIEventPacket *packet = &list->packet[0];
        for (UInt32 i = 0; i < list->numPackets; ++i) {
          for (UInt32 w = 0; w < packet->wordCount; ++w) {
            const UInt32 word = packet->words[w];
            if ((word >> 28) != 0x1)
              continue;
            const UInt32 status = (word >> 16) & 0xFF;
            if (status == 0xF8) {
              const double late = gridError(st, arrival, 1.0 / 24, q);
              pClockArrival->add(late);
              pClockStamp->add(gridError(
                  st, clock.ticksToMicros(packet->timeStamp), 1.0 / 24, q));
              ++*pClocks;
              if (std::abs(late) > 300)
                std::printf("[%6.2f] MIDI clock %+.1f us off the grid\n",
                            since(arrival), late);
            } else if (status == 0xFA || status == 0xFC) {
              std::printf("[%6.2f] MIDI %s: %+.1f us from the nearest bar "
                          "line, tempo %.2f\n",
                          since(arrival), status == 0xFA ? "Start" : "Stop ",
                          barError(st, arrival, q), st.tempo());
            }
          }
          packet = MIDIEventPacketNext(packet);
        }
      });
  if (err != noErr) {
    std::fprintf(stderr, "MIDIDestinationCreateWithProtocol failed: %d\n",
                 static_cast<int>(err));
    return 1;
  }

  std::atomic<bool> running{true};
  std::thread udp([&] {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(57999);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) {
      std::perror("bind 57999");
      return;
    }
    timeval tv{0, 200000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    char buf[512];
    while (running) {
      const auto n = recv(fd, buf, sizeof buf - 1, 0);
      if (n <= 0)
        continue;
      const auto arrival = clock.micros();
      buf[n] = 0;
      const std::string address(buf); // an OSC message starts with its address
      const auto st = link.captureAppSessionState();
      if (address == "/beat" && arrival.count() >= recordFrom.load())
        pingArrival.add(gridError(st, arrival, 1.0, q));
      else if (address == "/start")
        std::printf(
            "[%6.2f] sclang /start: %+.1f us from the nearest bar line\n",
            since(arrival), barError(st, arrival, q));
    }
    close(fd);
  });

  std::this_thread::sleep_for(std::chrono::duration<double>(linkDelay));
  link.enable(true);
  std::printf("[%6.2f] probe Link enabled\n", since(clock.micros()));
  recordFrom = (clock.micros() + std::chrono::seconds(2)).count();
  std::this_thread::sleep_for(
      std::chrono::duration<double>(seconds - linkDelay));

  running = false;
  udp.join();
  MIDIEndpointDispose(dest);
  std::printf("MIDI clocks received: %ld\n", clocks.load());
  clockArrival.report("MIDI clock, arrival");
  clockStamp.report("MIDI clock, timestamp");
  pingArrival.report("sclang /beat, arrival");
  return 0;
}
