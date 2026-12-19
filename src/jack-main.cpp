// link2midi-jack: an Ableton Link peer that writes MIDI beat clock to a MIDI
// port of JACK. README.md describes the options and the commands on stdin.

#include "clock-scheduler.hpp"
#include "jack-cycle.hpp"
#include "options.hpp"
#include "session.hpp"

#include <ableton/Link.hpp>

#include <jack/jack.h>
#include <jack/midiport.h>
#include <jack/types.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <format>
#include <memory>
#include <mutex>
#include <optional>
#include <print>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {

using link2midi::ClockScheduler;
using link2midi::ClockTiming;
using link2midi::Command;
using link2midi::JackCycle;
using link2midi::MidiMessage;
using link2midi::Options;
using link2midi::Program;
using std::chrono::microseconds;
using namespace std::chrono_literals;

constexpr microseconds kClockAgreement = 1ms;
constexpr auto kFinishPoll = 1ms;
constexpr auto kFinishTimeout = 1s;
// In the asynchronous mode of JACK, the bridge takes the output of a cycle
// during the next one.
constexpr std::uint64_t kCyclesAfterStop = 2;

struct ClientCloser {
  void operator()(jack_client_t *client) const {
    // At exit, a client that fails to close leaves nothing to undo.
    static_cast<void>(jack_client_close(client));
  }
};

using Client = std::unique_ptr<jack_client_t, ClientCloser>;

/// Deactivates the client at the end of its scope, before the state of its
/// callbacks goes away.
class Activation {
public:
  explicit Activation(jack_client_t *client) : m_client{client} {}
  Activation(const Activation &) = delete;
  Activation(Activation &&) = delete;
  Activation &operator=(const Activation &) = delete;
  Activation &operator=(Activation &&) = delete;
  ~Activation() {
    // A server that went away has no client left to deactivate.
    static_cast<void>(jack_deactivate(m_client));
  }

private:
  jack_client_t *m_client;
};

std::atomic<bool> &serverGone() {
  static std::atomic<bool> gone{false};
  return gone;
}

// JACK calls it as an asynchronous signal handler: write(2) and a lock-free
// atomic are safe there.
void onShutdown(jack_status_t, const char *, void *) {
  constexpr std::string_view kMessage =
      "link2midi-jack: the JACK server went away\n";
  static_cast<void>(::write(STDERR_FILENO, kMessage.data(), kMessage.size()));
  serverGone().store(true);
}

std::expected<Client, std::string> openClient() {
  jack_status_t status = JackFailure;
  // jack_client_open is the only way to open a client, and takes C varargs.
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-vararg)
  Client client{jack_client_open("link2midi", JackNoStartServer, &status)};
  if (!client) {
    return std::unexpected(std::format(
        "no JACK server answered (status 0x{:x}): start jackd first",
        static_cast<unsigned>(status)));
  }
  return client;
}

std::expected<void, std::string> require(int result, std::string_view what) {
  if (result != 0) {
    return std::unexpected(std::format("{} failed with {}", what, result));
  }
  return {};
}

/// The clock port of link2midi-jack, and the state of its process callback.
class ClockPort {
public:
  ClockPort(const ableton::Link &link, const ClockTiming &timing,
            jack_client_t *client, jack_port_t *port)
      : m_link{&link}, m_scheduler{timing}, m_client{client}, m_port{port} {}

  /// Writes the events of the cycle to the port. It runs in the realtime
  /// thread of JACK: no lock, no allocation and no I/O.
  void process(jack_nframes_t frames);

  /// Keeps the playback latency of the port, from the latency callback.
  void readLatency() {
    jack_latency_range_t range{};
    jack_port_get_latency_range(m_port, JackPlaybackLatency, &range);
    m_latency.store(range.max, std::memory_order_relaxed);
  }

  /// Has the next cycle write the Stop that ends the playback of the devices,
  /// and waits until the bridge took it, for one second at most.
  void finish();

