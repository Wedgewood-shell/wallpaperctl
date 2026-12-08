#!/usr/bin/env python3
"""Offline music analysis for driving the wallpaper animation.

Combines:
  * Beat This! (CPJKU, ISMIR 2024)  - beats and downbeats
  * Demucs (htdemucs)               - drums / bass / other / vocals stems
  * librosa                         - energy, onset and spectral curves

and derives animation-oriented descriptors: per-kick strength, energy,
tension (build-ups), drops, breakdowns and tempo/density. Writes a JSON
timeline, a plot, and a "sonified" check track (original audio with clicks
on detected kicks and a sweep at each detected drop).

usage: analyze.py TRACK OUT_DIR
"""

import json
import pathlib
import subprocess
import sys

import librosa
import numpy as np
import scipy.ndimage as ndi
import scipy.signal as sig
import soundfile as sf

SR = 44100
HOP = 441              # 100 frames per second
FPS = SR / HOP


def log(*a):
    print(*a, flush=True)


def decode(track, out):
    wav = out / "track.wav"
    if not wav.exists():
        subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", "-i", str(track),
                        "-map", "0:a:0", "-ac", "2", "-ar", str(SR), str(wav)], check=True)
    return wav


def beats_and_downbeats(wav):
    from beat_this.inference import File2Beats
    f2b = File2Beats(checkpoint_path="final0", device="cpu", dbn=False)
    beats, downbeats = f2b(str(wav))
    return np.asarray(beats, float), np.asarray(downbeats, float)


def separate(wav, out):
    stems_dir = out / "htdemucs" / wav.stem
    if not (stems_dir / "drums.wav").exists():
        subprocess.run([sys.executable, "-m", "demucs", "-n", "htdemucs", "-d", "cpu",
                        "-o", str(out), str(wav)], check=True)
    stems = {}
    for name in ("drums", "bass", "other", "vocals"):
        y, sr = librosa.load(stems_dir / f"{name}.wav", sr=SR, mono=True)
        stems[name] = y
    return stems


def rms_db(y, n_fft=2048):
    r = librosa.feature.rms(y=y, frame_length=n_fft, hop_length=HOP, center=True)[0]
    return librosa.amplitude_to_db(r, ref=1.0, top_db=None)


def band(y, lo, hi, order=4):
    sos = sig.butter(order, [lo, hi] if lo else hi, btype="bandpass" if lo else "lowpass", fs=SR, output="sos")
    return sig.sosfiltfilt(sos, y)


def norm01(x, lo_pct=5, hi_pct=98):
    lo, hi = np.percentile(x, lo_pct), np.percentile(x, hi_pct)
    return np.clip((x - lo) / max(hi - lo, 1e-9), 0, 1)


def fit(x, n):
    return x[:n] if len(x) >= n else np.pad(x, (0, n - len(x)), mode="edge")


def smooth(x, seconds):
    return ndi.gaussian_filter1d(x, max(seconds * FPS, 0.5), mode="nearest")


