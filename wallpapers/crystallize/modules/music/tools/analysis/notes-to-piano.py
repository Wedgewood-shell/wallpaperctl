#!/usr/bin/env python3
"""Play the sung notes of a music.txt (crystal-analyze output) on a piano.

    notes-to-piano.py music.txt out.mid [--from S] [--to S]

Cleans the CREPE notes (drops near-silent blips, fixes octave slips against
the surrounding notes, snaps to the song's key) and writes a standard MIDI
file; render it with e.g. fluidsynth and the FluidR3 GM soundfont.
"""
import argparse
import struct
import statistics

# Krumhansl-Kessler key profiles
MAJOR = [6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88]
MINOR = [6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17]
NAMES = "C C# D Eb E F F# G Ab A Bb B".split()


def load_notes(path):
    notes = []
    for line in open(path):
        f = line.split()
        if f and f[0] == "n":
            notes.append([float(f[1]), float(f[2]), float(f[3]), float(f[4])])
    return notes


def key_of(notes):
    hist = [0.0] * 12
    for t, d, m, v in notes:
        hist[round(m) % 12] += d
    best = None
    for tonic in range(12):
        for prof, mode in ((MAJOR, "major"), (MINOR, "minor")):
            p = [prof[(i - tonic) % 12] for i in range(12)]
            mh, mp = sum(hist) / 12, sum(p) / 12
            num = sum((h - mh) * (q - mp) for h, q in zip(hist, p))
            den = (sum((h - mh) ** 2 for h in hist) * sum((q - mp) ** 2 for q in p)) ** 0.5
            r = num / den if den else 0
            if best is None or r > best[0]:
                best = (r, tonic, mode)
    _, tonic, mode = best
    steps = [0, 2, 4, 5, 7, 9, 11] if mode == "major" else [0, 2, 3, 5, 7, 8, 10]
    return tonic, mode, {(tonic + s) % 12 for s in steps}


def clean(notes):
    notes = [n for n in notes if n[3] >= 0.12 and n[1] >= 0.1]
    # octave slips: compare with the median of the neighbouring notes
    for i, n in enumerate(notes):
        around = [x[2] for x in notes[max(0, i - 6):i + 7] if x is not n]
        if not around:
            continue
        med = statistics.median(around)
        while n[2] - med > 7.5:
            n[2] -= 12
        while med - n[2] > 7.5:
            n[2] += 12
    tonic, mode, scale = key_of(notes)
    for n in notes:
        k = round(n[2])
        if k % 12 not in scale:  # snap to the nearer scale tone
            k = k + 1 if n[2] >= k and (k + 1) % 12 in scale else k - 1 if (k - 1) % 12 in scale else k + 1
        n[2] = k
    return notes, f"{NAMES[tonic]} {mode}"


def vlq(x):
    out = [x & 0x7F]
    x >>= 7
    while x:
        out.append(0x80 | (x & 0x7F))
        x >>= 7
    return bytes(reversed(out))


def write_midi(path, notes, t0, bpm=120, ppq=480):
    tick = lambda s: round((s - t0) * bpm / 60 * ppq)
    ev = []
    for i, (t, d, m, v) in enumerate(notes):
        nxt = notes[i + 1][0] if i + 1 < len(notes) else t + d + 1
        end = min(t + d + 0.12, nxt) if nxt > t + d else t + d  # a little legato
        vel = int(46 + 70 * v)
        ev.append((tick(t), 1, bytes([0x90, int(m), vel])))
        ev.append((tick(end), 0, bytes([0x80, int(m), 0])))
    ev.sort(key=lambda e: (e[0], e[1]))
    trk = bytearray()
    trk += vlq(0) + b"\xff\x51\x03" + struct.pack(">I", 60_000_000 // bpm)[1:]
    trk += vlq(0) + bytes([0xC0, 0])  # acoustic grand piano
    last = 0
    for t, _, msg in ev:
        trk += vlq(max(0, t - last)) + msg
        last = max(last, t)
    trk += vlq(ppq) + b"\xff\x2f\x00"
    with open(path, "wb") as f:
        f.write(b"MThd" + struct.pack(">IHHH", 6, 0, 1, ppq))
        f.write(b"MTrk" + struct.pack(">I", len(trk)) + trk)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("music")
    ap.add_argument("out")
    ap.add_argument("--from", dest="start", type=float, default=0)
    ap.add_argument("--to", dest="end", type=float, default=1e9)
    a = ap.parse_args()
    notes, key = clean(load_notes(a.music))
    notes = [n for n in notes if a.start <= n[0] < a.end]
    write_midi(a.out, notes, a.start)
    lo, hi = min(n[2] for n in notes), max(n[2] for n in notes)
    print(f"{len(notes)} notes in {key}, MIDI {lo:.0f}-{hi:.0f}, {a.start:.1f}-{min(a.end, notes[-1][0] + notes[-1][1]):.1f} s")


if __name__ == "__main__":
    main()