  /// The messages that the port refused.
  [[nodiscard]] std::uint64_t lost() const {
    return m_lost.load(std::memory_order_relaxed);
  }

private:
  enum class Phase : std::uint8_t { Running, Finishing, Finished };

  [[nodiscard]] std::optional<JackCycle> cycle(jack_nframes_t frames) const;
  void write(void *buffer, std::uint32_t frame, MidiMessage message);

  const ableton::Link *m_link;
  ClockScheduler m_scheduler;
  jack_client_t *m_client;
  jack_port_t *m_port;
  std::atomic<std::uint32_t> m_latency{0};
  std::atomic<Phase> m_phase{Phase::Running};
  std::atomic<std::uint64_t> m_cycles{0};
  std::atomic<std::uint64_t> m_stopCycle{0};
  std::atomic<std::uint64_t> m_lost{0};
};

void ClockPort::process(jack_nframes_t frames) {
  void *const buffer = jack_port_get_buffer(m_port, frames);
  jack_midi_clear_buffer(buffer);
  const auto index = m_cycles.fetch_add(1, std::memory_order_relaxed);
  const auto phase = m_phase.load(std::memory_order_acquire);
  if (phase == Phase::Finished) {
    return;
  }
  const auto current = cycle(frames);
  if (!current) {
    return;
  }
  const auto window = link2midi::windowOf(*current);
  if (phase == Phase::Finishing) {
    if (const auto stop = m_scheduler.finish(window.begin)) {
      // A cycle shorter than kMinimumGap ends before the Stop.
      write(buffer,
            std::min(link2midi::frameOf(*current, stop->time), frames - 1),
            stop->message);
    }
    m_stopCycle.store(index, std::memory_order_relaxed);
    m_phase.store(Phase::Finished, std::memory_order_release);
    return;
  }
  for (const auto &event :
       m_scheduler.advance(m_link->captureAudioSessionState(), window)) {
    write(buffer, link2midi::frameOf(*current, event.time), event.message);
  }
}

std::optional<JackCycle> ClockPort::cycle(jack_nframes_t frames) const {
  jack_nframes_t startFrame = 0;
  jack_time_t start = 0;
  jack_time_t next = 0;
  float period = 0.0F;
  if (jack_get_cycle_times(m_client, &startFrame, &start, &next, &period) !=
          0 ||
      next <= start) {
    return std::nullopt;
  }
  return JackCycle{.start = microseconds{static_cast<std::int64_t>(start)},
                   .next = microseconds{static_cast<std::int64_t>(next)},
                   .frames = frames,
                   .latency = m_latency.load(std::memory_order_relaxed)};
}

void ClockPort::write(void *buffer, std::uint32_t frame, MidiMessage message) {
  const std::uint8_t status = link2midi::statusByte(message);
  if (jack_midi_event_write(buffer, frame, &status, 1) != 0) {
    m_lost.fetch_add(1, std::memory_order_relaxed);
  }
}

void ClockPort::finish() {
  m_phase.store(Phase::Finishing, std::memory_order_release);
  const auto deadline = std::chrono::steady_clock::now() + kFinishTimeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (m_phase.load(std::memory_order_acquire) == Phase::Finished &&
        m_cycles.load(std::memory_order_relaxed) >
            m_stopCycle.load(std::memory_order_relaxed) + kCyclesAfterStop) {
      return;
    }
    std::this_thread::sleep_for(kFinishPoll);
  }
}

/// The ports that registered since the connector last looked.
class Registrations {
public:
  void add(jack_port_id_t port) {
    {
      const std::scoped_lock<std::mutex> lock{m_mutex};
      m_ports.push_back(port);
    }
    m_added.notify_one();
  }

  /// Waits for a registration, and takes them all. It returns none on a stop
  /// request.
  [[nodiscard]] std::vector<jack_port_id_t> take(const std::stop_token &stop) {
    std::unique_lock<std::mutex> lock{m_mutex};
    m_added.wait(lock, stop, [&] { return !m_ports.empty(); });
    return std::exchange(m_ports, {});
  }

private:
  std::mutex m_mutex;
  std::condition_variable_any m_added;
  std::vector<jack_port_id_t> m_ports;
};