def analyze(track, out):
    out.mkdir(parents=True, exist_ok=True)
    wav = decode(track, out)
    mix, _ = librosa.load(wav, sr=SR, mono=True)
    n = int(np.ceil(len(mix) / HOP)) + 1
    t = np.arange(n) / FPS
    duration = len(mix) / SR

    log("mood (Essentia MusiCNN: relaxed / aggressive / arousal)...")
    subprocess.run([sys.executable, str(pathlib.Path(__file__).with_name("mood.py")), str(wav), str(out / "mood.json")],
                   check=True, stderr=subprocess.DEVNULL)
    log("beats/downbeats (Beat This!)...")
    beats, downbeats = beats_and_downbeats(wav)
    log(f"  {len(beats)} beats, {len(downbeats)} downbeats")
    log("stems (Demucs htdemucs)...")
    stems = separate(wav, out)

    log("features...")
    loud = fit(rms_db(mix), n)
    stem_db = {k: fit(rms_db(v), n) for k, v in stems.items()}
    # Kick: low band of the drum stem only (no bass guitar/synth bleed).
    kick_sig = band(stems["drums"], 0, 150)
    kick_env = fit(librosa.onset.onset_strength(y=kick_sig, sr=SR, hop_length=HOP, n_mels=32,
                                                fmax=300, aggregate=np.median), n)
    # Snare/hats: the rest of the drum stem; rolls in build-ups raise onset density.
    top_sig = band(stems["drums"], 180, 12000)
    top_env = fit(librosa.onset.onset_strength(y=top_sig, sr=SR, hop_length=HOP), n)
    # Risers/sweeps usually live in "other" and climb in brightness.
    centroid = fit(librosa.feature.spectral_centroid(y=stems["other"], sr=SR, hop_length=HOP)[0], n)

    # ---------------------------------------------------------- kicks
    peaks, props = sig.find_peaks(kick_env, height=np.percentile(kick_env, 75),
                                  distance=int(0.2 * FPS), prominence=np.percentile(kick_env, 60))
    kick_t = peaks / FPS
    kick_raw = kick_env[peaks]
    # Strength combines the transient and the drum-stem's low-band loudness at the hit.
    low_db = fit(rms_db(kick_sig, 1024), n)
    kick_level = low_db[np.minimum(peaks + 2, n - 1)]
    strength = 0.5 * norm01(kick_raw, 0, 99) + 0.5 * norm01(kick_level, 5, 99) if len(peaks) else np.array([])
    # Snap kicks to the beat grid when close: animation wants them on the beat.
    on_beat = []
    for kt in kick_t:
        j = np.argmin(np.abs(beats - kt)) if len(beats) else 0
        on_beat.append(bool(len(beats) and abs(beats[j] - kt) < 0.07))

    # ---------------------------------------------------------- curves
    energy = norm01(smooth(0.45 * norm01(loud) + 0.3 * norm01(stem_db["drums"]) + 0.25 * norm01(stem_db["bass"]), 0.5))
    drive = norm01(smooth(np.maximum(stem_db["drums"], stem_db["bass"]), 0.25))  # "is the groove on"
    density = smooth(top_env, 1.0)                                                # rhythmic busyness
    # Hi-hat / snare hits (for the middle ring's pulses).
    hat_peaks, _ = sig.find_peaks(top_env, height=np.percentile(top_env, 80), distance=int(0.09 * FPS))
    hat_t = hat_peaks / FPS
    hat_strength = norm01(top_env[hat_peaks], 0, 99) if len(hat_peaks) else np.array([])
    bright = norm01(smooth(centroid, 0.75))

    # ---------------------------------------------------------- bars
    bar_starts = downbeats if len(downbeats) > 2 else beats[::4]
    bar_starts = np.append(bar_starts, duration)
    bars = []
    for i in range(len(bar_starts) - 1):
        a, b = int(bar_starts[i] * FPS), max(int(bar_starts[i + 1] * FPS), int(bar_starts[i] * FPS) + 1)
        nk = int(np.sum((kick_t >= bar_starts[i]) & (kick_t < bar_starts[i + 1])))
        bars.append(dict(start=float(bar_starts[i]), end=float(bar_starts[i + 1]),
                         energy=float(energy[a:b].mean()), drive=float(drive[a:b].mean()),
                         density=float(density[a:b].mean()), bright=float(bright[a:b].mean()),
                         bass=float(stem_db["bass"][a:b].mean()), drums=float(stem_db["drums"][a:b].mean()),
                         vocals=float(stem_db["vocals"][a:b].mean()), kicks=nk))
    E = np.array([b["energy"] for b in bars])
    D = np.array([b["drive"] for b in bars])
    dens = norm01(np.array([b["density"] for b in bars]), 0, 100)
    br = np.array([b["bright"] for b in bars])

    # ---------------------------------------------------------- drops
    # A drop: bar-level energy/drive jumps up after lower bars, on a phrase
    # boundary, and stays up. Score each bar boundary.
    drops = []
    for i in range(2, len(bars) - 2):
        before = max(E[max(0, i - 4):i].mean(), 1e-3)
        after = E[i:i + 4].mean()
        jump = after - before
        drive_jump = D[i:i + 2].mean() - D[max(0, i - 2):i].mean()
        if jump > 0.18 and drive_jump > 0.15 and after > 0.55:
            drops.append((i, float(jump + drive_jump)))
    # keep the strongest within 8 bars
    kept = []
    for i, s in sorted(drops, key=lambda x: -x[1]):
        if all(abs(i - j) >= 8 for j, _ in kept):
            kept.append((i, s))
    # Main drops arrive at full energy with hard kicks; smaller lifts are the
    # beat coming in (verse / pre-chorus).
    def kick_median(i):
        a, b = bars[i]["start"], bars[min(i + 4, len(bars) - 1)]["end"]
        m = (kick_t >= a) & (kick_t < b)
        return float(np.median(strength[m])) if m.any() else 0.0
    drop_bars, lift_bars = [], []
    for i, _ in kept:
        (drop_bars if E[i:i + 4].mean() > 0.88 and kick_median(i) > 0.5 else lift_bars).append(i)
    drop_bars.sort()
    lift_bars.sort()

    # ---------------------------------------------------------- sections
    # Breakdown: groove off (low drive). Build-up: the bars leading into a
    # drop where density/brightness/energy rise. Drop: from a drop bar while
    # drive stays high. Everything else: groove (verse-like).
    labels = ["groove"] * len(bars)
    for i in range(len(bars)):
        if D[i] < 0.35:
            labels[i] = "breakdown"
    E4 = ndi.uniform_filter1d(E, 3, mode="nearest")
    lifts_set = set(lift_bars)
    for d in drop_bars:
        j = d
        while j < len(bars) and E4[j] > 0.62 and D[j] > 0.45 and bars[j]["start"] - bars[d]["start"] < 48:
            labels[j] = "drop"
            j += 1
        # walk back: the rising stretch before the drop (at most 16 s, and
        # not past the point where the beat came in)
        k = d - 1
        while k >= 0 and bars[d]["start"] - bars[k]["start"] <= 16 and labels[k] != "drop" and k + 1 not in lifts_set:
            rising = (dens[k] >= dens[max(k - 1, 0)] - 0.05) or (br[k] >= br[max(k - 1, 0)] - 0.03)
            if not rising and d - k > 4:
                break
            labels[k] = "buildup"
            k -= 1
    sections = []
    for i, lab in enumerate(labels):
        if sections and sections[-1]["label"] == lab:
            sections[-1]["end"] = bars[i]["end"]
        else:
            sections.append(dict(label=lab, start=bars[i]["start"], end=bars[i]["end"]))

    # ---------------------------------------------------------- tension
    # Offline we can look ahead: tension ramps toward each drop through its
    # build-up, then releases at the drop.
    tension = np.zeros(n)
    for s in sections:
        if s["label"] != "buildup":
            continue
        a, b = int(s["start"] * FPS), int(s["end"] * FPS)
        ramp = np.linspace(0, 1, max(b - a, 1)) ** 1.6
        tension[a:b] = np.maximum(tension[a:b], ramp)
    tension = np.clip(tension * (0.6 + 0.4 * norm01(smooth(top_env, 0.5))), 0, 1)

    # ---------------------------------------------------------- tempo
    ibi = np.diff(beats) if len(beats) > 1 else np.array([0.5])
    bpm_local = 60 / ndi.median_filter(ibi, 9, mode="nearest")
    # The tracker flips between half and double time; fold into one octave.
    bpm_local = np.where(bpm_local < 110, bpm_local * 2, bpm_local)
    bpm = float(np.median(bpm_local))
    # Felt pace: kicks per bar (half-time ~2, four-on-the-floor 4, rolls 8+).
    for b in bars:
        b["pace"] = b["kicks"]

    result = dict(
        track=str(track), duration=duration, fps=FPS, bpm=bpm,
        beats=beats.round(3).tolist(), downbeats=downbeats.round(3).tolist(),
        tempo=[dict(t=float(b), bpm=float(x)) for b, x in zip(beats[1:], bpm_local)],
        kicks=[dict(t=float(a), strength=float(s), on_beat=o) for a, s, o in zip(kick_t, strength, on_beat)],
        hats=[dict(t=float(a), strength=float(s)) for a, s in zip(hat_t, hat_strength)],
        drops=[bars[i]["start"] for i in drop_bars],
        lifts=[bars[i]["start"] for i in lift_bars],
        sections=sections, bars=bars,
        curves=dict(  # 25 fps for compactness
            fps=25,
            energy=energy[::4].round(3).tolist(), tension=tension[::4].round(3).tolist(),
            drive=drive[::4].round(3).tolist(), brightness=bright[::4].round(3).tolist(),
            density=norm01(density, 0, 100)[::4].round(3).tolist(),
            bass=norm01(smooth(stem_db["bass"], 0.15), 10, 99)[::4].round(3).tolist(),
            vocals=norm01(smooth(stem_db["vocals"], 0.3), 10, 99)[::4].round(3).tolist(),
        ),
        sources=dict(beats="Beat This! final0 (no DBN)", stems="Demucs htdemucs", features="librosa"),
    )
    (out / "analysis.json").write_text(json.dumps(result, indent=1))
    log(f"bpm {bpm:.1f}; {len(kick_t)} kicks; drops at", [f"{d:.1f}" for d in result["drops"]],
        "lifts at", [f"{d:.1f}" for d in result["lifts"]])
    for s in sections:
        log(f"  {s['start']:7.2f}-{s['end']:7.2f}  {s['label']}")

    plot(out, t, loud, stem_db, kick_t, strength, energy, tension, drive, bright,
         norm01(density, 0, 100), bars, sections, result["drops"], result["lifts"], duration)
    sonify(out, wav, kick_t, strength, result["drops"])
    return result


