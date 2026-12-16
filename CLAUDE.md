# link2midi

An Ableton Link peer for macOS that sends MIDI beat clock through CoreMIDI. README.md covers the
build, the use and the checks. docs/protocol.md covers Link and MIDI beat clock, and
docs/implementation.md covers the design, the measurements and the limits. docs/roadmap.md covers
the next goals and the open decisions: a systemd service on a Raspberry Pi 5, as a client of JACK.

## Build and test

- Clone with `--recurse-submodules`. After a plain clone, run
  `git submodule update --init --recursive`.
- `cmake --preset dev` configures `build/`, which clangd reads. Configure before the first edit of
  a session: clangd keeps a wrong command for a file that it opened before
  `build/compile_commands.json` existed.
- `cmake --build --preset dev` builds, and `ctest --preset dev` runs the unit tests and the lints
  of each file.
- `cmake --workflow --preset gate` runs every check in `build-gate/`. The pre-push hook runs it.
  The configure takes clang-format and clang-tidy from the Qt Creator of `QT_ROOT_DIR`. If they
  are not from LLVM 22, the configure fails.
- `cmake --preset release` and `cmake --build --preset release` build the programs for use with
  devices.
- `limactl shell link2midi cmake --workflow --preset linux` builds and runs the unit tests on
  Linux, in the Lima VM of `vm/lima.yaml`. The "Linux" section of README.md creates the VM.
- The unit tests do not reach CoreMIDI or the network. For a change to `src/main.cpp` or to the
  timing, run clockprobe, link2midi and sclang together, as the "Measure" section of README.md
  describes.

## Layout

- `src/clock-scheduler.*`: `ClockScheduler`, which turns a `SessionState` into timed MIDI events,
  `ClockTiming`, and `kStartLead`. It does no I/O.
- `src/options.*`: `Options::parse` and `parseTempo`.
- `src/main.cpp`: CoreMIDI, the clock thread and the commands on stdin.
- `tests/`: `link2midi-tests`, with Catch 2 from `external/link/third_party/catch`.
  `copies-test.cpp` checks the constants that sclang copies from the C++ code.
- `tools/`: `clockprobe.cpp` and `linkclock-test.scd`, the measuring tools.
- `examples/sync.scd`: sclang in the session of link2midi.
- `external/link`: the Link submodule at the tag `Link-4.1.1`, with asio.
- `vm/lima.yaml`: a Lima VM of Debian 13 for arm64, with `jackd`, its MIDI bridge `-X seq` and the
  ALSA sequencer.

## Conventions

- Each target calls `link2midi_checks`. Each `.scd` file is in the list of `link2midi_lint_sclang`.
- New logic of the clock goes into `ClockScheduler`, with a test that drives it through `advance`.
- The `startLead` of the two `.scd` files copies `kStartLead`, and the `probePort` of
  `linkclock-test.scd` copies `kOscPort` of clockprobe. A change to one copy goes to the others:
  `tests/copies-test.cpp` fails until they agree.
- The C++ references of the `project-setup` skill of nick-rules state the reason of each setting.
  README.md states the settings of this project. The `clean-code` skill holds the design rules.
- A comment states a fact that the code cannot. Rationale goes in `docs/`.