int onProcess(jack_nframes_t frames, void *clockPort) {
  static_cast<ClockPort *>(clockPort)->process(frames);
  return 0;
}

void onLatency(jack_latency_callback_mode_t mode, void *clockPort) {
  if (mode == JackPlaybackLatency) {
    static_cast<ClockPort *>(clockPort)->readLatency();
  }
}

// The signature is the one of JackPortRegistrationCallback.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void onPortRegistration(jack_port_id_t port, int registered,
                        void *registrations) {
  if (registered != 0) {
    static_cast<Registrations *>(registrations)->add(port);
  }
}

/// Whether the clock port can connect to the port: a MIDI input of another
/// client.
bool isDestination(const jack_client_t *client, const jack_port_t *port) {
  return (jack_port_flags(port) & JackPortIsInput) != 0 &&
         std::string_view{jack_port_type(port)} == JACK_DEFAULT_MIDI_TYPE &&
         jack_port_is_mine(client, port) == 0;
}

/// The name and the aliases of the port.
std::vector<std::string> namesOf(const jack_port_t *port) {
  std::vector<std::string> names{jack_port_name(port)};
  const auto size = static_cast<std::size_t>(jack_port_name_size());
  std::array<std::string, 2> aliases{std::string(size, '\0'),
                                     std::string(size, '\0')};
  std::array<char *, 2> buffers{aliases[0].data(), aliases[1].data()};
  const auto count = jack_port_get_aliases(port, buffers.data());
  for (const auto &alias :
       std::span{aliases}.first(static_cast<std::size_t>(std::max(count, 0)))) {
    names.emplace_back(alias.c_str());
  }
  return names;
}

bool selects(const Options &options, std::span<const std::string> names) {
  const std::vector<std::string_view> views{names.begin(), names.end()};
  return options.selects(views);
}

std::string describe(std::span<const std::string> names) {
  std::string text{names.front()};
  std::string_view separator = " (";
  for (const auto &alias : names.subspan(1)) {
    text += separator;
    text += alias;
    separator = ", ";
  }
  if (names.size() > 1) {
    text += ")";
  }
  return text;
}

struct PortsFree {
  void operator()(const char **ports) const {
    jack_free(static_cast<void *>(ports));
  }
};

/// The MIDI inputs of the other clients.
std::vector<const jack_port_t *> destinations(jack_client_t *client) {
  const std::unique_ptr<const char *, PortsFree> names{
      jack_get_ports(client, nullptr, JACK_DEFAULT_MIDI_TYPE, JackPortIsInput)};
  std::vector<const jack_port_t *> ports;
  if (!names) {
    return ports;
  }
  // jack_get_ports ends the array with a null pointer.
#pragma clang unsafe_buffer_usage begin
  // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
  for (const char *const *name = names.get(); *name != nullptr; ++name) {
    const jack_port_t *const port = jack_port_by_name(client, *name);
    if (port != nullptr && isDestination(client, port)) {
      ports.push_back(port);
    }
  }
#pragma clang unsafe_buffer_usage end
  return ports;
}

/// Connects the clock port to the selected ports.
class Connector {
public:
  Connector(jack_client_t *client, const jack_port_t *clockPort,
            const Options &options)
      : m_client{client}, m_clockPort{jack_port_name(clockPort)},
        m_options{&options} {}

