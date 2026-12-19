# How link2midi works

link2midi is a Link peer that turns the timeline of the session into MIDI clock. Two programs share
the code: `link2midi` sends the clock to the destinations of CoreMIDI on the Mac, and
`link2midi-jack` writes it to a MIDI port of JACK, on the Mac and on Linux.
[protocol.md](protocol.md) describes Link and MIDI beat clock. This file describes the bridge
between them, the SuperCollider side, the measurements and the limits.

## From Link to MIDI clock

Clock k stands for beat k / 24 of the timeline. Its time is `timeAtBeat(k / 24.0, quantum)`. Every
peer with the same phase computes the same times. The clocks with k a multiple of 24 × quantum (96
at quantum 4) fall on the bar lines.

A device counts the clocks from Start. If Start falls on a bar line of Link, bar 1 of the device
is a bar of the session. It stays one as long as no clock is lost.

```text
beat          3                       4 (phase 0)                     5
Link          *-----------------------*-------------------------------*
MIDI clock    |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  |  | ...  24 per beat, 20.83 ms apart at 120 BPM
device        stopped, has the tempo  |F8, 2 ms after FA: bar 1 of the device
sclang        bundle sent 0.2 s early ------------------------------> sounds on beat 4
```

The rules:

- Start goes 2 ms (`kMinimumGap`) before the clock of the first bar line after
  `timeForIsPlaying()`, and that clock stays on the bar line. A receiver counts the first clock
  after Start as the first of the song. When link2midi starts the transport itself (Enter), it
  picks the first bar line at least 300 ms away, `kStartLead`. Every peer then gets the new state
  before the bar line.
