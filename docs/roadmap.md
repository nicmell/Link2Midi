# Roadmap: link2midi on a Raspberry Pi 5

link2midi will run as a systemd service on a Raspberry Pi 5, where JACK2 is the audio server. It
will be a client of JACK: it writes its clock to a MIDI port of JACK, and it reads Start and Stop
from a second port. The MIDI bridge of JACK passes the ports to the devices and to the other MIDI
programs. The main device is the metronome of the project `arduino-metronome-2`. This file states
the goals, the facts that bear on them, and the decisions that are still open. When a goal is
done, its description moves to README.md and implementation.md.

## Goals

1. A service. On the Pi, link2midi runs as a systemd unit, with no terminal. It starts at boot
   after the JACK server, and it sends Stop to the devices when systemd stops it.
2. A client of JACK. In place of the destinations of CoreMIDI, link2midi opens a MIDI output port
   of JACK through libjack. It writes each clock at the frame of its time on the Link timeline.
   The MIDI bridge of JACK2 passes the port to the devices: `-X seq` on Linux, `-X coremidi` on
   the Mac. Other clients of JACK can connect more ports to it. The same program runs on the Pi
   and on the Mac.
3. Routing through JACK. link2midi connects its clock port to the ports that its options name, by
   the name or an alias of the port, such as the port of the USB-MIDI adapter. When a port goes
   away and comes back, link2midi connects it again (`jack_set_port_registration_callback`).
4. Control over MIDI. A MIDI input port of JACK takes the place of the commands on stdin. sclang,
   or any other program or device that sends MIDI, starts and stops the transport through it. The
   section "Control over MIDI" states the messages.
5. The metronome. The main device is the metronome of `arduino-metronome-2` in its IN mode. It
   follows the clock of the session and passes each clock on to two Game Boys and to its sync jack.
6. The Mac. The program of README.md, with its options, its commands on stdin and CoreMIDI, stays
   for tests on the Mac.