def plot(out, t, loud, stem_db, kick_t, strength, energy, tension, drive, bright, density,
         bars, sections, drops, lifts, duration):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    colors = dict(breakdown="#3b4261", buildup="#e0af68", drop="#f7768e", groove="#41a6b5")
    fig, ax = plt.subplots(5, 1, figsize=(22, 13), sharex=True, gridspec_kw=dict(height_ratios=[1.3, 1.3, 1, 1.4, 0.5]))
    fig.patch.set_facecolor("#0e1017")
    for a in ax:
        a.set_facecolor("#15161e")
        a.tick_params(colors="#a9b1d6")
        for s in a.spines.values():
            s.set_color("#3b4261")
        for s in sections:
            a.axvspan(s["start"], s["end"], color=colors[s["label"]], alpha=0.12, lw=0)
        for d in drops:
            a.axvline(d, color="#f7768e", lw=1.8)
        for d in lifts:
            a.axvline(d, color="#e0af68", lw=1, ls="--")
    ax[0].plot(t, loud, color="#c0caf5", lw=0.6, label="mix loudness (dB)")
    for k, c in (("drums", "#8698df"), ("bass", "#bb9af7"), ("vocals", "#9ece6a"), ("other", "#e0af68")):
        ax[0].plot(t, stem_db[k], color=c, lw=0.6, alpha=0.8, label=k)
    ax[0].set_ylim(-60, 0)
    ax[0].legend(loc="lower right", ncol=5, fontsize=8, facecolor="#15161e", labelcolor="#c0caf5")
    ax[0].set_title(f"{out.name} — loudness per stem; sections; drops (red) and beat entries (dashed)", color="#c0caf5", loc="left")
    ax[1].vlines(kick_t, 0, strength, color="#8698df", lw=1.2)
    ax[1].set_ylabel("kick strength", color="#a9b1d6")
    ax[1].set_ylim(0, 1.05)
    ax[2].plot(t, energy, color="#c0caf5", lw=1, label="energy")
    ax[2].plot(t, drive, color="#41a6b5", lw=0.8, label="drive (drums/bass on)")
    ax[2].legend(loc="lower right", fontsize=8, facecolor="#15161e", labelcolor="#c0caf5")
    ax[3].plot(t, tension, color="#e0af68", lw=1.2, label="tension (build-up)")
    ax[3].plot(t, density, color="#f7768e", lw=0.7, alpha=0.7, label="hat/snare density")
    ax[3].plot(t, bright, color="#9ece6a", lw=0.7, alpha=0.7, label="riser brightness")
    ax[3].legend(loc="upper left", fontsize=8, facecolor="#15161e", labelcolor="#c0caf5")
    ax[4].step([b["start"] for b in bars], [b["kicks"] for b in bars], where="post", color="#a9b1d6", lw=1)
    ax[4].set_ylabel("kicks/bar", color="#a9b1d6")
    for s in sections:
        ax[4].text((s["start"] + s["end"]) / 2, ax[4].get_ylim()[0], s["label"], color=colors[s["label"]],
                   ha="center", va="bottom", fontsize=7)
    ax[-1].set_xlim(0, duration)
    ax[-1].set_xticks(np.arange(0, duration, 10))
    ax[-1].set_xticklabels([f"{int(x // 60)}:{int(x % 60):02d}" for x in np.arange(0, duration, 10)])
    fig.tight_layout()
    fig.savefig(out / "analysis.png", dpi=90, facecolor=fig.get_facecolor())


def sonify(out, wav, kick_t, strength, drops):
    y, _ = librosa.load(wav, sr=SR, mono=False)
    y = y * 0.6
    click_len = int(0.03 * SR)
    tt = np.arange(click_len) / SR
    click = np.sin(2 * np.pi * 2200 * tt) * np.exp(-tt / 0.006)
    for kt, s in zip(kick_t, strength):
        i = int(kt * SR)
        seg = y[:, i:i + click_len]
        seg += (0.15 + 0.5 * s) * click[:seg.shape[1]]
    sweep_len = int(0.6 * SR)
    ts = np.arange(sweep_len) / SR
    sweep = np.sin(2 * np.pi * (400 * ts + 1600 * ts ** 2)) * np.exp(-ts / 0.25) * 0.5
    for d in drops:
        i = int(d * SR)
        seg = y[:, i:i + sweep_len]
        seg += sweep[:seg.shape[1]]
    sf.write(out / "check-kicks-and-drops.wav", np.clip(y, -1, 1).T, SR)


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    analyze(pathlib.Path(sys.argv[1]).expanduser(), pathlib.Path(sys.argv[2]))
