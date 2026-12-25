"""Makes BD DPI's own short sounds (src/stage1.wav ... stage7.wav, off.wav).
Two quick rising notes; a higher stage sounds higher, so you can hear the
stage without looking. 16-bit mono, 44.1 kHz, about 0.18 s each."""
import math
import struct
import wave
from pathlib import Path

RATE = 44100
OUT = Path(__file__).resolve().parent.parent / "src"


def note(freq, ms, vol=0.32):
    n = int(RATE * ms / 1000)
    out = []
    for i in range(n):
        t = i / RATE
        # soft attack and a quick fade so it never clicks
        env = min(1.0, i / (RATE * 0.004)) * math.exp(-5.5 * i / n)
        s = math.sin(2 * math.pi * freq * t) + 0.25 * math.sin(2 * math.pi * freq * 2 * t)
        out.append(vol * env * s / 1.25)
    return out


def save(name, samples):
    with wave.open(str(OUT / name), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b"".join(struct.pack("<h", int(max(-1, min(1, s)) * 32767)) for s in samples))


# 800 1000 1200 1600 2200 3200 6400: older stages keep their notes
BASE = [523.25, 587.33, 622.25, 659.25, 698.46, 783.99, 1046.5]  # C5, D5, D#5, E5, F5, G5, C6
for i, f in enumerate(BASE, 1):
    save(f"stage{i}.wav", note(f, 80) + note(f * 1.5, 100))
save("off.wav", note(392.0, 90) + note(261.63, 110))  # falling: engine off
print("ok")
