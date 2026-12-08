#!/usr/bin/env python3
"""Convert analyze.py's analysis.json (and mood.json) into the renderer's music track.

Format (one record per line):
    fps N                       curve sample rate
    c ENERGY TENSION DRIVE DENSITY BRIGHTNESS BASS VOCALS INTENSITY   curve sample
    k TIME STRENGTH             kick
    h TIME STRENGTH             hi-hat / snare hit
    d TIME                      main drop
    l TIME                      beat entry ("lift")

The other curves are normalized within the song, so they shape its dynamics.
INTENSITY is absolute: how vigorous the song is compared with other songs,
from Essentia's relaxed/aggressive mood models and the tempo. The renderer
scales the size of every reaction by it, so calm songs stay calm.
"""
import json
import pathlib
import sys

import numpy as np
import scipy.ndimage as ndi


def intensity_curve(analysis, mood, fps, n):
    if mood is None:
        return np.ones(n), None
    t = np.asarray(mood["t"])
    vigor = 0.5 * (1 - np.asarray(mood["relaxed"])) + 0.5 * np.asarray(mood["aggressive"])
    track = float(np.median(vigor))
    local = ndi.gaussian_filter1d(vigor, 6 / (t[1] - t[0]) if len(t) > 1 else 1, mode="nearest")
    local = np.interp(np.arange(n) / fps, t, local)
    beats = np.asarray(analysis["beats"])
    bpm = 60 / np.median(np.diff(beats)) if len(beats) > 2 else 110
    tempo = float(np.clip((bpm - 70) / 90, 0, 1))
    mood_v = 0.6 * track + 0.4 * local
    curve = np.clip(0.3 + 0.7 * (0.65 * mood_v + 0.35 * tempo), 0, 1)
    return curve, dict(vigor=track, bpm=float(bpm), tempo=tempo)


if len(sys.argv) != 3:
    sys.exit(__doc__ + "\nusage: export_music.py analysis.json music.txt")
src = pathlib.Path(sys.argv[1])
a = json.load(open(src))
mood_path = src.with_name("mood.json")
mood = json.load(open(mood_path)) if mood_path.exists() else None
c = a["curves"]
n = len(c["energy"])
intensity, info = intensity_curve(a, mood, c["fps"], n)
with open(sys.argv[2], "w") as out:
    out.write(f"fps {c['fps']}\n")
    for row in zip(c["energy"], c["tension"], c["drive"], c["density"], c["brightness"], c["bass"], c["vocals"], intensity):
        out.write("c " + " ".join(f"{v:.3f}" for v in row) + "\n")
    for k in a["kicks"]:
        out.write(f"k {k['t']:.3f} {k['strength']:.3f}\n")
    for h in a.get("hats", []):
        out.write(f"h {h['t']:.3f} {h['strength']:.3f}\n")
    for d in a["drops"]:
        out.write(f"d {d:.3f}\n")
    for d in a.get("lifts", []):
        out.write(f"l {d:.3f}\n")
print(f"{n} curve samples, {len(a['kicks'])} kicks, {len(a.get('hats', []))} hats, {len(a['drops'])} drops, "
      f"{len(a.get('lifts', []))} lifts -> {sys.argv[2]}")
if info:
    print(f"intensity {intensity.min():.2f}..{intensity.max():.2f} (median {np.median(intensity):.2f}); "
          f"mood vigor {info['vigor']:.2f}, {info['bpm']:.0f} BPM")
else:
    print("no mood.json: intensity 1 (reactions at full size)")
