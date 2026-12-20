#!/usr/bin/env python3
"""Measure a WAV: peak, samples at full scale, RMS per second (silence shows as 0), DC offset."""
import math, struct, sys, wave
w = wave.open(sys.argv[1])
n, ch, fs = w.getnframes(), w.getnchannels(), w.getframerate()
d = struct.unpack('<%dh' % (n * ch), w.readframes(n))
pk = max(abs(x) for x in d)
clip = sum(1 for x in d if abs(x) >= 32767)
near = sum(1 for x in d if abs(x) >= 31000)
dc = sum(d) / len(d)
sec = [int(math.sqrt(sum(x * x for x in d[i * fs * ch:(i + 1) * fs * ch]) / (fs * ch))) for i in range(n // fs)]
print(f"{sys.argv[1]}: {n / fs:.1f} s, peak {pk} ({20 * math.log10(max(pk, 1) / 32768):.1f} dBFS), {clip} samples at full scale, "
      f"{near} above 31000, DC {dc:.1f}")
print("RMS per second:", sec)
print("silent seconds (RMS < 30):", [i for i, r in enumerate(sec) if r < 30])
