# link2midi

link2midi is an [Ableton Link](https://www.ableton.com/link/) peer that sends MIDI beat clock. A
synth or a drum machine that follows MIDI clock then plays in time and in phase with every Link app
on the local network. Two programs send it: `link2midi` to the MIDI destinations of the Mac through
CoreMIDI, and `link2midi-jack` to a MIDI port of [JACK](https://jackaudio.org), on the Mac and on
Linux. SuperCollider joins the same session through `LinkClock`, and its patterns land on the same
bar lines as the MIDI devices.

```mermaid
flowchart TB
    session["Link session<br/>UDP multicast 224.76.78.75:20808, loopback included"]
    others["Other Link apps<br/>on the local network"]
    l2m["link2midi<br/>Link 4.1.1 peer<br/>clock k at timeAtBeat(k / 24)<br/>sent 20 ms ahead"]
    sclang["sclang<br/>LinkClock, Link 3.0.6<br/>patterns with quant: 4<br/>clock ahead by s.latency"]
    coremidi["CoreMIDI<br/>delivers each event at its timestamp"]
    scsynth["scsynth<br/>plays each bundle at its timestamp"]
    devices["Synths and drum machines"]
    audio["Audio output"]
    session <-->|timeline, start/stop| l2m
    session <-->|timeline, start/stop| sclang
    session <--> others
    l2m -->|timestamped clock| coremidi -->|F8, FA, FC| devices
    sclang -->|OSC bundles| scsynth --> audio
```

[docs/protocol.md](docs/protocol.md) explains Link, its network protocol and MIDI beat clock.
[docs/implementation.md](docs/implementation.md) explains how link2midi turns one into the other,
what was measured, and the limits.

[docs/roadmap.md](docs/roadmap.md) states the next goals: link2midi-jack as a systemd service on a
Raspberry Pi 5, Start and Stop over MIDI, and later the other direction, from MIDI clock to Link.
The CoreMIDI program stays, for tests on the Mac.

## Requirements

- macOS with Xcode. The build and the measurements used macOS 26.6 and Apple clang 21.
- CMake 3.28 or newer, and Ninja.
- JACK2 and pkgconf, which the build needs for link2midi-jack. On the Mac, install them from
  Homebrew (`brew install jack pkgconf`). The build used JACK 1.9.22 and pkgconf 3.0.1.
  link2midi-jack needs a running JACK server with a MIDI bridge, as "JACK on the Mac" describes.
- For SuperCollider: SuperCollider 3.14.
- For the Linux VM of development: [Lima](https://github.com/lima-vm/lima) and QEMU, from Homebrew
  (`brew install lima qemu`). The VM used Lima 2.3.1 and QEMU 11.1.4.
- For the checks of development only: clang-format and clang-tidy from LLVM 22, and
  [sclang-lint](https://github.com/nicmell/sclang-lint). The configure takes the LLVM tools from
  the Qt Creator of the Qt install that `QT_ROOT_DIR` names, such as
  `/opt/qt/Qt Creator.app/Contents/Resources/libexec/clang/bin`.

## Build

Clone with the submodules. Link and its copy of asio are git submodules.

```sh
git clone --recurse-submodules https://github.com/nicmell/Link2Midi.git
cd Link2Midi
```

In a clone without them, run `git submodule update --init --recursive`.

Build the optimized programs into `build-release/`:

```sh
cmake --preset release
cmake --build --preset release
```

The build writes `build-release/link2midi`, `build-release/link2midi-jack` and
`build-release/clockprobe`.

## JACK on the Mac

On the Mac, run the JACK server in the synchronous mode, with `-S` before the driver:

```sh
jackd -S -X coremidi -d coreaudio
```

The service of Homebrew, `brew services start jack`, runs `jackd -X coremidi -d coreaudio`, in
the asynchronous mode. In that mode the bridge `-X coremidi` loses or repeats a few clocks
([docs/implementation.md](docs/implementation.md#the-midi-bridges-of-jack)). To start the server
at login in the synchronous mode, stop the service of Homebrew and load a copy of it with `-S`:

```sh
brew services stop jack
cp /opt/homebrew/opt/jack/homebrew.mxcl.jack.plist ~/Library/LaunchAgents/local.jackd.plist
plutil -replace Label -string local.jackd ~/Library/LaunchAgents/local.jackd.plist
plutil -insert ProgramArguments.1 -string -S ~/Library/LaunchAgents/local.jackd.plist
launchctl bootstrap gui/$(id -u) ~/Library/LaunchAgents/local.jackd.plist
```

`launchctl bootout gui/$(id -u)/local.jackd` stops it.

When a CoreMIDI device comes or goes, the bridge starts again, and a device that stays connected
loses the messages of a few cycles. Plug in and unplug devices while the transport is stopped.

## Use

List the MIDI destinations of the Mac:

```sh
./build-release/link2midi --list
```

Send the clock to each destination whose name contains a text, without regard to case:

```sh
./build-release/link2midi --dest "Digitakt" --bpm 120
```

`link2midi-jack` writes the clock to its port `link2midi:clock_out` of JACK. List the MIDI inputs
of JACK, with their aliases:

```sh
./build-release/link2midi-jack --list
```

On the Mac, `-X coremidi` shows each CoreMIDI destination as a port such as
`system_midi:playback_1`, with the name of the destination in an alias such as
`coremidi:Digitakt:in1`. `--dest` selects the ports whose name or alias contains the text:

```sh
./build-release/link2midi-jack --dest "Digitakt" --bpm 120
```

link2midi-jack connects `clock_out` to each selected port at the start, and again when a selected
port registers, for example when a device comes back. Without `--dest` or `--all`, it connects
nothing, and another program can connect `clock_out`.

| Option | Default | Effect |
|---|---|---|
| `--list` | | Prints the destinations, with `->` before the selected ones, and exits. |
| `--dest NAME` | none | Selects the destinations whose name contains `NAME`. link2midi-jack also looks in the aliases of a port. Repeat it for more names. |
| `--all` | | Selects every destination. For link2midi-jack, every MIDI input of the other clients of JACK. |
| `--bpm BPM` | 120 | Tempo of a new session, from 20 to 999. An existing session keeps its tempo. |
| `--quantum BEATS` | 4 | Beats per bar. It must equal the quantum of the other peers, and a bar must hold a whole number of clocks (beats × 24). |
| `--lookahead-ms MS` | 20 | link2midi only. How far ahead the clocks go to CoreMIDI. Above 0, at most 1000. |
| `--offset-ms MS` | 0 | Sends every message earlier by this time, to make up for a slow device. From -1000 to 1000. |

While link2midi or link2midi-jack runs, it reads commands on stdin:

| Command | Effect |
|---|---|
| Enter | Starts the transport of the session on the first bar line at least 300 ms away, or stops it at once. |
| `+` or `-` | Raises or lowers the tempo by 1 BPM. |
| a number | Sets the tempo, from 20 to 999 BPM. |
| `q`, or Ctrl+D | Sends Stop to the devices that play, and exits. |

Ctrl+C exits without Stop. On a wrong option, both programs exit with 2. link2midi exits with 1 if
CoreMIDI fails or no destination is selected. link2midi-jack exits with 1 if no JACK server
answers, if the clocks of JACK and Link disagree by more than 1 ms, or if the server went away. On
`q`, link2midi-jack waits until the bridge takes the Stop, for 1 s at most. Then it prints the
number of MIDI messages that its port refused, if there are any.

For another app on the same Mac, turn on an IAC bus in Audio MIDI Setup. Then select the bus as
the destination.

## SuperCollider

[examples/sync.scd](examples/sync.scd) boots the server and joins the session of link2midi with a
`LinkClock`. A metronome plays on every beat, in phase with the bar lines of the session. A second
part plays while the transport of link2midi plays. Run the block in the SuperCollider IDE, or:

```sh
/Applications/SuperCollider.app/Contents/MacOS/sclang examples/sync.scd
```

The quantum of the script must equal `--quantum`. Its `~startLead` must equal the 300 ms of
link2midi. The test `link2midi and the sclang scripts start on the same bar line` checks this.
[docs/implementation.md](docs/implementation.md#supercollider) explains why.

[examples/tempo.scd](examples/tempo.scd) joins the session in the same way, with a click on every
beat and a higher click on the bar line. It prints the peers, the tempo, and each start and stop
of the transport. Run its block in the SuperCollider IDE, then call its functions there:

| Function | Effect |
|---|---|
| `~bpm.(140)` | Sets the tempo of the session. Link keeps it from 20 to 999 BPM. |
| `~nudge.(1)` or `~nudge.(-1)` | Raises or lowers the tempo by 1 BPM. |
| `~end.()` | Stops the click and leaves the session. Cmd+. does the same. |

A `LinkClock` of sclang 3.14 gets the start and the stop of the transport, but it cannot start or
stop it. Press Enter in link2midi or link2midi-jack for that. Each change of tempo from sclang
prints twice, because `TempoClock.tempo_` and the callback of Link both report it.

To see the tempo on the metronome, put the metronome in IN mode, and run link2midi-jack on the Pi
with the USB-MIDI adapter as its destination. On the Pi, the `linux-release` preset builds
link2midi-jack into `build-linux-release/`. In the folder of the repository, run:

```sh
./build-linux-release/link2midi-jack --dest USB-MIDI --offset-ms 43
```

`--offset-ms 43` makes up for the two periods of 1024 frames at 48 kHz that `-X seq` adds to each
message ([implementation.md](docs/implementation.md#the-midi-bridges-of-jack)). link2midi-jack
prints `peers: 1` when sclang joins, if the network lets the multicast of Link through. While the
transport plays, the display shows the tempo of each beat. While it is stopped, the display shows
`---`. [roadmap.md](docs/roadmap.md#the-metronome) states how the display measures the tempo.

## Measure

`clockprobe` is a third Link peer. It creates the virtual MIDI destination "Link Probe", and
listens for OSC on 127.0.0.1:57999. It prints how far each message lands from its own Link grid.
The messages are the MIDI clock, Start and Stop, and the OSC messages of
[tools/linkclock-test.scd](tools/linkclock-test.scd). It enables Link after a delay, so that
link2midi founds the session.

Start the three programs in this order, each in its own terminal:

```sh
./build-release/clockprobe 40 3
```

```sh
./build-release/link2midi --dest "Link Probe" --bpm 120
```

```sh
/Applications/SuperCollider.app/Contents/MacOS/sclang tools/linkclock-test.scd
```

`clockprobe 40 3` runs for 40 seconds and enables Link after 3. Press Enter in link2midi to start
and stop the transport. When it exits, clockprobe prints its statistics. It reports MIDI Start
2 ms before the bar line, because Start goes 2 ms before the clock of the bar.

To measure link2midi-jack, run it in place of link2midi, with the JACK server of "JACK on the
Mac". The bridge shows "Link Probe" to JACK as a port:

```sh
./build-release/link2midi-jack --dest "Link Probe" --bpm 120
```

With a server in the asynchronous mode, clockprobe reports a few clocks one period of JACK early.
The bridge sends each of them twice, early and then on time
([docs/implementation.md](docs/implementation.md#the-midi-bridges-of-jack)).

## Development

```sh
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

The `dev` preset builds into `build/`, where clangd finds `compile_commands.json`. Configure
before the first edit: clangd keeps a wrong command for a file that it opened before
`build/compile_commands.json` existed.

`cmake --workflow --preset gate` runs every check in `build-gate/`: AddressSanitizer, UBSan and
hardened libc++, clang-tidy in the build, the unit tests, clang-format of each C++ file,
`sclang-lint` of each `.scd` file, and `clang-tidy --verify-config`. The first configure of a clone
sets `core.hooksPath` to `.githooks/`, whose pre-push hook runs the gate.

### Linux

[vm/lima.yaml](vm/lima.yaml) defines a Lima VM of Debian 13 for arm64, the release of Raspberry Pi
OS on the Pi. The VM runs `jackd` as a systemd service, with the MIDI bridge `-X seq` of the Pi
and the loopback card `snd-aloop` in place of a sound card. apt reads a snapshot of Debian at a
fixed date. Create the VM from the folder of the repository, which the VM mounts at the same path:

```sh
limactl create --name link2midi --mount-only "$PWD:w" vm/lima.yaml
limactl start link2midi
limactl restart link2midi
```

The restart puts the shells of the VM in the group `audio`, which gives a client of JACK its
realtime priority. Before the restart, the shells keep the groups of the first SSH connection of
Lima, which opens before the provision script adds the group.

Build and run the unit tests in `build-linux/`, with AddressSanitizer, LeakSanitizer and UBSan:

```sh
limactl shell link2midi cmake --workflow --preset linux
```

The `linux-release` preset builds the optimized programs into `build-linux-release/`. The lints
run only in the gate on the Mac, where every C++ file of the project builds.

In the VM, link2midi-jack can send the clock to "Midi Through", a port of the ALSA sequencer that
passes on what it receives. `aseqdump` prints each message that comes out. Run each command in its
own terminal:

```sh
limactl shell link2midi aseqdump -p "Midi Through"
```

```sh
limactl shell link2midi ./build-linux/link2midi-jack --dest Midi-Through
```

The checks follow the `project-setup` skill of nick-rules, whose C++ reference gives the reason of
each setting. These settings are this project's own:

- `misc-include-cleaner.IgnoreHeaders` names the headers of CoreMIDI, CoreFoundation and the
  POSIX parts of the SDK, the internal headers of libc++, and `catch.hpp`. For the Apple
  frameworks, the check asked for internal headers such as `MIDIServices.h`, and reported the
  umbrella header that Apple documents as unused. For the chrono literals it asked for libc++'s
  `__chrono/duration.h`. All 40 findings on `main.cpp` and `clockprobe.cpp` were of these kinds.
- `tests/.clang-tidy` turns off `bugprone-chained-comparison`, because each `CHECK` and `REQUIRE`
  of Catch expands to `Decomposer() <= a == b`: 21 findings, one for each assertion. It turns off
  `bugprone-unchecked-optional-access`, because the check does not see that a failed
  `REQUIRE(x.has_value())` ends the test case.
- `bugprone-unused-return-value.AllowCastToVoid` is on: the code ignores a result with
  `static_cast<void>` and a comment that gives the reason.
- `bugprone-unused-return-value.CheckedFunctions` adds the functions of JACK that report an error
  in their result, such as `jack_connect` and `jack_activate`. The headers of JACK mark no result
  as one to use.
- The gate builds with 4 jobs, because clang-tidy takes up to 0.9 GB for each file with the
  headers of Link and asio. On a Mac with 10 cores, the gate builds from clean in 18 s.
- `CMAKE_CXX_SCAN_FOR_MODULES` is off. For C++23 sources, CMake scans for modules with
  `clang-scan-deps`, which the `clang` package of Debian does not install. The project has no
  modules.
- The `linux` preset builds with 3 jobs. In the VM, one compile with AddressSanitizer took up to
  0.89 GB, and the VM has 3.4 GB free with `jackd` running. With 3 jobs on its 4 cores, the VM
  builds from clean in 8 s.

| Folder | Content |
|---|---|
| `src/` | `ClockScheduler`, `ClockTiming` and `Window` in `clock-scheduler.*`, `Options` in `options.*`, the commands on stdin and the start of the session in `session.*`, and the frames of a cycle of JACK in `jack-cycle.*`. `main.cpp` is link2midi, with CoreMIDI and the clock thread. `jack-main.cpp` is link2midi-jack, with the client of JACK. |
| `tests/` | `link2midi-tests`, with Catch. `allocation-count.*` counts the allocations of a thread. |
| `tools/` | `clockprobe.cpp` and `linkclock-test.scd`, the measuring tools. |
| `examples/` | `sync.scd`, sclang in the session of link2midi, and `tempo.scd`, which also sets its tempo. |
| `external/link` | The Link submodule at the tag `Link-4.1.1`. |
| `vm/` | `lima.yaml`, the Lima VM of Debian 13 with JACK and the ALSA sequencer. |

## Dependencies

| Dependency | Folder | License |
|---|---|---|
| [Ableton Link](https://github.com/Ableton/link) 4.1.1 | `external/link` | GPL-2.0-or-later, or a commercial license from Ableton |
| [asio](https://think-async.com/Asio/) 1.38.2, bundled with Link | `external/link/modules/asio-standalone` | BSL-1.0 |
| [Catch](https://github.com/catchorg/Catch2) 2.13.10, bundled with Link, for the tests only | `external/link/third_party/catch` | BSL-1.0 |
| [JACK2](https://jackaudio.org) 1.9.22, its library `libjack`, for link2midi-jack | Homebrew on the Mac, apt on Linux | LGPL-2.1-or-later |

## License

link2midi is free software under the GNU General Public License, version 2 or any later version.
[LICENSE.md](LICENSE.md) holds the text of version 2. Link, which link2midi compiles in, has the
same license.
