# Ableton Link and MIDI beat clock

Link keeps tempo, bar phase and start/stop aligned between apps on the same local network, and
between processes on the same computer. MIDI devices do not speak Link. link2midi is the bridge:
it is a Link peer, and it turns the shared timeline into 24 MIDI clock pulses per beat. This file
describes the two protocols as Link 4.1.1 implements them. The source files that it names are in
`external/link/include/ableton/`.

## Link concepts

A Link peer shares the tempo and the bar phase with the other peers of its session, and the
start/stop state if it turns on start/stop sync. It does not share the position in a song, the
meter, the notes or the latency of the devices.

- Peer and session. Each enabled `ableton::Link` object is a peer. The peers on the same local
  network find each other and form a session with no master. Any peer can change the tempo, and
  the others follow.
- Timeline. A session has one timeline, a line that maps time to beats. Three numbers describe it:
  tempo, `beatOrigin` and `timeOrigin`. The beat at time t is
  `beatOrigin + (t - timeOrigin) × bpm / 60`. On the network they travel as integers: microseconds
  per beat, millionths of a beat, and microseconds.
- Local beat, shared phase. The beat number belongs to each peer. Only the phase is shared: the
  position inside the quantum. With a quantum of 4, one peer can be at beat 33 and another at
  beat -3. Both are at phase 1, and their downbeats fall together.
- Quantum. The quantum is the length in beats of the cycle that the phase follows, usually one bar
  (4 in 4/4). It does not travel on the network. Each app passes it to the calls of the API, so all
  peers must use the same value.
- Ghost time. Each session has a virtual clock. The clock is 0 at the moment the founder creates
  the session. A peer that
  joins measures the offset between its system clock and the ghost time. The timeline on the
  network is in ghost time, and each peer converts it to its own clock.
- Which session wins. A peer that sees another session measures its ghost time. If that session is
  older by more than 500 ms, the peer moves to it. Under 500 ms, the lower session id wins. A peer
  that was just enabled always founds a new session first, so it then joins the existing one and
  takes its tempo and phase.
- Which tempo wins. A change of tempo makes a timeline with a higher `beatOrigin` than the one
  before. A peer takes a new timeline of its session only if its `beatOrigin` is higher, so the
  last change wins.
- Start/stop. Start/stop sync is optional (`enableStartStopSync`). The state holds "playing or
  not", a beat and a timestamp, and the newest timestamp wins. A peer with the sync off still sends
  the start/stop state of its session to the others.
- Clock and latency. Every time of the API is in microseconds of the system clock. On macOS that
  clock is `mach_absolute_time`. Link aligns the moment at which the sound leaves the speaker. Each
  app therefore adds its own output latency. The tempo is limited to 20 to 999 BPM.

Link is header-only. Its license is GPL-2.0-or-later, or a commercial license from Ableton.

## The protocol on the network

Link uses two protocols over UDP. Discovery, over multicast, announces the state of each peer.
Measurement, over unicast, estimates the offset between two clocks. A message holds at most 512
bytes, and numbers travel in network byte order (big-endian).

```mermaid
sequenceDiagram
    participant N as sclang, new peer
    participant F as link2midi, founder
    Note over N: enable(): founds session S2 with ghost time 0
    N->>F: ALIVE over multicast: tmln, sess S2, stst, mep4
    F->>N: RESPONSE over unicast: tmln, sess S1, mep4
    loop about 50 rounds, more than 100 samples
        N->>F: PING: __ht
        F->>N: PONG: sess, __gt, __ht, _pgt
    end
    Note over N: S1 is older by more than 0.5 s: sclang joins S1 and takes its tempo and phase
    N->>F: ALIVE: sess S1
    N-->F: ALIVE every 250 ms, both ways
    Note over F: tempo to 140 BPM
    F->>N: ALIVE at once: tmln with a higher beatOrigin
    N->>F: BYEBYE on exit
```

### Discovery

Each peer opens a socket on each active IPv4 interface, loopback included, and joins the group
224.76.78.75 on port 20808. As a backup it also uses each IPv6 link-local address, with the group
`ff12::8080` on the same port. The peer scans the interfaces again every 5 seconds.

| Field | Bytes | Value |
|---|---|---|
| Protocol | 8 | `_asdp_v` followed by version 1 |
| Type | 1 | 1 ALIVE, 2 RESPONSE, 3 BYEBYE |
| TTL | 1 | 5 seconds |
| Group | 2 | 0 |
| Peer id | 8 | Random. A peer that founds a session makes a new one. |
| Entries | the rest | A key of 4 characters, a length of 4 bytes, and the value |

| Entry | Content |
|---|---|
| `tmln` | Tempo in microseconds per beat, `beatOrigin` in millionths of a beat, `timeOrigin` in microseconds of ghost time. |
| `sess` | The session id: the id of the peer that founded it. |
| `stst` | Playing or not, a beat, and a timestamp in ghost time. |
| `mep4`, `mep6` | The UDP address and port for measurement. |
| `aep4`, `aep6` | The address for Link Audio, in Link 4 only. |

A peer sends ALIVE every 250 ms, the TTL of 5 seconds divided by 20. It also sends one at once
after each change, but never less than 50 ms after the one before. A peer that receives ALIVE
answers with RESPONSE to the address of the sender. The others forget a peer that is silent for
5 seconds. On exit, a peer sends BYEBYE.

