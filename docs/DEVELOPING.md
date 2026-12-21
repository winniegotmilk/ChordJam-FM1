# Chord Jam FM-1: how it is built, how it works, how it was tested

For people who want to build it, change it or check it. Players: the [README](../README.md).

Chord Jam FM-1 is [Dinghy](https://github.com/zvenson/dinghy) 0.6 (commit in `UPSTREAM.txt`) with one new app,
`firmware/src/chordjam.c`, and its parts `firmware/src/cj_*.h`. The platform (`platform.c`, `usb.c`, `ota.c`, the
loader, `tools/build.py`) is Dinghy's: [DINGHY-README.md](DINGHY-README.md), [API.md](API.md), [RULES.md](RULES.md).
Rules of the chip: integers only, no float, no 64-bit division (`cj_div.h`).

## Build

```sh
tools/get_toolchain.sh                      # JieLi's toolchain into ~/.jieli (from pkgman.jieliapp.com)
git clone --depth 1 --branch AC79NN_SDK_V1.2.1_2023-12-13 https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK.git ~/fw-AC79_AIoT_SDK
./build.sh --release 0.1.1                  # -> build/chordjam-0.1.1.fwsc, identity FM-1_251
```

- Three files of the SDK go into the package (`uboot.boot`, `cfg_tool.bin`, `cfg/eq_cfg_hw.bin`); a sparse checkout
  of `cpu/wl82/tools` is enough. `build.sh` reads `JIELI_TOOLCHAIN` and `AC79_SDK` if they are elsewhere.
- The toolchain is Linux x86-64. Elsewhere `tools/build.py` runs it in Docker (on an Apple Silicon Mac: Colima with
  Rosetta, `colima start --vm-type vz --vz-rosetta`; `colima stop` when done).
- Python 3 with Pillow.
- The version is one digit each (`0.1.1`) and shows on the start screen. The identity is fixed in `tools/build.py`
  (`BOARD_PREFIX`): `FM-1_251` for every version, a number no other firmware on the Firmware Hub used when it was
  chosen. The update loader answers `ota-FM-1_900` whatever the identity is, which is what the hub and
  `tools/fm1_install.py` look for to resume a cut-off update.
- The build stops if Dinghy's checks fail: image size (581,564 B), RAM (96 KiB of .data + .bss), no calls from RAM
  code into flash, register access only in `hal/`.
- On GitHub, a tag `v0.1.1` builds, signs and publishes the release (`.github/workflows/release.yml`, the hub's
  shared `zvenson/fm1-build`). Not run yet at the time of writing.

## Install from a computer

```sh
python3 -m venv ~/.fm1venv && ~/.fm1venv/bin/pip install mido python-rtmidi
~/.fm1venv/bin/python tools/fm1_install.py build/chordjam-0.1.1.fwsc
```

It shows the package, asks before it writes, and checks the identity the FM-1 answers with afterwards. An FM-1 left
in update mode by a cut-off install is found and finished.

## Test

```sh
tests/run_chordjam.sh                       # host: build/host/demo.wav and the screens (tests/scripts/cj_demo.txt)
python3 tests/band_check.py                 # host: all 96 progressions: every genre plays, the tune sings, in key
tests/run_update_tests.sh build/chordjam-0.1.1.fwsc   # Dinghy's update-path tests on the package
FM1_EMU_DIR=... FM1_CHIPTEST=... tests/emu_proof.sh   # fm1-chiptest on both chips, emulator screens, audio time
FM1_EMU_DIR=... tests/emu_upgrade.sh OLD.fwsc NEW.fwsc   # one package's settings and patterns under another
python3 tools/balance.py A.wav B.wav        # loudness and octave bands of two recordings
```

- The emulator is [fm1-emu](https://github.com/joakimeriksson/fm1-emu) 0.5.1 (joakimeriksson), with
  [fm1-chiptest](https://github.com/kidbee85-beep/fm1-chiptest) 1.0.0.
- Host mode on macOS needed one fix in `tests/host.c` (the `.pool` section name). `HOST_STORE=file` keeps the
  settings between host runs. Host switches: `CJ_EVLOG` (every note the band plays), `CJ_TRACE`, `CJ_KIT_SYNTH`,
  `CJ_WAVE_OFF`.
- The other scripts in `tests/scripts/cj_*.txt` play a song, the genres, the feel dials, endless mode, the pages and
  the pattern pages: `tests/run_chordjam.sh tests/scripts/cj_song.txt`.
- The samples: `tools/fmfit/render.mjs` and `kit_render.mjs` render reference notes of GeneralUser GS with
  SpessaSynth (the soundfont itself is not in this repository), `tools/make_kit.py`, `make_waves.py` and
  `make_attacks.py` cut them into `firmware/gen/cj_kit.h`, `cj_waves.h` and `cj_attacks.h`.
- `firmware/gen/cj_jam.h` (the grooves and progressions) and `firmware/gen/cj_art.h` (the pictures and the Caveat
  glyphs) are data files. They were made with tools that are not in this repository; the firmware is built from
  the two files as they are. A groove is a list of events, one 32-bit word each (the format is in the file's first
  lines); a picture is a palette and its pixels.

## Before a release: on a real FM-1

The Firmware Hub lists only what was tried on a real FM-1 with the very file of the release:

1. Install it from the official V15, and from another custom firmware. Both end with Chord Jam running and the hub
   naming it after Connect.
2. Leave it again: with Chord Jam running, install another firmware from the hub.
3. USB: the FM-1 shows as a MIDI device (named Felucca) and the hub reads `FM-1_251`.
4. (Dinghy's list also has: unplug once during Writing, plug in again, install again. Not done for this firmware
   on a real FM-1: see "A cut-off update" below for what was simulated instead.)
5. Settings and patterns saved before a restart are still there.

## Results for 0.1.1

On the author's computer, in host mode and emulation; the last row on a real FM-1.

| | Result |
| --- | --- |
| Build (`./build.sh --release 0.1.1`) | Dinghy's checks all ok. Image 407,400 B of 581,564; RAM 58,896 B of 98,304; identity FM-1_251 ([test-results/build.txt](test-results/build.txt); sha256 of the package in [test-results/SHA256.txt](test-results/SHA256.txt)). |
| Band check (`tests/band_check.py`) | PASS over all 96 progressions (920 bars): in each of the 12 genres drums, bass, chords and the band's own tune sound; of the tune's 1,675 notes none is outside the bar's chord and the key, none a half step from a chord tone the key does not have; of 4,324 bass notes 51 walk in from a half step below and none is elsewhere outside the chord and the key ([test-results/band-check.txt](test-results/band-check.txt)). |
| Host recordings | The song, the 12 genres, the feel dials, endless for 5 minutes, the tune on a looping island, the pages: no sample at full scale in any of them. |
| Update path (`tests/run_update_tests.sh`) | Dinghy's M-UPGRADE entry, loader screen, loader install over another app and installer tests: all pass on this package ([test-results/update-tests.txt](test-results/update-tests.txt)). |
| A cut-off update (`tests/ldr_test.c`, in the update tests) | The update loader's code against a simulated flash, this package over another app: the power cut half way through each of its 1,480 flash operations (a half-erased sector, a half-written page), and the cable pulled at 24 points. Every time the first 16 KiB were untouched, the update record stayed until the app area was whole, and a second session finished with the app area equal to the package. **On a computer only**: the emulator does not run the loader, and no real FM-1 was unplugged. Whether the FM-1's start code starts the loader again after a real power loss rests on the platform, not on a test here. |
| fm1-chiptest | **ALL PASS**: boot, save and reboot on p25q80 and uc25hq80; nothing is written at boot ([test-results/emulator.txt](test-results/emulator.txt)). |
| Audio time (emulator, UC25HQ80) | The heaviest case found (the whole band busier and louder, endless, a held chord, two melody notes, a pattern page open): 30.4 % of the processor in the audio interrupt, worst block 2,236 us of 5,805 ([the GLOBAL page](test-results/emulator-global-page.png), "d"). Funk with FEEL louder and busier: 31.9 %. |
| Another firmware's data in the store (`tests/emu_upgrade.sh`) | With settings and patterns saved by a build that marks them differently, 0.1.1 boots on both chips with its own defaults and "the groove's" patterns, and writes nothing until the first save. |
| On a real FM-1 (one unit, UC25HQ80, stock bootloader; `tools/fm1_install.py`, the release file itself, sha256 as in SHA256.txt) | Seven installs, each ended without an error and the unit then answered with the expected identity: another firmware -> 0.1.1 (`FM-1_251`); 0.1.1 -> another firmware built on this platform; that firmware -> 0.1.1; 0.1.1 -> Felucca 1.8.5 (`FM-1_918`, Felucca on the screen); Felucca 1.8.5 -> 0.1.1; 0.1.1 -> the official V15 with the hub's **Back to official V15** button (the hub reported the official firmware on the unit, which answered `FM-1_015`); V15 -> 0.1.1. **Not tried**: a P25Q80 unit; a cut-off update (simulated only, above); installing Chord Jam with the hub's web installer (its installs were made with the command-line installer; only the way to V15 used the hub). After the installs the author played it on this unit and reports that it works there; that is a player's judgement, not a measured test. |

## The store

Settings: one sector at 0xFC000 (Felucca's globals area) under the magic "CJF1" (`STORE_MAGIC` in `chordjam.c`,
before `platform.c` is included), with a version inside (`SET_VER`). Patterns: blob 0 at 0xF4000, same magic.
Nothing is written at boot. Another firmware's data there has another magic or length and is left alone until the
first save, which overwrites that sector. The main store of the Felucca family (0x97000 to 0xF3FFF) is never
written.

## How the band works

**The grooves.** `firmware/gen/cj_jam.h` holds 36 four-four grooves, three for each of 12 genres, four or eight bars
each, as events on the clock's ticks (24 a beat, so triplets are exact): drums and percussion on 13 kit lanes, bass,
comping, pad and a top line, with velocities, lengths, fill marks, anticipations, phrase dynamics and swing. Each
groove names its own band (chord sound, bass, pad, lead, kit) and balance. With them come 96 chord progressions,
eight per genre; a progression fills the island (1 to 8 chords).

**Sections.** An island is played as a song. Roles (intro, verse, lift, chorus, bridge, break) decide who plays and
how loud: a bridge rests the hats, an intro leaves out embellishments, a lift grows into the chorus.

**Fills.** Into a new section the drums play one of a few fills by the genre's kind (a kit, swing, a machine roll,
a beat that stops, toms), with a crash on the one, and the bass walks in from a half step below. The FEEL page's
fills dial sets how often.

**The tune.** In the chorus and the break, and in some verses and lifts, the band plays a tune of its own
(`mel_make` in `chordjam.c`): a rhythm cell and a contour picked from the section's seed, so the same section sings
the same motif again. Bars 1 and 3 of four are the motif, bar 2 an answer, bar 4 a close. Strong notes land on the
chord, the others walk the scale; one that would rub against a chord tone from outside the key takes the chord's tone. It rests for two bars whenever you play the melody yourself, and with BAND > tune
set to "the groove's hooks" the groove's written top line plays instead.

**Feel dials.** Per player: soft to loud scales the velocities and brings in or drops ghost notes; simple to busy
thins the written part to its main beats or adds pushes, pickups and octave answers.

**Humanize.** A note of the band starts a few milliseconds late, by chance and by the dial, and a little louder or
softer; the drums wander least. A guitar's chords are strummed, down on the beat and up off it. At 0 everything is
on the grid.

**Endless.** A director picks the next section from a form (verse, lift, chorus, bridge ...), and by the variety
setting new chords from the genre's progressions, another groove of the genre, another instrument for one part, a
drift of tempo, reverb and delay, a trip to a neighbouring genre (4) or anywhere (5). Stopping gives the jam back
as it was.

**Sounds.** Chords, pad, bass and melody are Felucca's engines (analog, wheel, phase, lofi, trio) and its FM6 core
with patches fitted to sampled reference notes (`tools/fmfit/`); twelve instruments play a short sampled attack and
a looped cycle instead (`cj_wave.h`, `cj_waves.h`). The drums are Felucca's drum voices, or 12 sampled hits on
Felucca's own kit (`cj_kit.h`). Then Felucca's ROOM reverb, a delay, a bus compressor, a limiter, two shelves and
the speaker setting.

**The screen.** A 240 x 240 back buffer drawn as a sketchbook page: the chord's fruit (seven characters, one per
scale degree, each in four moods), the island with a small fruit per slot, the band's instruments, a boat that sails
while the band plays. The lettering is Caveat.

**Timing.** The band runs in the audio interrupt from the clock's ticks (`kit_clock.h`), locked to a MIDI clock if
one comes in. The main loop draws, reads the panel and saves.
