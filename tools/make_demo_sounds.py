#!/usr/bin/env python3
"""Writes the demo's sounds (demo/sfx/*.wav), synthesised here so the repo carries no third-party audio.
Looping sounds carry a RIFF 'smpl' chunk, which Godot's WAV importer reads as the loop points."""
import math, os, struct, sys

RATE = 22050
OUT = os.path.join(os.path.dirname(__file__), "..", "demo", "sfx")


def write(name, samples, loop=False):
    pcm = b"".join(struct.pack("<h", max(-32767, min(32767, int(v * 32767)))) for v in samples)
    fmt = struct.pack("<HHIIHH", 1, 1, RATE, RATE * 2, 2, 16)
    chunks = b"fmt " + struct.pack("<I", len(fmt)) + fmt + b"data" + struct.pack("<I", len(pcm)) + pcm
    if loop:
        # smpl: manufacturer, product, period, unity note, pitch fraction, SMPTE fmt/offset, 1 loop, 0 extra
        smpl = struct.pack("<9I", 0, 0, 1000000000 // RATE, 60, 0, 0, 0, 1, 0)
        smpl += struct.pack("<6I", 0, 0, 0, len(samples) - 1, 0, 0)  # id, forward, start, end, fraction, count
        chunks += b"smpl" + struct.pack("<I", len(smpl)) + smpl
    data = b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks
    os.makedirs(OUT, exist_ok=True)
    open(os.path.join(OUT, name), "wb").write(data)


def note(f, t, dur):
    env = min(1.0, t / 0.01) * max(0.0, 1 - t / dur) ** 2
    return env * (0.6 * math.sin(2 * math.pi * f * t) + 0.25 * math.sin(4 * math.pi * f * t))


# click: short falling blip
write("click.wav", [0.8 * math.sin(2 * math.pi * (1400 - 6000 * i / RATE) * i / RATE) * (1 - i / (0.06 * RATE))
                    for i in range(int(0.06 * RATE))])

# music: a 4-bar arpeggio loop (A minor, F, C, G), 120 bpm eighth notes, plus a soft bass
chords = [(220.0, 261.6, 329.6), (174.6, 220.0, 261.6), (130.8, 164.8, 196.0), (196.0, 246.9, 293.7)]
step = 0.25
music = [0.0] * int(16 * 0.5 * RATE)
for bar, ch in enumerate(chords):
    for k in range(8):
        f = ch[[0, 1, 2, 1][k % 4]] * (2 if k >= 4 else 1)
        start = int((bar * 2 + k * step) * RATE)
        for i in range(int(step * RATE)):
            if start + i < len(music):
                music[start + i] += 0.35 * note(f, i / RATE, step)
    start = int(bar * 2 * RATE)
    for i in range(int(2 * RATE)):
        t = i / RATE
        music[start + i] += 0.25 * math.sin(2 * math.pi * ch[0] / 2 * t) * min(1, t / 0.02) * max(0, 1 - t / 2.2)
write("music.wav", music, loop=True)

# hum: low tone with a slow tremolo, 2 s loop (whole periods so the loop is seamless)
hum = [0.5 * math.sin(2 * math.pi * 110 * i / RATE) * (0.7 + 0.3 * math.sin(2 * math.pi * 2 * i / RATE))
       for i in range(2 * RATE)]
write("hum.wav", hum, loop=True)
print("wrote", sorted(os.listdir(OUT)))