  /// Connects the selected ports, and again each selected port that
  /// registers, until a stop request.
  void run(Registrations &registrations, const std::stop_token &stop) const {
    for (const jack_port_t *port : destinations(m_client)) {
      connect(port);
    }
    while (!stop.stop_requested()) {
      for (const jack_port_id_t id : registrations.take(stop)) {
        const jack_port_t *const port = jack_port_by_id(m_client, id);
        if (port != nullptr && isDestination(m_client, port)) {
          connect(port);
        }
      }
    }
  }

private:
  void connect(const jack_port_t *port) const {
    const auto names = namesOf(port);
    if (!selects(*m_options, names)) {
      return;
    }
    const int result =
        jack_connect(m_client, m_clockPort.c_str(), names.front().c_str());
    if (result == 0) {
      std::println("-> {}", names.front());
    } else if (result != EEXIST) {
      std::println(stderr, "connecting to {} failed with {}", names.front(),
                   result);
    }
  }

  jack_client_t *m_client;
  std::string m_clockPort;
  const Options *m_options;
};

int listPorts(jack_client_t *client, const Options &options) {
  for (const jack_port_t *port : destinations(client)) {
    const auto names = namesOf(port);
    std::println("{} {}", selects(options, names) ? "->" : "  ",
                 describe(names));
  }
  return 0;
}

std::expected<void, std::string> checkClocks(const ableton::Link &link) {
  const microseconds jackTime{static_cast<std::int64_t>(jack_get_time())};
  const microseconds linkTime = link.clock().micros();
  if (std::chrono::abs(jackTime - linkTime) > kClockAgreement) {
    return std::unexpected(
        std::format("the clocks of JACK and Link read {} and {}, and must "
                    "agree within {}",
                    jackTime, linkTime, kClockAgreement));
  }
  return {};
}

std::expected<void, std::string> setCallbacks(jack_client_t *client,
                                              ClockPort &clockPort,
                                              Registrations &registrations) {
  jack_on_info_shutdown(client, onShutdown, nullptr);
  return require(jack_set_process_callback(client, onProcess, &clockPort),
                 "jack_set_process_callback")
      .and_then([&] {
        return require(jack_set_latency_callback(client, onLatency, &clockPort),
                       "jack_set_latency_callback");
      })
      .and_then([&] {
        return require(jack_set_port_registration_callback(
                           client, onPortRegistration, &registrations),
                       "jack_set_port_registration_callback");
      });
}

int runClock(jack_client_t *client, const Options &options) {
  jack_port_t *const port = jack_port_register(
      client, "clock_out", JACK_DEFAULT_MIDI_TYPE, JackPortIsOutput, 0);
  if (port == nullptr) {
    std::println(stderr, "jack_port_register failed for clock_out");
    return 1;
  }
  ableton::Link link{options.bpm()};
  ClockPort clockPort{link, options.timing(), client, port};
  Registrations registrations;
  const auto ready =
      checkClocks(link)
          .and_then(
              [&] { return setCallbacks(client, clockPort, registrations); })
          .and_then(
              [&] { return require(jack_activate(client), "jack_activate"); });
  if (!ready) {
    std::println(stderr, "{}", ready.error());
    return 1;
  }
  const Activation activation{client};
  link2midi::joinSession(link);
  const Connector connector{client, port, options};
  std::jthread connecting{
      [&](const std::stop_token &stop) { connector.run(registrations, stop); }};
  link2midi::readCommands(link, options.timing().quantum());
  connecting.request_stop();
  connecting.join();
  if (serverGone().load()) {
    return 1;
  }
  clockPort.finish();
  if (const auto lost = clockPort.lost(); lost > 0) {
    std::println(stderr, "the clock port refused {} MIDI messages", lost);
  }
  return 0;
}

int run(const Options &options) {
  const auto client = openClient();
  if (!client) {
    std::println(stderr, "{}", client.error());
    return 1;
  }
  if (options.command() == Command::List) {
    return listPorts(client->get(), options);
  }
  return runClock(client->get(), options);
}

// Prints a failure to stderr through the C library, which throws nothing. what
// comes from std::exception::what(), a NUL-terminated string.
#pragma clang unsafe_buffer_usage begin
void reportFailure(const char *what) {
  static_cast<void>(std::fputs("link2midi-jack: ", stderr));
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
    const auto options = Options::parse(words, Program::Jack);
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
