"""Print absolute (not per-track-normalized) features for calibration."""
import json, sys, pathlib
import numpy as np, librosa, scipy.signal as sig

SR, HOP = 44100, 441
for d in map(pathlib.Path, sys.argv[1:]):
    a = json.load(open(d / "analysis.json"))
    st = {k: librosa.load(d / "htdemucs/track" / f"{k}.wav", sr=SR, mono=True)[0] for k in ("drums", "bass", "other", "vocals")}
    mix = librosa.load(d / "track.wav", sr=SR, mono=True)[0]
    db = lambda y: librosa.amplitude_to_db(librosa.feature.rms(y=y, frame_length=2048, hop_length=HOP)[0], ref=1.0, top_db=None)
    mix_db, drums_db, bass_db = db(mix), db(st["drums"]), db(st["bass"])
    sos = sig.butter(4, 150, "lowpass", fs=SR, output="sos")
    kick_db = db(sig.sosfiltfilt(sos, st["drums"]))
    flux = librosa.onset.onset_strength(y=mix, sr=SR, hop_length=HOP)
    n = min(len(mix_db), len(drums_db))
    e = np.interp(np.arange(n) / 100, np.arange(len(a["curves"]["energy"])) / 25, a["curves"]["energy"])
    loud = e > np.percentile(e, 70)
    kicks = np.array([k["t"] for k in a["kicks"]]); hats = np.array([h["t"] for h in a["hats"]])
    loud_t = np.arange(n)[loud] / 100
    secs = loud.sum() / 100
    in_loud = lambda ts: sum(loud[min(int(t * 100), n - 1)] for t in ts)
    b = np.array(a["beats"]); bpm = 60 / np.median(np.diff(b))
    print(f"{d.name:20s} bpm(raw) {bpm:5.1f} | loud sections ({secs:.0f}s): mix {np.median(mix_db[:n][loud]):6.1f} dB, "
          f"drums {np.median(drums_db[:n][loud]):6.1f}, kick-band p90 {np.percentile(kick_db[:n][loud], 90):6.1f}, "
          f"bass {np.median(bass_db[:n][loud]):6.1f}, flux {np.median(flux[:n][loud]):.2f}, "
          f"kicks/s {in_loud(kicks) / secs:.2f}, hats/s {in_loud(hats) / secs:.2f} | whole: mix p95 {np.percentile(mix_db, 95):.1f}")
