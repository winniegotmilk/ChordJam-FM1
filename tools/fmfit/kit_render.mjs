// SPDX-License-Identifier: GPL-3.0-only
// The kit's sampled voices: each drum of the GeneralUser GS soundfont (its standard kit), rendered
// by SpessaSynth: one hit a file, dry, mono.   node tools/kit_render.mjs sf2 out_dir
import * as fs from "node:fs/promises";
import { SoundBankLoader, SpessaSynthProcessor, audioToWav } from "spessasynth_core";
const [sfPath, outDir] = process.argv.slice(2);
const sf = await fs.readFile(sfPath), bank = SoundBankLoader.fromArrayBuffer(sf.buffer), SR = 44100;
const HITS = { kick: 36, snare: 38, clap: 39, hat: 42, hat_open: 46, tom: 45, tom_hi: 50, tom_lo: 43, rim: 37, cowbell: 56, crash: 49, ride: 51, conga: 60, shaker: 70, clave: 75 };
for (const [name, note] of Object.entries(HITS)) for (const vel of [70, 112]) {
  const synth = new SpessaSynthProcessor(SR, { eventsEnabled: false, effectsEnabled: false });
  synth.soundBankManager.addSoundBank(bank, "main");
  await synth.processorInitialized;
  synth.controllerChange(9, 91, 0); synth.controllerChange(9, 93, 0); synth.controllerChange(9, 7, 127); synth.controllerChange(9, 10, 64);
  const total = SR * 3, L = new Float32Array(total), R = new Float32Array(total);
  synth.noteOn(9, note, vel);
  for (let n = 0; n < total; n += 128) { if (n >= SR * .1 && n - 128 < SR * .1) synth.noteOff(9, note); synth.process(L, R, n, Math.min(128, total - n)); }
  for (let i = 0; i < total; i++) L[i] = (L[i] + R[i]) / 2;
  await fs.writeFile(`${outDir}/${name}_${vel}.wav`, new Uint8Array(audioToWav([L], SR, { normalizeAudio: false })));
}
console.log("rendered", Object.keys(HITS).length, "drums");
