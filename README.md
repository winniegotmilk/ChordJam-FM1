<p align="center"><img src="assets/logo.svg" width="96" alt="Chord Jam: a jar of jam that sings"></p>

# Chord Jam FM-1

**A fun test of Chord Jam on the M-VAVE FM-1, for people who want something else on their FM-1.** Pick a genre and
a small band plays an island of chords as a song: verse, lift, chorus, bridge, with drums that fill into each new
section, a bass that walks into the next chord and a little tune on top. The screen shows the chord now, its numeral
and the next one, drawn as fruit in a sketchbook. Play chords that stay in the key and a melody that cannot leave
the scale, roll new progressions, write your own patterns step by step, or let it run by itself.

<p align="center"><img src="docs/card.png" width="240" alt="The jam screen: the chord's fruit, the island of four chords, the band's instruments"></p>

It is built on [Dinghy](https://github.com/zvenson/dinghy) by zvenson, which stands on
[Felucca](https://github.com/hugelton/Felucca) by Leo Kuroshita (Hügelton Instruments) and
[SLOOP](https://github.com/isod89/sloop-fm1) by isod89; most of the synthesis is Felucca's. See [Credits](#credits).

<p align="center"><img src="docs/screens/tour.png" width="820" alt="Four screens: the band playing a bossa, a melody over it, endless mode, a drum pattern page"></p>

**Hello!** I made this for fun, to see how far a little jam band could go on the FM-1, and it turned out to be a
nice thing to noodle with. If you try it, I would love to hear what you played, what made you smile and
what got in your way: this repository's [issues](https://github.com/winniegotmilk/ChordJam-FM1/issues) are open for
all of it. Have fun!

> **Beta (0.1.x).** A hobby project, shared as it is. It works and it is not finished: expect rough edges.

## Your first minute

The pictures are the firmware's own screens, drawn on a computer by the same code that runs on the FM-1.

<table>
<tr>
<td width="33%" valign="top"><img src="docs/screens/01-start.png" width="240" alt="Start screen"><br><b>1. Switch it on.</b> The start screen shows the version, then the jam screen opens: pop in C major, the band waiting.</td>
<td width="33%" valign="top"><img src="docs/screens/03-band-bossa.png" width="240" alt="The band playing a bossa"><br><b>2. Pick a genre and start the band.</b> Turn <b>PRESETS</b> (the big knob) to a genre, press <b>PLAY</b>. The big letter is the chord now, the strip below is the island of chords, one fruit for each.</td>
<td width="33%" valign="top"><img src="docs/screens/04-chord-key.png" width="240" alt="A chord key takes over"><br><b>3. Play chords.</b> The lower keys are the chords of the key. Hold one and the band follows you; let go and it returns to the island. With the band stopped, a chord key starts it for as long as you hold.</td>
</tr>
<tr>
<td valign="top"><img src="docs/screens/05-melody.png" width="240" alt="A melody on the upper keys"><br><b>4. Play a melody.</b> The upper keys are the scale, so every note fits. <b>OCT- / OCT+</b> move it; while a key is down, KNOB 1 bends the note and KNOB 2 adds vibrato.</td>
<td valign="top"><img src="docs/screens/06-dice.png" width="240" alt="The dice rolled another progression"><br><b>5. Roll a progression.</b> <b>EDIT</b> is the dice: another set of chords from the genre. ALGORITHM walks through all eight, one by one.</td>
<td valign="top"><img src="docs/screens/07-endless.png" width="240" alt="Endless mode"><br><b>6. Let it run.</b> <b>SEQ</b> is endless mode: the band goes on by itself with new chords and grooves. SEQ again gives your jam back.</td>
</tr>
<tr>
<td valign="top"><img src="docs/screens/02-map.png" width="240" alt="The map of the panel"><br><b>Lost?</b> <b>HOME</b> on the jam screen shows this map of the panel. Any button closes it.</td>
<td valign="top"><img src="docs/screens/08-sound-page.png" width="240" alt="The sound page"><br><b>Change the band.</b> <b>ENV</b> opens the sounds, FX the effects, LFO the mix, GLO the feel. The four knobs set the four rows.</td>
<td valign="top"><img src="docs/screens/09-pattern-page.png" width="240" alt="A drum pattern page"><br><b>Write your own beat.</b> <b>ARP</b> opens the pattern pages: the 16 lower keys are the steps of the bar, a tap writes or clears one.</td>
</tr>
</table>

Then try KNOB 3 on the jam screen (the genre's other grooves, each with its own band), KNOB 4 for the tempo and
SELECT for the key. Everything else is in [Controls](#controls).

## What is in it

- **12 genres** (pop, rock, ballad, funk, hip hop, bossa, reggae, house, disco, jazz, country, blues), three grooves
  each, every groove with its own band and tempo, and eight chord progressions per genre.
- **Songs from one island**: intro, verse, lift, chorus, bridge and break decide who plays and how loud. Drum fills
  lead into a new section and the bass walks in; in the chorus the band plays a short tune made from the chords.
- **Endless mode**: the band goes on by itself with new chords, grooves, keys and moods, as far from your jam as
  you allow.
- **Chord keys and melody keys**: the lower keys are the chords of the key with five colours, the upper keys are
  the scale. Nothing you play is out of key.
- **Feel dials** per player (soft to loud, simple to busy, how often the drums fill), a humanize dial, and
  **pattern pages**: a step grid for drums, bass and chords.
- **Sounds**: Felucca's synth engines and FM6 (DX7-style), a sampled kit, twelve sampled instruments, reverb,
  delay, a master stage and a setting for the FM-1's own speaker.
- MIDI clock in, a MIDI channel, MIDI in to the melody, USB audio out.

## Install

**0.1.1 is a beta.** It has run on a computer, in emulation of both flash chips, and on one real FM-1
(a UC25HQ80 unit), where it was installed over two other firmwares, among them Felucca 1.8.5, replaced again by
Felucca and by another firmware, and played: it works there. The way to the official firmware and back was made
too: from Chord Jam to the official V15 with the hub's button, and from V15 to Chord Jam again. Not tried: a Puya
P25Q80 unit, and a cut-off update on a real FM-1. Have the way back ready (below).

1. Download `chordjam-0.1.1.fwsc` from this repository's
   [Releases](https://github.com/winniegotmilk/ChordJam-FM1/releases).
2. Connect the FM-1 by USB and switch it on.
3. On a computer: `python3 tools/fm1_install.py chordjam-0.1.1.fwsc` (it needs `mido` and `python-rtmidi`, shows
   the package and asks before it writes). Do not unplug while it writes. The FM-1 restarts into Chord Jam; the
   start screen shows the version.

It is built for both flash chips: the first units' Puya P25Q80 (0x856014) and the UC25HQ80 (0xB36014) of units sold
since autumn 2026. The package answers as `FM-1_251`; over USB the FM-1 shows as a MIDI device named Felucca, as Dinghy
and Felucca do.

**If an update is cut off** (cable pulled, power lost): the update loader writes only the app area. It never
writes the first 16 KiB of the flash, where the FM-1's start code lives, and it keeps its "update pending" mark
until the whole app is written and checked. So at the next switch-on the FM-1 should start the loader again
(UPDATE MODE on the screen) and a second install finishes the job. This was tested on a computer only: the
loader's own code against a simulated flash, with the power cut at each of its 1,480 flash operations and the cable
pulled at 24 points, each followed by a second install that completed. It has not been tried on a real FM-1, and
that the FM-1's start code restarts the loader after a real power loss is taken from how the platform (Dinghy,
Felucca) works, not shown here; neither is the case of a start-code check on a damaged loader. The OCT- rescue
below does not cover this case: it is part of the app, so it needs an app that still starts. Do not unplug while it
writes.

## Leaving it again

- **Another firmware**: install it from the hub as usual. Chord Jam starts the next package's update loader.
- **Back to the official firmware**: on the hub, **Back to official V15** in the Official firmware box.
- **If Chord Jam hangs or crashes at the start**: hold **OCT-** while you switch it on. It then waits for an update
  over USB, and the hub can install any firmware or V15. After two crashes at the start it goes there by itself.
  This rescue is part of the app, so it needs the app to be whole (see "If an update is cut off" above).

## What it saves, and what that overwrites

Chord Jam saves its settings in one flash sector at 0xFC000 and your patterns in one at 0xF4000, both marked as its
own ("CJF1"). It does not read other firmwares' projects, patches or samples, and it does not touch their main store
(0x97000 to 0xF3FFF). The settings sector is where Felucca keeps its global settings, and other firmwares may use
these two sectors as well: after a visit to Chord Jam they can start with those settings reset. **Back up what you
care about in the other firmware first.** Coming back, Chord Jam starts fresh if another firmware has written there.

## Controls

On the jam screen, **HOME** shows a handwritten map of the panel.

| | |
| --- | --- |
| **Lower keys F3..E4** | **Chords, always.** White keys: the chords of the key (I ii iii IV V vi vii). A black key held with one colours it (F#3 7th, G#3 sus4, A#3 9th, C#4 major/minor swapped, D#4 sus2); a black key alone plays a chord the key borrows (in major: bIII, iv, bVI, bVII, III7). With the band stopped, a chord key **starts the band on that chord for as long as it is down**; with the band playing it takes the island over. GLO > KEYS sets: the band or just the chord; the change at once or on the bar (press ahead, it takes over at the bar line); while pressed or it stays (the same key again lets go). The key whose chord sounds is lit. |
| **Upper keys F4..G5** | **The melody, always**: each of the 15 keys is the next note of the scale, so nothing is out of key; they all glow, and the notes of the chord sounding are lit. **OCT- / OCT+** move it. While a melody key is down, **KNOB 1 bends the pitch** (up to two half steps either way; it springs back) and **KNOB 2 sets a vibrato**. GLO > KEYS: the melody plain, sliding into each note, with a third under it in the scale, or both. MIDI in plays it too. |
| **PLAY** | The band starts / stops (follows a MIDI clock if one comes in). |
| **PRESETS** (big knob) | **Genre** (12). Sets its first groove with that groove's own band and tempo, and picks one of the genre's progressions. |
| **EDIT** | **Dice**: another progression from the genre. |
| **SEQ** | **Endless** on/off: the band goes on by itself from the jam as it is. GLO > BAND sets the variety (1 steady .. 5 everything). Stop, or SEQ again, gives the jam back. |
| **ALGORITHM** | Browse the genre's progressions one by one (8 per genre). |
| **SELECT** | The key (C..B). **SEL**: the mode (major, minor, dorian, mixolydian). |
| **KNOB 1..4** | On the jam screen: chord pattern (the groove's, or held / strum / arpeggios / broken), bass pattern (the groove's, root, root 5th, walk), **the genre's grooves one by one, each with its own band**, tempo. On a page: its four rows (the number in the circle). |
| **ENV** | **SOUND** page: chords (34 sounds), pad (8 or off), bass (9), drum kit (9); again for **SOUND 2**: melody (26), humanize, ring (how long the comping's chords sound on). |
| **FX** | **EFFECTS** page: reverb, room size, delay, delay time; again for **MASTER**: squash (the bus compressor), low end, top end, **speaker**: bass+ (the FM-1's own speaker: the bass an octave up, the band where the speaker begins lifted, the sub's harmonics added) or flat (headphones, a line out). |
| **LFO** | **MIX** page: chords, pad, bass, drums (0 = off); again for **MIX 2**: melody, tune (the band's own tune and the groove's hooks). A mixer of fruits shows the levels. |
| **GLO** | **FEEL**: player (the whole band, drums, bass, chords), soft - loud, simple - busy, fills, with the band's orb. Again for **BAND**: arrange (a song / the loop as written), endless variety, tune (off / the groove's hooks / the band's own), section length in rounds. Again for **KEYS** (see the keys above). Again for **GLOBAL**: MIDI in channel, swing, click, and the engine's worst audio time. |
| **HOME** | Back to the jam screen (a page button pressed again does the same). On the jam screen: **the map** of the panel, handwritten; any button closes it. |
| **ARP** | **Pattern pages**: drums, then bass, then chords, then back. The 16 lower keys are the 16ths of the bar shown: a tap writes or clears a step on the row in hand. KNOB 1 the row (which drum, which note of the chord, which voicing), KNOB 2 the level (soft, medium, loud), KNOB 3 the length (drums: the step in hand), KNOB 4 the bar. Upper keys: 17-20 bar 1-4, 24 this bar into the next, 25 into all four, 26 clear the bar, 27 back to the groove's own. ARP is lit while a pattern of yours plays. |
| **REC** | Write the island yourself: each chord key fills the next slot. SELECT moves the pen, PRESETS sets how many slots (1..8). HOME or REC = done. |
| **SAVE** | Save now (settings and your patterns). It also saves by itself once the band has been stopped for a few seconds. Endless never saves where it wandered, only your jam. |

**Sounds.** Chords: tine ep, soft ep, organ, jazz organ, rock organ, soft pad, strings, pwm strings, phase strings,
dx pad, brass, dx brass, sine keys, synth pluck, nylon, guitar, marimba, bell, chip choir, 8-bit, warm pad, dx organ, fm ep,
clav, vibes, steel gtr, fm strings, fm choir, tubular bell, piano, crunch gtr, clean gtr, muted gtr, harp. Pad: off, soft
pad, strings, dx pad, phase strings, choir, flute organ, fm strings, fm choir. Bass: fm bass, sub bass, square bass, acid,
fat bass, wave bass, finger bass, synth bass, upright bass. Melody: twelve synth leads, and nylon, steel gtr,
vibes, marimba, tine ep, clav, fm strings, organ, trumpet, sax, clean gtr, crunch gtr, piano, harp. Drum kits: felucca,
80, 10, 66, 55, 77, deep, tight, perc; every kit has 13 lanes (ride, crash, conga, shaker and clave are Felucca's
voices too).

## Status and limits

- Beta. 0.1.1 was run on a computer (host mode), in emulation on both flash chips, and installed and played on one
  real FM-1; the tests
  and their results, and what was not tried, are in [docs/DEVELOPING.md](docs/DEVELOPING.md).
- FM-1 only. Dinghy's SMK-37 layer is in the tree, but Chord Jam has not been built or tried for the SMK-37.
- Four-four only.
- The speaker setting (MASTER: bass+) was set from a model of a small speaker, not measured on the real one.
- Dinghy's sync page, VIBE LINK, FM-1 Mirror and backup are not wired into this app.

## Build it yourself

```sh
tools/get_toolchain.sh        # JieLi's toolchain, once
./build.sh --release 0.1.1    # -> build/chordjam-0.1.1.fwsc
tests/run_chordjam.sh         # on your computer: the screens as PNG and the band as a WAV
```

The device build needs three files of JieLi's AC79 SDK and, off Linux x86-64, Docker. All of it and the tests:
[docs/DEVELOPING.md](docs/DEVELOPING.md). The platform under the app is described in
[docs/DINGHY-README.md](docs/DINGHY-README.md), [docs/API.md](docs/API.md) and [docs/RULES.md](docs/RULES.md).

## Credits

- **[Dinghy](https://github.com/zvenson/dinghy)** by zvenson: the platform (updater, USB rescue, MIDI, storage, the
  host mode and its tests), with parts from his OberVave. Chord Jam FM-1 is Dinghy 0.6 with a new app.
- **[Felucca](https://github.com/hugelton/Felucca)** and **[Felucca-Engines](https://github.com/hugelton/Felucca-Engines)**
  by Leo Kuroshita, Hügelton Instruments: the hardware layer and update loader under Dinghy, the synth engines, the
  FM6 core (msfa, from Dexed: Google, Pascal Gauthier), the drum voices, the ROOM reverb and BASS+.
- **[SLOOP](https://github.com/isod89/sloop-fm1)** by isod89, and genkigenki's SMK-37 board layer.
- illuminus5 (Skiff: the loader that draws), ChanceTheMaker and keremimo (the TRS MIDI ring), Patrick F. Kellogg
  (FM-1 Mirror), dmochen (the backup).
- **GeneralUser GS** by S. Christian Collins: the soundfont the sampled drums, instruments and attacks are cut from,
  and the reference the FM patches were fitted to.
- Terminus (the platform's font) and Caveat (the handwriting), both SIL OFL 1.1. JieLi's AC79 SDK (three files in
  the package, Apache-2.0).
- The [FM-1 Firmware Hub](https://thefirmwarehub.com), which installs all of these.

Who made which file, and every licence: [LICENSING.md](LICENSING.md).

## Licence, and the name

This firmware is free software under GPL-3.0-only ([LICENSE](LICENSE)), as the platform it is built on requires:
use it, study it, change it, share it under the same licence.

The Chord Jam web app is a separate work by the same author. It is not in this repository and this licence does not
cover it. The name "Chord Jam" and the look of the app's artwork remain the author's; the GPL gives you the code and
the pictures in this repository under its terms, not a right to the name. If you share a changed version, please
give it a name of its own.

The samples come from GeneralUser GS under its own licence, with a caveat about their origin that
[LICENSING.md](LICENSING.md) spells out. "M-VAVE" and "FM-1" belong to their owner; this firmware is not made or
endorsed by M-VAVE.
