# Licensing

Chord Jam FM-1 is free software under the GNU General Public License, version 3 only (`GPL-3.0-only`, full text in
`LICENSE`). You may use, study, change and share it. If you give someone a firmware built from it, give them its
complete source under the same licence too.

It is [Dinghy](https://github.com/zvenson/dinghy) 0.6 by zvenson (commit in `UPSTREAM.txt`) with a new app,
`firmware/src/chordjam.c`. Dinghy stands on [Felucca](https://github.com/hugelton/Felucca) by Leo Kuroshita
(Hügelton Instruments) and [SLOOP](https://github.com/isod89/sloop-fm1) by isod89. The first two tables below are
Dinghy's own, kept as they came; "Chord Jam FM-1" after them is what this firmware adds.

## Who made what (the platform, from Dinghy)

| | |
| --- | --- |
| The platform: `firmware/hal/`, `firmware/loader/`, `crt0.S`, `app.ld`, `firmware/src/` (`usb.c`, `ota.c`, `recovery.c`, `lcd.c`, `gfx.c`, `libc.c`, `bootguard.h`, `uac_fir.h`), `tools/` | Copyright (C) 2026 Leo Kuroshita (@kurogedelic), Hügelton Instruments ([Felucca](https://github.com/hugelton/Felucca)), with the changes of [SLOOP](https://github.com/isod89/sloop-fm1) (isod89) |
| The SMK-37 board layer: `firmware/hal/smk_input.h`, `fm1_flash_map.h`, the SMK-37 parts of `fm1_cc.h`, `fm1_flash.h`, `fm1_lcd_hw.h`, `lcd.c`, `ota.c`, `bootguard.h`, `firmware/loader/`, `tools/fm1pkg_make.py`, `tools/fm1_install.py`, `tools/build.py`; `firmware/src/smk_wheel.h`; `tests/ota_test.c`, `ldr_test.c`, `install_test.py`, `smk_wheel_test.c`, `smk_pkg_test.py` | Copyright (C) 2026 M. Geisler (genkigenki/makkuro), from [genkigenki/sloop-fm1](https://github.com/genkigenki/sloop-fm1) branch `smk37` (the reference port of the [fm1-to-smk37](https://github.com/genkigenki/fm1-to-smk37) kit) |
| The TRS MIDI IN `firmware/src/midi_uart.c` | Felucca's, as sloopDX carries it, with the ring read by content from Felucca [Salt] 0.9-salt14 by ChanceTheMaker (found by keremimo) |
| The update loader's screen: `firmware/loader/ldr_screen.c`, `tests/ldr_screen_test.c` | Copyright (C) 2026 zvenson (from OberVave, the Firmware Hub's look); the idea, a loader that draws, its 5 x 7 letters and the order of things from [Skiff](https://github.com/illuminus5/skiff) by illuminus5, GPL-3.0 |
| From OberVave: the storage (blobs, slots), `LCD_IDLE`, the SMK-37 wiring of `platform.c`, `store.h`, the pad event queue in `smk_input.h`, `tests/smk_flash_test.c`, `tests/run_tests.sh`, the CI workflow | Copyright (C) 2026 zvenson |
| From OberVave (0.6): `firmware/src/kit_clock.h` (the MIDI clock lock), `kit_midi.h`, `kit_backup.h`, `kit_link.h`, `kit_mirror.h` and the mirror hooks in `lcd.c`, `MIDI_RT_HOOK` in `usb.c` and `midi_uart.c`; `tests/clock_sync_test.py`, `tests/backup_test.c` | Copyright (C) 2026 zvenson; the backup asked for by dmochen (zvenson/obervave#15) |
| The app `firmware/src/dinghy.c`, the wiring `platform.c`, the host mode `tests/`, the docs | zvenson |

## Third-party material

| What | Licence | Where |
| --- | --- | --- |
| The screen mirror: `firmware/src/screen_mirror/` (`screen_mirror.c`, `.h`), Copyright (c) 2026 Patrick F. Kellogg, for his [FM-1 Mirror](https://github.com/pfkellogg/fm1-mirror) app | MIT | `firmware/src/screen_mirror/LICENSE` |
| Terminus font 8x16 (ter-u16n), rendered into `firmware/gen/felucca_font.h` | SIL OFL 1.1 | `assets/fonts/Terminus-LICENSE.txt` |
| JieLi AC79 SDK: `uboot.boot`, `cfg_tool.bin`, `eq_cfg_hw.bin` are read from your SDK checkout at build time and placed in the package; no SDK files are in this tree | Apache-2.0 | <https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK> |

## Chord Jam FM-1

The app `firmware/src/chordjam.c` and its parts `firmware/src/cj_*.h`, its grooves and progressions
(`firmware/gen/cj_jam.h`), its pictures (`firmware/gen/cj_art.h`), the tools and tests written for it
(`tools/make_kit.py`, `make_waves.py`, `make_attacks.py`, `balance.py`, `tools/fmfit/`, `tests/band_check.py`,
`emu_proof.sh`, `emu_upgrade.sh`, `run_chordjam.sh`, `run_update_tests.sh`, `tests/scripts/cj_*.txt`) and this
documentation: Copyright (C) 2026 Winnie Gotmilk, GPL-3.0-only. Added material:

| What | Licence | Where |
| --- | --- | --- |
| Felucca-Engines by Leo Kuroshita, Hügelton Instruments: `firmware/engines/` (`felucca_engine.h`, `dsp.c`, `eng_analog.c`, `eng_wheel.c`, `eng_phase.c`, `eng_lofi.c`, `eng_trio.c`, unchanged) and their tables `firmware/gen/fe_tables.h` (made by its `tools/gen_engine_tables.py`) | MIT | `firmware/engines/LICENSE`, `firmware/engines/UPSTREAM.txt` |
| Felucca's FM6 core `firmware/felucca/fm6_core.c` (msfa, Dexed's core, ported by Felucca; unchanged), its tables `firmware/gen/cj_fm6_tables.h` and factory patches `firmware/gen/felucca_fm6.h` (its `tools/gen_tables.py`, `tools/gen_fm6_patches.py`), Copyright 2012 Google Inc., 2016-2025 Pascal Gauthier, 2026 Leo Kuroshita | Apache-2.0 (the core), GPL-3.0-only (the rest) | `firmware/felucca/fm6_core.c` header |
| Felucca's drum voices `firmware/felucca/drum_voice.c` (unchanged), its ROOM reverb (ported into `chordjam.c`), its BASS+ (`spk_bass` in `chordjam.c`, after Felucca's `fx.c`) and its envelope curves (`tools/gen_env.py`), Copyright (C) 2026 Leo Kuroshita, Hügelton Instruments | GPL-3.0-only | `firmware/felucca/LICENSE-GPL-3.0`, `firmware/felucca/UPSTREAM.txt` |
| The FM6 patches `firmware/gen/cj_fm6_patches.h`: our own, made by `tools/fmfit/` from Felucca's factory patches by fitting to reference notes of GeneralUser GS (S. Christian Collins); no sample data of it is in these patches | GPL-3.0-only | `tools/fmfit/` |
| The sampled instruments `firmware/gen/cj_waves.h`: short attacks and looped cycles (46 KB) of 12 instruments, from notes of **GeneralUser GS** rendered by `tools/fmfit/render.mjs`, cut and resampled by `tools/make_waves.py`; three more attacks in `firmware/gen/cj_attacks.h` (`tools/make_attacks.py`). Sample data of that soundfont, under the same terms and caveat as the kit below | GeneralUser GS License v2.0 | `tools/make_waves.py`, `tools/make_attacks.py` |
| The kit's sampled voices `firmware/gen/cj_kit.h`: 12 drum hits (60 KB) rendered from **GeneralUser GS** by S. Christian Collins (its standard kit), cut, resampled to 22,050 Hz and mu-law coded by `tools/make_kit.py`. This is sample data of that soundfont | GeneralUser GS License v2.0: free use, private or commercial, of the bank and its samples. Its author states that he cannot be fully certain where every sample came from (see the caveat below) | `tools/fmfit/kit_render.mjs`, `tools/make_kit.py` |
| Caveat (the lettering), rendered into `firmware/gen/cj_art.h` | SIL OFL 1.1 | `art/Caveat-OFL.txt` |
| The pictures in `firmware/gen/cj_art.h` (fruit characters, instrument icons, the paper and the island) and the grooves and progressions in `firmware/gen/cj_jam.h`: the author's own (they are Chord Jam's), kept as data in these two files, which the firmware is built from as they are | GPL-3.0-only | the two files |

## What the licence covers, and what it does not

- This firmware is under GPL-3.0-only because the platform it is built on is. Everything in this repository that is
  the author's own is given under that licence.
- The Chord Jam web app is a separate work by the same author. It is not in this repository and this licence does
  not cover it. What this firmware shares with it (the grooves and progressions in `cj_jam.h`, the pictures in
  `cj_art.h`, the logo) is given here under the GPL; the app itself and everything else of it are not.
- The name "Chord Jam" and the look of the app's artwork remain the author's. The GPL lets you use, change and
  share the code and the pictures in this repository under its terms; it gives no right to the name. A changed
  version should carry a name of its own.

## The logo

`assets/logo.svg` / `logo.png` are Chord Jam's icon, a jar of jam that sings: Copyright (C) Winnie Gotmilk, given
here under GPL-3.0-only as a picture; the name stays the author's (see above). Dinghy's logo (the designburg signet, all
rights reserved, not under the GPL) marks Dinghy itself and is not in this tree; `docs/DINGHY-README.md` is Dinghy's
README without it.

## Trademarks

"Felucca" and "Hügelton Instruments" are names of Hügelton Instruments; "M-VAVE", "FM-1", "SMK-37" and "MKE-P37"
belong to their owners. Neither Dinghy nor Chord Jam FM-1 is made or endorsed by them.

## The samples: GeneralUser GS, and a caveat

The firmware holds 12 short drum samples (`firmware/gen/cj_kit.h`), short attacks and loops of 12 instruments
(`cj_waves.h`) and three attacks (`cj_attacks.h`), about 100 KB in all, cut from notes of **GeneralUser GS** by
S. Christian Collins. No soundfont file is in this repository. The GeneralUser GS licence (v2.0) allows any use of the bank and its
samples, private or commercial, also in other works. Its author also writes that some samples came from other banks
freely available on the Internet and that he cannot be fully certain of their origin; Debian's legal list judged
that too uncertain for its archive. This firmware is shared with that caveat, and `fmhub.json` names the source. To
build without them, replace the three tables with material of known origin (`tools/make_kit.py`,
`tools/make_waves.py` and `tools/make_attacks.py` take any folder of WAVs); `CJ_KIT_SYNTH` and `CJ_WAVE_OFF` (host)
play the synthesised kit and the FM patches.
