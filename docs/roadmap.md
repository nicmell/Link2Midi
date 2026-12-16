# Roadmap: link2midi on a Raspberry Pi 5

link2midi will run as a systemd service on a Raspberry Pi 5, where JACK2 is the audio server. On
the Pi it will send its clock to a virtual MIDI port, and a router outside link2midi will connect
the port to the devices. The main device is the metronome of the project `arduino-metronome-2`.
This file states the goals, the facts that bear on them, and the decisions that are still open.
When a goal is done, its description moves to README.md and implementation.md.

## Goals

1. A service. On the Pi, link2midi runs as a systemd unit, with no terminal. It starts at boot,
   and it sends Stop to the devices when systemd stops it.
2. A virtual port. On the Pi, in place of `--dest` and the destinations of CoreMIDI, link2midi
   creates a virtual MIDI port with [RtMidi](https://github.com/thestk/rtmidi) and sends the clock
   to it. link2midi does not know which devices listen.
3. Routing outside link2midi. A router connects the virtual port to the physical device, for
   example the command-line tool [RouteMIDI](https://github.com/gbevin/RouteMIDI).
4. The metronome. The main device is the metronome of `arduino-metronome-2` in its IN mode. It
   follows the clock of the session and passes each clock on to two Game Boys and to its sync jack.
5. The Mac. The program of README.md, with its options, its commands on stdin and CoreMIDI, stays
   for tests on the Mac.
6. Development on the Mac. A Linux environment on the Mac, defined in this repository, builds the
   program of the Pi and runs its tests. The Pi serves for the measurements and the final tests.
7. The other direction, later. The metronome in its OUT mode sends MIDI clock, and a program on
   the Pi moves the tempo and the phase of the Link session to follow it.

The setup on the Pi:

```mermaid
flowchart LR
    session["Link session<br/>UDP multicast, loopback included"]
    l2m["link2midi<br/>systemd unit on the Pi 5"]
    port["virtual MIDI port<br/>made with RtMidi"]
    router["router<br/>RouteMIDI or aconnect"]
    adapter["USB-MIDI adapter"]
    metronome["metronome in IN mode<br/>Arduino Uno shield"]
    gameboys["two Game Boys<br/>LSDJ in slave sync"]
    syncjack["sync jack<br/>one pulse per clock"]
    session <-->|timeline, start/stop| l2m
    l2m -->|F8, FA, FC| port --> router --> adapter
    adapter -->|TRS Type A, 31250 baud| metronome
    metronome --> gameboys
    metronome --> syncjack
```

## The metronome

The facts of this section come from `src/main.cpp` and `BUILD.md` of `arduino-metronome-2`.

- Connection. MIDI IN and MIDI OUT are 3.5 mm TRS jacks of Type A, at 31250 baud on the UART of
  the Arduino Uno. The USB port of the Uno is a serial port, so the Pi reaches the metronome
  through a USB-MIDI adapter.
- IN mode. A long press of the mode button selects it, and the green LED is on. The metronome
  reads `F8`, `FA`, `FB` and `FC`, and it counts `F8` only after `FA` or `FB`. Each `F8` raises
  the sync jack and clocks the two Game Boys at once, so the Game Boys get each clock with the
  timing of its arrival. After 400 ms with no `F8`, the metronome stops.
- Thru. In IN mode, the metronome sends each `F8`, `FA`, `FB` and `FC` that it receives out of its
  MIDI OUT.
- OUT mode. The pot sets the tempo from 10 to 255 BPM, and the pause button starts and stops. The
  metronome sends `FA` at the start, one `F8` on each pulse, and `FC` at the stop. In this mode it
  ignores its MIDI IN.

For link2midi, this means:

- The metronome plays only after `FA`. On the Pi, something must start the transport of the
  session. The open decisions list the choices.
- The thru sends the clock of link2midi back to the Pi. A program of the other direction must not
  listen to it while link2midi sends, or the clock goes around a loop.
- At a start in OUT mode, the sync jack and the Game Boys get pulse 0 together with `FA`, and the
  first `F8` comes one clock later, with pulse 1. A receiver puts the start of the song on the
  first `F8` after `FA` ([protocol.md](protocol.md#midi-beat-clock)). A program of the other
  direction that follows this rule puts beat 0 one clock after the Game Boys: 20.8 ms late at
  120 BPM. Either the firmware sends `F8` together with `FA`, or that program puts beat 0 one
  clock before the first `F8`.
- Link takes a tempo from 20 to 999 BPM, so the session cannot follow the pot below 20 BPM.

## Facts that bear on the design

These facts come from the sources of RtMidi 6.1.0, RouteMIDI 1.0.2 and Link 4.1.1, read on
2026-12-16.

- RtMidi sends at once. RtMidi has no call that sends a message at a later time. On CoreMIDI,
  `MidiOutCore::sendMessage` stamps each message with the current host time. On ALSA,
  `MidiOutAlsa::sendMessage` uses direct delivery (`snd_seq_ev_set_direct`). Today link2midi gives
  each clock to CoreMIDI 20 ms ahead, and CoreMIDI sends it at its timestamp. With RtMidi, a thread
  of link2midi must call `sendMessage` at the time of each clock, so a late wake-up delays the
  clock. On the Mac, the clock thread stalled for up to 33 ms in a test
  ([implementation.md](implementation.md#measurements)).
- RtMidi on JACK moves each message to the start of a period. `jackProcessOut` writes each waiting
  message at frame 0 of the next period of JACK (`jack_midi_event_reserve(buff, 0, space)`). A
  clock then moves by up to one period: 5.3 ms at 256 frames and 48 kHz, a quarter of the 20.8 ms
  between two clocks at 120 BPM.
- The ALSA sequencer can hold an event on a queue until its time, as CoreMIDI does with a
  timestamp. RtMidi does not use a queue for its output.
- RouteMIDI sees ALSA ports only. It is built on JUCE, which opens MIDI ports on Linux through the
  ALSA sequencer only (`juce_Midi_linux.cpp`). A JACK MIDI port is invisible to it. Its releases
  hold binaries for macOS and Windows only. On the Pi it builds from source, with
  `libasound2-dev` and `make` in `Builds/LinuxMakefile`.
- RouteMIDI forwards each message through two threads. The input thread of JUCE puts the message
  on a queue with a mutex, and a sender thread sends it (`ApplicationState::enqueueSend`). A timer
  looks every 200 ms for ports that went away or came back, and opens them again by name.
- `aconnect` of alsa-utils subscribes one ALSA port to another. The sequencer of the kernel then
  delivers each event, with no other process in the path. When the device goes away, the
  subscription ends, and nothing makes it again when the device comes back.
- The clock of Link on Linux is `CLOCK_MONOTONIC_RAW` (`platforms/Config.hpp` of Link).
  `std::chrono::steady_clock`, and so the sleeps of the C++ library, use `CLOCK_MONOTONIC`. A
  thread that sleeps until the time of a clock must convert between the two.
- A systemd unit has no terminal, and its stdin is `/dev/null`. link2midi reads commands until the
  end of stdin, so under systemd it exits at once.
- The limits in `/etc/security/limits.d/`, such as the realtime priority of the `audio` group, come
  from PAM and apply to login sessions. A systemd unit does not get them. It sets `LimitRTPRIO=`
  or `CPUSchedulingPolicy=` itself.

## Open decisions

1. The MIDI API on the Pi. RtMidi can make the virtual port on ALSA or on JACK. On ALSA, the clock
   does not wait for a period of JACK, RouteMIDI and `aconnect` see the port, and link2midi does
   not depend on the JACK server. JACK2 stays the audio server of the other programs. If a JACK
   program must read the clock, `a2jmidid` can bridge the ALSA port into JACK. Proposal: ALSA.
2. The timing of the output. With RtMidi, a thread at realtime priority must wake at each clock.
   The measurements on the Pi decide whether that is enough. If it is not, link2midi can put its
   output on an ALSA queue, through the API of ALSA in place of RtMidi.
3. The router. RouteMIDI opens the adapter again after an unplug, and adds two threads to the path
   of each clock. `aconnect` adds nothing to the path, but after an unplug a udev rule or a unit
   must connect the ports again. Proposal: measure both paths on the Pi with the same probe.
4. Start and stop on the Pi. The metronome plays only after `FA`, and sclang cannot start the
   transport of a session ([implementation.md](implementation.md#supercollider)). The choices:
   another Link app with start/stop sync, commands to link2midi as OSC (Open Sound Control)
   messages over UDP, which sclang can send, or the pause button of the metronome in IN mode. The
   button needs a change of the firmware and the MIDI input of the other direction. Proposal: OSC,
   with the commands of stdin, so that sclang or any other OSC program starts the transport.
5. The other direction. A second mode of link2midi, or a second program on `link2midi-core`. It
   estimates tempo and phase from the arrival times of the clocks, and calls `setTempo`,
   `setIsPlaying` and `forceBeatAtTime` ([protocol.md](protocol.md#the-calls-of-the-library)).
6. The Linux environment on the Mac. Proposal: a virtual machine of
   [Lima](https://github.com/lima-vm/lima) with Debian for arm64, at the release of Raspberry Pi OS
   on the Pi. It runs systemd, and its kernel has the ALSA sequencer, so the service, the router
   and the virtual port can run on the Mac.