A peer skips the entries that it does not know. Because of this, Link 3.0.6 in SuperCollider and
Link 4.1.1 in link2midi work together.

Sources: `discovery/IpInterface.hpp`, `discovery/v1/Messages.hpp`, `discovery/UdpMessenger.hpp`,
`discovery/PeerGateway.hpp`, `discovery/Payload.hpp`, `platforms/posix/ScanIpIfAddrs.hpp`,
`link/PayloadEntries.hpp`, `link/PeerState.hpp`.

### Measurement

A measurement message starts with `_link_v` followed by version 1. There are two types, PING (1)
and PONG (2). PING carries the host time of the peer that measures (`__ht`). From the second
round on, PING also carries the ghost time of the last PONG (`_pgt`). PONG carries the ghost time
of the peer that answers (`__gt`) and the host time that it received. It also carries the ghost
time of the PONG before (`_pgt`).

Each round gives two estimates of the offset, as NTP does: `gt - (h1 + h2) / 2` and
`(gt1 + gt2) / 2 - h`. When more than 100 estimates exist, their median becomes the offset to that
peer. Each PING waits at most 50 ms, and the measurement fails after 5 waits with no answer.

To measure a session, Link prefers the peer that founded it. A peer that joined a session measures
it again every 30 seconds.

Sources: `link/v1/Messages.hpp`, `link/Measurement.hpp`, `link/MeasurementService.hpp`,
`link/Sessions.hpp`, `link/Controller.hpp`.

## The calls of the library

A program with no audio thread, such as a MIDI bridge, reads and writes the session with
`captureAppSessionState()` and `commitAppSessionState()`. Every other call works on that local
copy, a `SessionState` object that the program uses and drops in the same block of code.

| Call | Thread | Purpose |
|---|---|---|
| `ableton::Link link(bpm)` | any | Makes the peer, disabled. Its timeline starts at beat 0 at the tempo `bpm`. |
| `enable(true)` | any, not realtime | Starts the network: founds a new session, then moves to the existing one, if any. |
| `enableStartStopSync(true)` | any, realtime | Receives and sends the start/stop state. |
| `numPeers()` | any, realtime | The number of other peers in the session. |
| `setNumPeersCallback`, `setTempoCallback`, `setStartStopCallback` | the callback runs on a thread of Link | Notices of changes, for a user interface. |
| `clock().micros()` | any, realtime | The system time in microseconds, the scale of every time of the API. |
| `captureAppSessionState()`, `commitAppSessionState(s)` | any but the audio thread, not realtime | A copy of the session, and the write of its changes, which Link sends to the other peers. |
| `captureAudioSessionState()`, `commitAudioSessionState(s)` | the audio thread only, realtime | The same pair inside the audio callback. |
| `beatAtTime(t, q)`, `phaseAtTime(t, q)`, `timeAtBeat(b, q)` | on the copy | Conversions between time and beat for the quantum `q`. |
| `setTempo(bpm, t)` | on the copy | A new tempo from the time `t`. |
| `requestBeatAtTime(b, t, q)` | on the copy | A quantized launch. Alone, it maps `b` to `t`. With other peers, it waits for the first time after `t` with the phase of `b`. |
| `forceBeatAtTime(b, t, q)` | on the copy | Forces the mapping on the whole session. Ableton advises against it, except to follow an external clock. |
| `setIsPlaying(p, t)`, `isPlaying()`, `timeForIsPlaying()` | on the copy | The start/stop state and the time from which it holds. |

The documentation in `Link.hpp` advises against changes to the session from the audio thread and
from an application thread at the same time.

## MIDI beat clock

MIDI clock sends 24 pulses per quarter note and a few transport commands. The tempo does not travel
as a number. The receiver computes it from the time between the pulses, 20.83 ms at 120 BPM.

| Bytes | Message | Effect |
|---|---|---|
| `F8` | Timing Clock | One pulse, 24 per quarter note. |
| `FA` | Start | Starts the song from its beginning. Timing Clocks follow. |
| `FB` | Continue | Continues from the point where the song stopped. |
| `FC` | Stop | Stops the song. |
| `F2 ll mm` | Song Position Pointer | The position in MIDI beats (1 MIDI beat = 1 sixteenth = 6 clocks), on 14 bits, low byte first. |

The first four are real-time messages of one byte, and they can travel in the middle of other
messages. The protocol does not carry the bar. Bar 1 of a device is the point where it receives
Start. It does not carry the latency either, so the sender must make up for it.

The official table only says that Timing Clocks follow Start. In practice, a receiver counts the
first `F8` after `FA` as the start of the song. So link2midi sends `FA` 2 ms before the clock of
the bar line, and that clock stays on the bar line.

## Sources

- Ableton Link, release Link-4.1.1: `README.md`, `TEST-PLAN.md`, `include/ableton/Link.hpp` and
  `include/ableton/Link.ipp`.
- The clock on macOS: `platforms/darwin/Clock.hpp`.
- SuperCollider 3.14.1: `LinkClock.sc`, `SC_LinkClock.cpp`, and the submodule
  `external_libraries/link`, at Link-3.0.6.
- [MIDI beat clock](https://en.wikipedia.org/wiki/MIDI_beat_clock), Wikipedia.
- [Summary of MIDI 1.0 Messages](https://midi.org/summary-of-midi-1-0-messages), MIDI Association.
- `MIDIServices.h` in the macOS 26 SDK: the timestamps of `MIDISendEventList` and the virtual
  destinations.
