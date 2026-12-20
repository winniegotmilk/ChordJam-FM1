// Reference notes from the GeneralUser GS soundfont, rendered by SpessaSynth.
import * as fs from "node:fs/promises";
import { SoundBankLoader, SpessaSynthProcessor, audioToWav } from "spessasynth_core";
const [sfPath, outDir, specPath] = process.argv.slice(2);
const spec = JSON.parse(await fs.readFile(specPath, "utf8"));
const sf = await fs.readFile(sfPath);
const bank = SoundBankLoader.fromArrayBuffer(sf.buffer);
const SR = 44100;
for (const r of spec) {
  for (const [note, vel] of r.notes) {
    const synth = new SpessaSynthProcessor(SR, { eventsEnabled: false, effectsEnabled: false });
    synth.soundBankManager.addSoundBank(bank, "main");
    await synth.processorInitialized;
    synth.programChange(0, r.program);
    synth.controllerChange(0, 91, 0); synth.controllerChange(0, 93, 0);   // no reverb, no chorus
    synth.controllerChange(0, 7, 127);
    const total = Math.ceil(SR * (r.hold + r.tail)), L = new Float32Array(total), Rr = new Float32Array(total);
    let n = 0; const B = 128;
    synth.noteOn(0, note, vel);
    while (n < total) {
      if (n >= SR * r.hold && n - B < SR * r.hold) synth.noteOff(0, note);
      const b = Math.min(B, total - n); synth.process(L, Rr, n, b); n += b;
    }
    await fs.writeFile(`${outDir}/${r.id}_${note}_${vel}.wav`, new Uint8Array(audioToWav([L, Rr], SR, { normalizeAudio: false })));
  }
  console.log("rendered", r.id);
}