7. Development on the Mac. A virtual machine of [Lima](https://github.com/lima-vm/lima) on QEMU,
   defined in this repository, runs Debian 13 for arm64, the release of Raspberry Pi OS on the Pi.
   It builds the program of the Pi and runs its tests, with a JACK server and the MIDI bridge of
   the Pi, on a kernel that has the ALSA sequencer. The Pi serves for the measurements and the
   final tests.
8. The other direction, later. The metronome in its OUT mode sends MIDI clock, and a program on
   the Pi moves the tempo and the phase of the Link session to follow it.

The setup on the Pi:

```mermaid
flowchart LR
    session["Link session<br/>UDP multicast, loopback included"]
    sclang["sclang<br/>LinkClock and MIDIOut"]
    l2m["link2midi<br/>client of JACK, systemd unit"]
    bridge["MIDI bridge of jackd<br/>-X seq, ALSA sequencer"]
    adapter["USB-MIDI adapter"]
    metronome["metronome in IN mode<br/>Arduino Uno shield"]
    gameboys["two Game Boys<br/>LSDJ in slave sync"]
    syncjack["sync jack<br/>one pulse per clock"]
    sclang <-->|tempo, timeline| session
    session <-->|timeline, start/stop| l2m
    sclang -->|FA, FC| bridge
    bridge -->|control port| l2m
    l2m -->|"clock port: F8, FA, FC"| bridge
    bridge --> adapter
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

- The metronome plays only after `FA`. On the Pi, a Start on the control port of link2midi, or
  another Link app with start/stop sync, starts the transport of the session.
- The thru sends the clock of link2midi back to the Pi. A program of the other direction must not
  listen to it while link2midi sends, or the clock goes around a loop. If the thru reaches the
  control port, link2midi gets its own `FA` and `FC` back. A second Start or Stop does nothing, so
  the echo changes nothing.
- At a start in OUT mode, the sync jack and the Game Boys get pulse 0 together with `FA`, and the
  first `F8` comes one clock later, with pulse 1. A receiver puts the start of the song on the
  first `F8` after `FA` ([protocol.md](protocol.md#midi-beat-clock)). A program of the other
  direction that follows this rule puts beat 0 one clock after the Game Boys: 20.8 ms late at
  120 BPM. Either the firmware sends `F8` together with `FA`, or that program puts beat 0 one
  clock before the first `F8`.
- Link takes a tempo from 20 to 999 BPM, so the session cannot follow the pot below 20 BPM.

## Control over MIDI

The control port reads three messages. Each command takes effect at its command time: the time of
its frame at the port, less the control latency.

- Start (`FA`) and Continue (`FB`) start the transport on the first bar line at least 300 ms
  (`kStartLead`) after the command time, by the rule of Enter. If the transport plays, they do
  nothing.
- Stop (`FC`) stops the transport at the command time. If that time is past, the devices get
  Stop at once. If the transport is stopped, Stop does nothing.
- link2midi ignores every other message, Clock (`F8`) included.

The control latency is an option, `--control-latency-ms`, 0 by default. With 0, a command takes
effect at its arrival, as Enter does. The developer measures the latency of each setup and sets
the option:

- It is the time from the moment of the Link timeline that a message belongs to, to its frame at
  the control port.
- For sclang, it is `MIDIOut.latency` less `LinkClock.latency`, plus the latency of the route to
  the port. `examples/sync.scd` gives `LinkClock` the latency `s.latency`, which equals the 0.2 s
  of `MIDIOut` by default. With these values, only the route remains.
- With the right value, the command time is the Link time of the beat at which sclang sent the
  message. sclang then knows the bar of a start when it sends Start, without `\linkStart`: the
  first bar line at least `~startLead` after that beat.
- The latency, plus `--offset-ms`, plus one period of JACK, must stay below 300 ms. With more, the
  clock of the start bar is already written when Start arrives. link2midi then starts one bar
  after the bar that sclang computed.

The output keeps `--offset-ms`. link2midi sends each message earlier by this time, to make up for
the delay from link2midi to the sound of the device. To align the device with the sound of sclang,
the developer records both together and sets the difference
([implementation.md](implementation.md#limits)).

Tempo has no command on the control port:

- MIDI 1.0 has no message that sets the tempo on a port. Set Tempo, `FF 51 03` and three bytes of
  microseconds per quarter note, exists only in Standard MIDI Files. On a port, `FF` is System
  Reset. The three bytes of the tempo can also hold a status byte: in `07 A1 20`, 120 BPM, `A1` is
  Polyphonic Key Pressure.
- MIDI 2.0 has a Set Tempo message in its Flex Data (`snd_ump_msg_set_tempo_t` of alsa-lib). A
  MIDI port of JACK carries the bytes of MIDI 1.0 only.
- sclang changes the tempo through Link: `LinkClock.tempo_` commits it to the session, and
  link2midi follows the tempo of the session.

## Facts that bear on the design

These facts come from the sources of RtMidi 6.1.0, RouteMIDI 1.0.2, JACK2 1.9.22, SuperCollider
3.14.1 and Link 4.1.1, and from the Pi, read on 2026-12-16.

- The JACK server of the Pi. `jackd.service` runs JACK2 1.9.22 with a period of 1024 frames at
  48 kHz, 21.3 ms (`-p1024 -n 3` in `/etc/default/jackd`). Its options have no `-X`, so the server
  has no MIDI bridge yet. `scsynth.service` needs the server. The server runs in the asynchronous
  mode of JACK2, its default: the `-S` of these options belongs to the ALSA backend, and selects
  samples of 16 bits.
- The JACK server of the Mac. The Homebrew service runs `jackd -X coremidi -d coreaudio`, at
  44.1 kHz with a period of 256 frames, 5.8 ms, in the asynchronous mode.
- `-X` names a MIDI bridge in two places. `-X seq` is an option of the ALSA backend, and goes after
  `-d alsa` (`JackAlsaDriver.cpp`). `-X coremidi` is an option of the server, and goes before `-d`
  (`Jackdmp.cpp`). The dummy backend has no MIDI bridge.
- RtMidi on JACK moves each message to the start of a period. `jackProcessOut` writes each waiting
  message at frame 0 of the next period (`jack_midi_event_reserve(buff, 0, space)`). On the Pi, a
  period is longer than the 20.8 ms between two clocks at 120 BPM. So some periods hold two clocks,
  and the two leave together. A client of libjack writes each message at its own frame.
- The MIDI bridges of JACK2 keep the frame of each message. `-X seq` (`linux/alsa/alsa_seqmidi.c`)
  puts each message on a queue of the ALSA sequencer, at the time of its frame plus one period
  after the cycle in which the bridge writes it (`snd_seq_ev_schedule_real`). The kernel of the Pi
  runs the queues on its high-resolution timer (`CONFIG_SND_SEQ_HRTIMER_DEFAULT=y`). `-X coremidi`
  (`macosx/coremidi/JackCoreMidiOutputPort.mm`) gives CoreMIDI a timestamp for each message, by the
  same rule.
- In the asynchronous mode, the server writes the output of a cycle during the next cycle
  (`ProcessAsync` of JACK2). So a message leaves the bridge two periods after the start of the
  cycle in which a client writes it: 42.7 ms on the Pi, 11.6 ms on the Mac. `-X coremidi` reports
  this delay as the playback latency of its ports: 512 frames on the Mac. `-X seq` reports no
  latency.
- `-X seq` reads one MIDI message from each event of JACK. It encodes the first message of the
  event (`snd_midi_event_encode`) and drops the rest of the bytes.
- JACK and Link read the same clock. On Linux, both read `CLOCK_MONOTONIC_RAW`: JACK through its
  default clock source (`JackLinuxTime.c`), and Link through `platforms/Config.hpp`. On macOS, both
  read `mach_absolute_time`, and on the Mac `jack_get_time` and Link agreed to the microsecond. The
  times of `jack_get_cycle_times` go to `beatAtTime` of Link as they are.
- The bridges give the ports of the devices numbers, in the order in which they find them.
  `-X seq` names them `system:midi_playback_N` and `system:midi_capture_N`, with the name of the
  ALSA client in two aliases. The aliases take the direction of the ALSA port: in the VM,
  `system:midi_playback_1` has the aliases `alsa_pcm:Midi-Through/midi_capture_1` and
  `Midi-Through:midi/capture_1`. `-X coremidi` names
  them `system_midi:playback_N` and `system_midi:capture_N`, with the name of the CoreMIDI endpoint
  in an alias, such as `coremidi:virtual1:in1`. JACK finds a port by its name or by an alias
  (`JackPort::NameEquals`).
- When a CoreMIDI device comes or goes, `-X coremidi` starts again, and restores the connections
  of the ports that still exist (`Restart` in `JackCoreMidiDriver.mm`). A port that goes away loses
  its connections, and gets a new number when it comes back.
- The cloud images of Debian 13, which the Debian template of Lima 2.3.1 uses, run a kernel with no
  sound: `config.cloud` of the Debian kernel leaves `CONFIG_SOUND` unset. The kernel of the generic
  images has the ALSA sequencer and `snd-aloop`, a loopback sound card. Its configuration does not
  set `CONFIG_SND_DUMMY`.
- RouteMIDI does not see a port of JACK. It is built on JUCE, which opens MIDI ports on Linux
  through the ALSA sequencer only (`juce_Midi_linux.cpp`).
- Homebrew installs only `jackd` of JACK2 1.9.22. `jack_connect` and `jack_lsp` are not on the
  Mac.
- sclang stamps each MIDI message with the time of the call plus `MIDIOut.latency`: `midiTime` in
  `SC_CoreMIDI.cpp`, and a relative time on an ALSA queue in `SC_AlsaMIDI.cpp`. On Linux, sclang
  sends MIDI through the ALSA sequencer.
- `LinkClock.tempo_` calls `setTempoAtBeat`, and `SetTempoAtBeat` of `SC_LinkClock.cpp` commits
  the tempo to the session. sclang has no call that starts or stops the transport.
- A systemd unit has no terminal, and its stdin is `/dev/null`. link2midi reads commands until the
  end of stdin, so under systemd it exits at once.
- The limits in `/etc/security/limits.d/`, such as the realtime priority of the `audio` group, come
  from PAM and apply to login sessions. A systemd unit does not get them. The library of JACK
  raises the process thread of each client to realtime priority from the client
  (`AcquireSelfRealTime` in `JackClient.cpp`). So the unit of link2midi sets `LimitRTPRIO=`, as
  `jackd.service` does.

## Open decisions

1. The MIDI bridge on the Pi. Proposal: `-X seq` after `-d alsa` in `/etc/default/jackd`. It is
   part of jackd, and it keeps the frame of each message. `a2jmidid` is the other choice, as a
   separate daemon. The change restarts jackd and scsynth.
2. A tempo command for programs that are not Link peers. Proposal: none in the first version.
   Later, if a program needs one, a System Exclusive message with the ID for non-commercial use,
   `F0 7D`, that carries the value of Set Tempo in bytes of 7 bits.
3. The other direction. A second mode of link2midi, or a second program on `link2midi-core`. It
   estimates tempo and phase from the arrival times of the clocks, and calls `setTempo`,
   `setIsPlaying` and `forceBeatAtTime` ([protocol.md](protocol.md#the-calls-of-the-library)).
