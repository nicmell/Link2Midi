# How link2midi works

link2midi is a Link peer that turns the timeline of the session into MIDI clock for the devices of
the Mac. [protocol.md](protocol.md) describes Link and MIDI beat clock. This file describes the
bridge between them, the SuperCollider side, the measurements and the limits.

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
device        stopped, has the tempo  |FA + F8: bar 1 of the device
sclang        bundle sent 0.2 s early ------------------------------> sounds on beat 4
```

The rules:

- Start goes with the clock of the first bar line after `timeForIsPlaying()`, in the same MIDI
  packet. When link2midi starts the transport itself (Enter), it picks the first bar line at least
  300 ms away, `kStartLead`. Every peer then gets the new state before the bar line.
- Stop goes out at `timeForIsPlaying()`. If that time is past, Stop goes out at once.
- The clock runs while the session is stopped, so the device knows the tempo when Start arrives.
- A change of tempo needs no code: the next clocks follow the new timeline. The clocks that CoreMIDI
  already holds, at most 20 ms of them, keep the old tempo.
- Every event goes to CoreMIDI with its exact time, 20 ms ahead (`--lookahead-ms`). `--offset-ms`
  takes a fixed time off every timestamp, to make up for a slow device.

## The clock thread

`runClock` in `src/main.cpp` runs on its own thread, with the quality of service
`USER_INTERACTIVE`. Every millisecond it reads the session with `captureAppSessionState()`, asks
`ClockScheduler::advance` for the events that are due, and gives them to CoreMIDI. CoreMIDI holds
an event with a future timestamp and sends it on time. A late wake-up of the thread does not
delay it.

The timestamp of CoreMIDI is in units of `mach_absolute_time`, the clock of Link on macOS. The
conversion is `clock.microsToTicks(t)`. link2midi sends with `MIDISendEventList`, the API of
Universal MIDI Packets. The macOS 26 SDK marks the older `MIDISend` as to be deprecated. Each
MIDI 1.0 system message travels as one UMP word of message type 1, group 0.

The main thread reads the commands on stdin and commits each change with
`commitAppSessionState()`. On `q` or at the end of stdin, it stops the clock thread, which sends
Stop to a device that plays.

## The scheduler

`ClockScheduler` in `src/clock-scheduler.hpp` holds the next clock to send and the state of the
transport of the device. It does no I/O, and the tests drive it with the `SessionState` of a Link
object that is not enabled.

```mermaid
stateDiagram-v2
    [*] --> Stopped
    Stopped --> Armed: the session plays
    Armed --> Playing: the clock of the start bar goes out with FA
    Armed --> Stopped: the session stops
    Playing --> Stopped: the session stops, FC at timeForIsPlaying()
    Playing --> Stopped: the timeline jumps more than 0.25 beat, FC at once
    Playing --> Stopped: quit, FC at once
```

Each call of `advance` does three steps:

1. It compares the next clock with the beat now. If the timeline moved by more than 0.25 beat, the
   count starts again from the next clock, and a device that plays gets Stop. The timeline moves
   when link2midi joins a session, or when a peer calls `forceBeatAtTime`.
2. If the session plays and the device is stopped, it arms Start on the first bar line after
   `timeForIsPlaying()`. The start is never before the next clock. If the session is stopped, it
   sends Stop to a device that plays.
3. It sends each clock whose time, less the offset, falls before now plus the lookahead.

`ClockTiming::create` and `Options::parse` check the command line once, at the start. They refuse
a quantum whose bar is not a whole number of clocks. With `--quantum 4.1`, a bar holds 98.4 clocks,
and a count of 98 clocks lasts 4.083 beats: Start would miss the bar lines of Link.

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

The measurements come from real processes on a Mac with macOS 26.6: link2midi, sclang 3.14.1 and
`clockprobe`. `clockprobe` is a third Link peer with a virtual MIDI destination. For each message,
it computes the distance from its own Link grid. sclang sends it an OSC message on each beat. The
receive block of CoreMIDI only stamps the arrival of each MIDI message and queues it, without a
lock. Another thread of the probe measures and prints, so the work of the probe does not delay the
next packets.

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
the audio. Nobody measured the audio of scsynth, or a hardware device.

## Limits

The bridge puts the clocks on the timeline with precision. The real limits are in the devices and
in a few edge cases of the session.

- Latency of the devices. Link aligns the moment of the sound, MIDI clock only the moment of the
  clock. Each synth sounds with its own delay after the clock. To measure it, record the click of a
  Link app and the synth together. Then set the delay with `--offset-ms`. The value holds for every
  destination: for different delays, run one link2midi for each device.
- Changes of tempo. A device computes the tempo from the time between the clocks and usually
  smooths it. It follows a change with a delay that depends on the model. The clocks that CoreMIDI
  already holds, at most 20 ms of them, keep the old tempo.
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
- Network. Link uses UDP multicast on port 20808, on every active interface, loopback included. On
  one Mac it works with no network. Between Macs, the network must let multicast through.
- Parsing. On 2026-12-07, four checks of the parsing of network messages landed on the 5.0 beta of
  Link, after 5.0b3. Link 4.1.1 does not have them.