- Stop goes out at `timeForIsPlaying()`. If that time is past, Stop goes out at once.
- Two messages go out at least 2 ms apart. A message due less than 2 ms after the one before goes
  2 ms after it. The USB-MIDI adapter of the Pi loses the second of two messages less than 1 ms
  apart ([On the Pi](#on-the-pi)).
- The clock runs while the session is stopped, so the device knows the tempo when Start arrives.
- A change of tempo needs no code: the next clocks follow the new timeline. The clocks that already
  left the program keep the old tempo: at most 20 ms of them in CoreMIDI, and at most one cycle
  and the playback latency in JACK.
- link2midi gives every event to CoreMIDI with its exact time, 20 ms ahead (`--lookahead-ms`).
  link2midi-jack writes every event at the frame of its time, in the cycle whose output leaves the
  bridge at that time. `--offset-ms` takes a fixed time off the time of every event, to make up
  for a slow device.

## The clock thread

In link2midi, `runClock` in `src/main.cpp` runs on its own thread, with the quality of service
`USER_INTERACTIVE`. Every millisecond it reads the session with `captureAppSessionState()`, asks
`ClockScheduler::advance` for the events from now to now plus the lookahead, and gives them to
CoreMIDI. CoreMIDI holds an event with a future timestamp and sends it on time. A late wake-up of
the thread does not delay it.

The timestamp of CoreMIDI is in units of `mach_absolute_time`, the clock of Link on macOS. The
conversion is `clock.microsToTicks(t)`. link2midi sends with `MIDISendEventList`, the API of
Universal MIDI Packets. The macOS 26 SDK marks the older `MIDISend` as to be deprecated. Each
MIDI 1.0 system message travels as one UMP word of message type 1, group 0.

The main thread reads the commands on stdin with `readCommands` of `src/session.cpp`, which
link2midi-jack shares, and commits each change with `commitAppSessionState()`. On `q` or at the
end of stdin, it stops the clock thread, which sends Stop to a device that plays. The Stop goes
2 ms after the last message that the thread gave CoreMIDI, if that is later than now, so up to the
lookahead plus 2 ms ahead. The thread waits until that time before it ends: in a test, CoreMIDI
dropped a message 5 ms ahead when its client exited at once.

## The scheduler

`ClockScheduler` in `src/clock-scheduler.hpp` holds the next clock to send and the state of the
transport of the device. It does no I/O, and the tests drive it with the `SessionState` of a Link
object that is not enabled.

```mermaid
stateDiagram-v2
    [*] --> Stopped
    Stopped --> Armed: the session plays
    Armed --> Playing: FA goes out, 2 ms before the clock of the start bar
    Armed --> Stopped: the session stops
    Playing --> Stopped: the session stops, FC at timeForIsPlaying()
    Playing --> Stopped: the timeline jumps more than 0.25 beat, FC at once
    Playing --> Stopped: quit, FC at once
```

Each call of `advance` gets a window of host times, from its begin up to its end, and returns the
events due before the end that no earlier call returned, in time order and at least 2 ms apart.
An event due before the window goes at its begin. link2midi passes the window from now to now
plus the lookahead, and link2midi-jack the window of a cycle. `advance` writes the events to a
buffer that the constructor reserves, and returns a view of it. So it allocates no memory, as the
process callback of JACK requires, and a test counts the allocations of a call.

Each call of `advance` does four steps:

1. It compares the next clock with the beat at the begin of the window. If the timeline moved by
   more than 0.25 beat, the count starts again from the next clock, and a device that plays gets
   Stop. The timeline moves when link2midi joins a session, or when a peer calls
   `forceBeatAtTime`.
2. If the session plays and the device is stopped, it arms Start on the first bar line after
   `timeForIsPlaying()`. The start is never before the next clock. If the session stopped and the
   device plays, Stop waits for the window that holds `timeForIsPlaying()` less the offset, and
   goes among the clocks of that window in time order. If the session plays again before that
   window, Stop does not go out: for the devices, the session never stopped.
3. It sends each clock whose time, less the offset, falls before the end of the window. Start goes
   2 ms before the clock of its bar line, so it can fall in the window before that clock.
4. It moves each event to 2 ms after the event before it, if that is later, also across calls. An
   event that this moves past the end of the window waits for the next call, with the events
   after it. A buffer that the constructor reserves holds them.

`finish` gives the Stop that ends the playback, at the time that it gets, or 2 ms after the last
event if that is later. It also gives a Stop that still waits for a window, and drops the other
events that wait.

`ClockTiming::create` and `Options::parse` check the command line once, at the start. They refuse
a quantum whose bar is not a whole number of clocks. With `--quantum 4.1`, a bar holds 98.4 clocks,
and a count of 98 clocks lasts 4.083 beats: Start would miss the bar lines of Link.

## link2midi-jack

`src/jack-main.cpp` opens the client `link2midi` of JACK, with the MIDI output port `clock_out`. It
does not start a server (`JackNoStartServer`). At the start, `jack_get_time` and the clock of Link
must agree within 1 ms, or link2midi-jack exits with 1: the times of JACK go to `beatAtTime` of
Link as they are.

JACK calls the process callback once in each cycle, in its realtime thread. `jack_get_cycle_times`
gives the host times of the start of the cycle and of the start of the next cycle. A message that
the client writes in a cycle leaves the bridge later by the playback latency L of `clock_out`. So
the cycle covers the window from start + L to next + L, and the callback asks `advance` for the
events of that window. `frameOf` in `src/jack-cycle.cpp` puts the event at time t on frame
(t − start − L) × n / (next − start), rounded down, where n is the number of frames in the cycle.
The latency callback keeps the playback latency of the port, the maximum of its range, in an
atomic.

The process callback calls only `jack_port_get_buffer`, `jack_midi_clear_buffer`,
`jack_get_cycle_times`, `captureAudioSessionState`, `advance` and `jack_midi_event_write`, and
atomic operations. It takes no lock, makes no allocation and does no I/O. Each message is one
event of one byte, because `-X seq` reads one message from each event. `jack_midi_event_write`
refuses an event at a frame past the cycle, or before the previous event of the cycle.
link2midi-jack counts the refused messages and prints the count when it exits.

A thread of link2midi-jack connects `clock_out` to the MIDI inputs of the other clients that
`--dest` or `--all` selects, by the name or an alias of the port. It connects them at the start,
and again when a selected port registers, for example when a device comes back. The registration
callback only queues the port. It runs in the thread that answers the notifications of JACK,
where a request to the server can wait for a notification to itself. A connection that exists
counts as a success. A connection that someone removes stays removed until the port registers
again.

On `q` or at the end of stdin, the next cycle writes the Stop of `finish` at the frame of its
time, at most 2 ms after the begin of the window. A cycle shorter than 2 ms puts it at its last
frame. The main thread then waits for two more cycles, at most 1 s, because the bridge takes the
output of a cycle during the next one. Then the client deactivates and closes. If the server goes
away, the shutdown callback writes a fixed message with `write(2)` and sets a flag, because JACK
calls it as an asynchronous signal handler. At `q`, link2midi-jack then exits with 1, without the
Stop.

## The MIDI bridges of JACK

link2midi-jack relies on these facts. They come from the sources of JACK2 1.9.22, and from the
JACK servers of the Mac and of the Lima VM.

- In the asynchronous mode, the default of `jackd`, the server writes the output of a cycle during
  the next cycle (`ProcessAsync` of JACK2). A message leaves the bridge two periods after the
  start of the cycle in which a client writes it, plus its frame: 42.7 ms on the Pi, with 1024
  frames at 48 kHz, and 11.6 ms on the Mac, with 256 frames at 44.1 kHz. In the synchronous mode,
  `jackd -S`, the server writes the output of a cycle at the end of the cycle, and a message
  leaves one period after the start of the cycle, plus its frame.
- `-X coremidi` reports this delay as the playback latency of its ports: 512 frames on the Mac,
  and 256 frames in the synchronous mode (`Attach` in `JackCoreMidiDriver.mm`). `-X seq` reports
  no latency. So on the Pi each message leaves two periods after its time,
  and `--offset-ms` must hold these 42.7 ms as well as the delay of the device.
- The bridges keep the frame of each message. `-X seq` (`linux/alsa/alsa_seqmidi.c`) puts each
  message on a queue of the ALSA sequencer, at the time of its frame plus one period after the
  cycle in which the bridge writes it (`snd_seq_ev_schedule_real`). The kernel of the Pi runs the
  queues on its high-resolution timer (`CONFIG_SND_SEQ_HRTIMER_DEFAULT=y`). `-X coremidi`
  (`macosx/coremidi/JackCoreMidiOutputPort.mm`) gives CoreMIDI a timestamp for each message, by
  the same rule.
- `-X seq` reads one MIDI message from each event of JACK. It encodes the first message of the
  event (`snd_midi_event_encode`) and drops the rest of the bytes.
- JACK and Link read the same clock. On Linux, both read `CLOCK_MONOTONIC_RAW`: JACK through its
  default clock source (`JackLinuxTime.c`), and Link through `platforms/Config.hpp`. On macOS,
  both read `mach_absolute_time`, and on the Mac `jack_get_time` and Link agreed to the
  microsecond.
- The bridges give the ports of the devices numbers, in the order in which they find them.
  `-X seq` names them `system:midi_playback_N` and `system:midi_capture_N`, with the name of the
  ALSA client in two aliases. The aliases take the direction of the ALSA port: in the VM,
  `system:midi_playback_1` has the aliases `alsa_pcm:Midi-Through/midi_capture_1` and
  `Midi-Through:midi/capture_1`. `-X coremidi` names them `system_midi:playback_N` and
  `system_midi:capture_N`, with the name of the CoreMIDI endpoint in an alias, such as
  `coremidi:Link Probe:in1`. JACK finds a port by its name or by an alias
  (`JackPort::NameEquals`).
- When a CoreMIDI device comes or goes, `-X coremidi` starts again, and restores the connections
  of the ports that still exist (`Restart` in `JackCoreMidiDriver.mm`). While it starts again, it
  reads no output, so the ports that stay connected lose the messages of a few cycles. A port that
  goes away loses its connections, and gets a new number when it comes back.
- The latency callback comes after a new connection takes effect. The server sends it from its
  thread of notifications, after the cycle that switches to the new graph (`ProcessNext` and
  `NotifyGraphReorder` in `JackEngine.cpp`). Until it arrives, the cycles use the old latency. On
  the Mac, the clocks of the first cycle or two after a connection can leave late by up to the
  latency of the bridge. With `-X seq` the latency stays 0.
- `-X seq` belongs to the ALSA driver, which reads the output of the clients in its `Write`,
  before the server wakes the clients for the next cycle. `-X coremidi` is a slave of the audio
  driver. It reads the output of the clients after the freewheel driver, the first slave, wakes
  them for the next cycle (`ProcessGraphAsyncMaster` in `JackAudioDriver.cpp`, `ProcessReadAsync`
  in `JackMidiDriver.cpp`), and it reads the buffer of the port of the client itself. A client
  that clears its buffer and writes the next cycle before the bridge reads it loses the messages
  of the cycle. The bridge then sends the messages of the next cycle twice: one period early, then
  on time. In the synchronous mode of the server, `jackd -S`, the bridge reads the output after
  the clients finish the cycle (`ProcessWriteSync`), and the race does not occur.

## SuperCollider

sclang joins the session with a `LinkClock` while link2midi runs. The clock takes the tempo and the
phase of the session. The patterns that it plays then land on the same bar lines as the MIDI
devices. No other network code is needed.

- Tempo. `LinkClock` is a `TempoClock`, so its tempo is in beats per second (BPM / 60). The tempo
  of the constructor holds only in a new session. In a test, `LinkClock(1)` moved from 60 to
  120 BPM at once.
- Quantum. The quantum starts from the `beatsPerBar` of the clock, 4. It must equal
  `--quantum` of link2midi. The SuperCollider guide advises against a change while the clock runs:
  change `beatsPerBar` to change the meter.
- Latency. `latency` is 0 by default. Set it to `s.latency`, 0.2 s by default. The clock then runs
  ahead by that time, and the OSC bundles carry the same lead. The sound leaves at the right Link
  time.
- Start and stop. `LinkClock` turns on start/stop sync, but the clocks of SuperCollider never stop.
  Start and stop arrive as the notices `\linkStart` and `\linkStop`, which a `SimpleController`
  receives. sclang has no method to start or stop the transport of the session.
- Versions. SuperCollider 3.14.1 holds Link 3.0.6, and link2midi uses Link 4.1.1. The protocol is
  the same, and Link 3.0.6 skips the new entries of the messages.

A part that starts with `quant: -1` on `\linkStart` can start one bar early. sclang receives
`\linkStart` when link2midi commits the request, not when the transport starts, and its clock runs
0.2 s ahead. So the part starts one bar before the MIDI devices whenever a bar line falls 0.2 to
0.3 s after the request: at 120 BPM, one start in twenty. `examples/sync.scd` computes the bar of
link2midi instead: the first bar line at least `~startLead` (0.3 s) after the request.
`~startLead` copies `kStartLead`, and `tests/copies-test.cpp` checks that the copies agree.

## Measurements

The measurements come from real processes on a Mac with macOS 26.6: link2midi or link2midi-jack,
sclang 3.14.1 and `clockprobe`. `clockprobe` is a third Link peer with a virtual MIDI destination.
For each message, it computes the distance from its own Link grid. sclang sends it an OSC message
on each beat. The receive block of CoreMIDI only stamps the arrival of each MIDI message and
queues it, without a lock. Another thread of the probe measures and prints, so the work of the
probe does not delay the next packets.

On 2026-12-19, with the change that keeps 2 ms between two messages, built by the `release`
preset, clockprobe and sclang ran with each program in turn. In each run, Enter started the
transport, `140` set the tempo, Enter stopped and started the transport again, and `q` ended the
run while the transport played. The JACK server ran in the synchronous mode,
`jackd -S -X coremidi -d coreaudio`.

| Measure | link2midi | link2midi-jack with `jackd -S` |
|---|---|---|
| MIDI Start against the Link bar line, two starts | -1.965 and -1.973 ms | -1.985 and -1.977 ms |
| The part of sclang started by `\linkStart` | +0.50 and +0.61 ms from the bar line | +1.14 and +1.18 ms from the bar line |
| Arrival of the MIDI clocks | 1074 clocks: median 27 µs late, p99 55 µs. One clock arrived 1.47 ms late at the change of tempo. | 1123 clocks: median 24 µs late, p99 50 µs, at most 109 µs |
| Timestamps of the MIDI clocks | Median 7.9 µs early, p99 7.3 µs early, except the clock above | Median 9.3 µs early, from 21.6 µs early to 2.7 µs late |
| sclang event on each beat, with latency 0 and no server | Mean 0.83 ms late, at most 1.24 ms | Mean 1.01 ms late, at most 1.36 ms |
| Change of tempo from 120 to 140 BPM | The probe and sclang moved to 140 BPM. | The probe and sclang moved to 140 BPM. |
| Stop on Enter, and on `q` while the transport played | Both arrived. | Both arrived, and the port refused no message. |

Start went 2 ms before the bar line, and arrived as late as the clocks. The clock 1.47 ms late was
already in CoreMIDI when the tempo changed, and kept the old tempo.

On 2026-12-16, with the code of this repository after the changes for JACK, built by the
`release` preset, clockprobe and sclang ran with each program in turn. In each run, Enter started
the transport, `140` set the tempo, Enter stopped and started the transport again, and `q` ended
the run while the transport played. The JACK server ran `jackd -X coremidi -d coreaudio`, at
44.1 kHz with periods of 256 frames.

| Measure | link2midi | link2midi-jack |
|---|---|---|
| MIDI Start against the Link bar line, two starts | +23 and +24 µs | +8 and +24 µs |
| The part of sclang started by `\linkStart` | +1.05 ms from the bar line | +0.08 ms from the bar line |
| Arrival of the MIDI clocks | 1721 clocks: median 24 µs late, p99 35 µs, at most 52 µs | 1724 clocks: median 10 µs late, p99 31 µs. One clock arrived 0.93 ms late at the change of tempo, and two arrived 5.8 ms early. |
| Timestamps of the MIDI clocks | From 3.6 to 0.3 µs early | Median 16.7 µs early, p99 2.3 µs early, except the three clocks above |
| sclang event on each beat, with latency 0 and no server | Mean 0.67 ms late, at most 1.06 ms | Mean 0.54 ms late, at most 1.07 ms |
| Change of tempo from 120 to 140 BPM | The probe and sclang moved to 140 BPM. | The probe and sclang moved to 140 BPM. |
| Stop on Enter, and on `q` while the transport played | Both arrived. | Both arrived, and the port refused no message. |

The frame of an event rounds its time down, by up to one frame, 22.7 µs at 44.1 kHz. So the
timestamps of link2midi-jack come early. The clock 0.93 ms late was already written when the tempo
changed, and kept the old tempo.

The two early clocks come from the race of `-X coremidi` in
[The MIDI bridges of JACK](#the-midi-bridges-of-jack): each went out twice, one period early and
then on time. Two longer runs of link2midi-jack at 100 BPM, with a copy of clockprobe that counts
the clocks that arrive twice or never, measured the rate. In 7 minutes, of 16,680 clocks, one
arrived twice and two never arrived. A test client that writes a counter at frame 0 of every cycle
measured the bridge itself: of 10,337 counters in 60 s, the bridge lost 27 and sent 26 twice. A
device that misses a clock, or counts one twice, plays one clock off the session until the next
Start. On 2026-12-17, the same runs went with a program that prints the notifications of CoreMIDI.
In 120 s, the test client saw 3 counters lost and the next ones sent twice. In 5 minutes at
200 BPM, link2midi-jack lost one clock and sent one twice. Neither run had a change of the setup
of CoreMIDI after its start, so no start of the bridge caused these losses.

On 2026-12-17, the same runs of link2midi-jack used a server in the synchronous mode,
`jackd -S -X coremidi -d coreaudio`. The bridge reported a playback latency of 256 frames.

| Measure | link2midi-jack with `jackd -S` |
|---|---|
| MIDI Start against the Link bar line, two starts | +13 and +15 µs |
| The part of sclang started by `\linkStart` | +0.79 ms from the bar line |
| Arrival of the MIDI clocks | 1723 clocks: median 13 µs late, p99 48 µs, at most 109 µs |
| Timestamps of the MIDI clocks | Median 20.7 µs early, from 35.7 to 0.3 µs early |
| sclang event on each beat, with latency 0 and no server | Mean 0.92 ms late, at most 1.22 ms |
| Change of tempo from 120 to 140 BPM | The probe and sclang moved to 140 BPM. |
| Stop on Enter, and on `q` while the transport played | Both arrived, and the port refused no message. |

In 5 minutes at 100 BPM, of 11,941 clocks, none arrived twice or early, and none was lost. The
test client sent 10,336 counters in 60 s, and each arrived once, one period after the one before.
Then a second CoreMIDI destination of the test client came and went, and the bridge started again
twice. The port that stayed connected lost 3 counters and then 4: 17 and 23 ms of messages. At
120 BPM, clocks come 20.8 ms apart, so each start of the bridge can lose up to two clocks.

On 2026-12-14, with the code of this repository built by the `release` preset:

| Measure | Result |
|---|---|
| MIDI Start against the Link bar line | +29 µs |
| The part of sclang started by `\linkStart` | On the bar line of Start, +0.1 ms |
| Arrival of the MIDI clocks, 1290 clocks | Median 38 µs, mean 43.5 µs, p99 105 µs. Three clocks arrived 0.31 to 0.86 ms late, with their timestamps on the grid. The queue of the probe dropped no message. |
| Timestamps of the MIDI clocks | Within 1.4 µs of the grid, except the clocks that CoreMIDI held at the change of tempo: up to 0.96 ms off the new grid. |
| sclang event on each beat, with latency 0 and no server | Mean 0.82 ms late, at most 1.64 ms |
| Change of tempo from 120 to 140 BPM in link2midi | The probe and sclang moved to 140 BPM. |

In a run of the same day with an earlier probe, which locked a mutex and printed inside the receive
block of CoreMIDI, one clock arrived 2.3 ms late with its timestamp on the grid.

Earlier, with the same scheduling in the single file `link2midi.cpp` and Link 4.1.1:

| Measure | Result |
|---|---|
| sclang joins the session | `LinkClock(1)` moved from 60 to 120 BPM and saw 2 peers within 10 ms. |
| Agreement of the timelines of two processes | Median offset from 0.3 to 12 µs, in 6 runs |
| Delivery of the clocks by CoreMIDI, 3.4 minutes | 9760 clocks: mean 43.5 µs late, p99 74 µs, at most 213 µs. No clock was sent late. |
| Delivery with a loaded CPU, 12 processes at 100% on 10 cores | Mean 9 to 14 µs late, p99 20 to 24 µs |
| MIDI Start against the Link bar line | +22 to +54 µs, in 5 runs, with link2midi started before or after sclang |
| Lookahead of 5 ms in place of 20 ms | In about half of the runs, at least one clock went out late, up to 13 ms. The thread stalled for up to 33 ms. At 20 ms, no clock of 11,035 was late. |

The delay of sclang with latency 0 comes from the scheduler of the language and from UDP. With
`latency_(s.latency)` the server plays each bundle at its timestamp, and that delay does not reach
the audio. Nobody measured the audio of scsynth, or the timing of a hardware device.

### On the Pi

On 2026-12-19, link2midi-jack ran on the Pi 5, built by the `linux-release` preset. The JACK server
ran `-X seq` in the asynchronous mode, with periods of 1024 frames at 48 kHz. The clock port went to
the USB-MIDI adapter of the setup, "USB MIDI Interface" with the USB id `fc02:0101`, and on to the
metronome in IN mode. The thru of the metronome sent each message back through the adapter.
`aseqdump` printed each message that came back, and a script stamped the time of its arrival.

| Measure | Result |
|---|---|
| Messages back, in two runs at 120 BPM with four starts | 1335 clocks, 4 Starts and 4 Stops |
| Time between two clocks | Median 20.81 ms |
| The clock of the start bar | Lost at each of the 4 starts. "Midi Through" got it each time. |

So link2midi-jack and the bridge sent that clock, and the setup lost it after the ALSA sequencer. A
test client of JACK then sent groups of messages to the adapter, 20 groups for each case, 100 ms
apart. The metronome sends back each `F8`, and it ignores `FE`, Active Sensing.

| Messages of a group | Clocks back |
|---|---|
| `F8` alone | 20 of 20 |
| `FE` and `F8` at the same frame | 0 of 20 |
| `F8` and `F8` at the same frame | 20 of 40 |
| `F8` one frame, 21 µs, after `FE` | 4 of 20 |
| `F8` 1 ms after `FE` | 20 of 20 |
| `F8` 2 ms after `FE` | 20 of 20 |

With `aseqsend` in place of JACK, every pair came back whole: `FE F8` and `F8 F8` 20 times each, and
`FA F8` 5 times. The two messages of a pair came back 0.1 to 0.3 ms apart, so the metronome takes
two messages back to back. The adapter loses the second of two messages that reach it less than
1 ms apart. Its OUT endpoint takes packets of 8 bytes, two events of USB-MIDI. The loss fits an
adapter that sends only the first event of a packet, and a kernel that puts two messages that come
together in one packet.

Later the same day, link2midi-jack ran with the change that keeps 2 ms between two messages. It
sent the clock to the adapter, and also to "Midi Through", a port of the ALSA sequencer that
passes on what it gets, so `aseqdump` printed what link2midi-jack sent. In 37 s at 120 BPM, Enter
started and stopped the transport ten times. The port refused no message.

| Measure | "Midi Through" | Back from the metronome |
|---|---|---|
| Messages | 1774 clocks, 10 Starts and 10 Stops | 1774 clocks, 10 Starts and 10 Stops |
| From Start to the clock of its bar | 1.90 to 2.09 ms | 1.95 to 2.17 ms |
| Shortest time between two messages | 1.89 ms | 1.81 ms |
| Time between two clocks | Median 20.80 ms, at most 21.59 ms | Median 20.81 ms, at most 21.53 ms |

So the clock of each start bar reached the metronome, and so did each Stop. The longest time
between two clocks holds a Stop 19.68 ms after the first clock: the gap moved the second clock
about 0.8 ms later.

`aseqdump` prints every message. `amidi --dump` leaves out the clock and Active Sensing, unless it
gets `-c` and `-a`.

## Limits

The bridge puts the clocks on the timeline with precision. The real limits are in the devices and
in a few edge cases of the session.

- Latency of the devices. Link aligns the moment of the sound, MIDI clock only the moment of the
  clock. Each synth sounds with its own delay after the clock. To measure it, record the click of a
  Link app and the synth together. Then set the delay with `--offset-ms`. The value holds for every
  destination: for different delays, run one program for each device.
- Changes of tempo. A device computes the tempo from the time between the clocks and usually
  smooths it. It follows a change with a delay that depends on the model. The clocks that already
  left link2midi keep the old tempo.
- Jumps of the timeline. The count jumps when link2midi joins an existing session, or when a peer
  calls `forceBeatAtTime`. Up to 0.25 beat, link2midi catches up: it sends the missing clocks at
  once, or it waits. Over 0.25 beat, it stops the device and starts it again on the next bar line.
- Peers started together. If two peers enable Link less than 0.5 s apart, the session id picks the
  session, not its age. In a test, link2midi joined the session of the probe at 100 BPM in place of
  its own 120.
- A late Start. If another peer starts the transport on a bar line that is past when the state
  arrives, link2midi starts on the next bar line. An exact catch-up needs Song Position Pointer
  and Continue, with a resolution of one sixteenth. link2midi does not send them.
- The other direction. For a MIDI master to drive the Link session, a bridge must estimate tempo
  and phase from the incoming clocks, and call `forceBeatAtTime`. link2midi does not do it yet:
  [roadmap.md](roadmap.md) lists it as a goal.
- USB-MIDI adapters. The adapter of the Pi, the only one at hand, loses the second of two messages
  less than 1 ms apart ([On the Pi](#on-the-pi)), so link2midi keeps 2 ms between two messages.
  Above 625 BPM, two clocks come less than 4 ms apart, and there is no room for Start 2 ms from
  each of them. Start then makes the clock of the bar and the next ones late, by up to 1.5 ms at
  999 BPM. In a JACK cycle shorter than 2 ms, the Stop of `q` can come less than 2 ms after the
  last clock.
- Network. Link uses UDP multicast on port 20808, on every active interface, loopback included. On
  one Mac it works with no network. Between Macs, the network must let multicast through.
- Parsing. On 2026-12-07, four checks of the parsing of network messages landed on the 5.0 beta of
  Link, after 5.0b3. Link 4.1.1 does not have them.
