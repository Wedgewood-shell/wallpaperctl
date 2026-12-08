# Crystallize: Music

An optional module that analyzes audio files and renders Crystallize videos
from the resulting music tracks. Run `make music` from the collection root to
build `build/crystal-analyze` and `build/crystallize-music`. `make check-music`
smoke-tests one headless frame without downloading models or needing a song.
The base build does not need this module (and does not react to audio itself).

## Music analysis engine (`crystal-analyze`)

`build/crystal-analyze` (sources in [`engine/`](engine/)) analyzes a song file ahead of
time and writes the music track the renderer plays against. It is a C port of
the reference Python pipeline in `wallpapers/crystallize/modules/music/tools/analysis/`:

- **Beat This!** (CPJKU, ISMIR 2024, MIT): beats and downbeats.
- **Demucs htdemucs** (Meta, MIT): drums, bass, other and vocals stems.
- **Essentia MusiCNN** `mood_relaxed` / `mood_aggressive` (MTG, CC BY-NC-SA
  4.0): an absolute mood rating, comparable across songs.
- **CREPE** (Kim et al. 2018, torchcrepe weights, MIT) on the vocal stem:
  sung pitch every 10 ms, segmented into notes (onset, length, MIDI pitch,
  loudness) and a melody curve across the song's vocal range. Engine only.
- librosa/scipy-equivalent DSP: RMS, onset strength, spectral centroid,
  Butterworth `sosfiltfilt`, `find_peaks`, Gaussian/median smoothing; then the
  kicks, hi-hats, energy, drive, density, brightness, bars, drops, beat entries,
  sections, build-up tension, tempo and intensity. Each drop is then placed
  on the kick where it actually lands (the bass coming in, refined to the drum
  transient), since bars from the downbeat tracker can sit a beat late, and
  the point where its build-up cuts out is found: where the drums fall silent,
  if they do, else where the largest sustained fall of the "other" stem in the
  last 4 s completes, on the next hit. Relentless songs, whose energy barely
  changes on average, get their drops a second way: the bass dropping out for
  0.8–8 s inside a loud stretch and slamming back in on a strong kick.
  The **hypernova pattern** is found as well: a normal build-up and held
  breath, then a brief drop (a strong kick), then an extended build-up after
  it (the drums silent for 1.2–4 s while everything else keeps going full),
  then the final release on the next strong kick once the drums are back, all
  inside a loud stretch. Its held breath is where the voice stops, else where
  the rest cuts out.
  Engine only.

The networks run through OpenVINO on the Intel Arc GPU (Beat This! and CREPE
in FP16; Demucs and MusiCNN in FP32, as Demucs loses accuracy in FP16; CREPE
gives wrong output in FP32 on the GPU plugin, and uses the tiny model on a
CPU-only run, where the full one takes minutes), with a CPU
helper taking Demucs segments in parallel. The STFT/iSTFT, input normalization
and segment overlap-add of Demucs, the spectrogram front ends and all other
signal processing are done in C (FFTW, OpenMP); audio is decoded with FFmpeg's
libraries (SoX resampler).

```sh
# one-time: convert the models (needs the Python environment below)
tools/analysis/.venv/bin/python wallpapers/crystallize/modules/music/tools/engine/export_models.py models

make music
./build/crystal-analyze song.flac music.txt          # GPU if present, else CPU
./build/crystal-analyze -d CPU --json song.json song.flac music.txt
```

Requires FFmpeg (libavformat, libavcodec, libswresample), FFTW 3 (single
precision, with threads), OpenVINO 2026 with its C API and, for the GPU, the
Intel GPU plugin (`openvino-intel-gpu-plugin` on Arch). Compiled GPU kernels
are cached in `models/cache` (~250 MB).

On a Core Ultra 5 225H (Arc 130T iGPU), a 3:25 song takes about 25 s on the GPU
with the CPU helper (4 s of it CREPE) and 33 s on the CPU alone, against about 3 minutes for the
Python pipeline on the CPU. Demucs is most of it (~0.55 s per 7.8 s segment on
the GPU); features and structure take 0.3 s.

`wallpapers/crystallize/modules/music/tools/engine/compare.py` checks the engine against the Python output, and
`wallpapers/crystallize/modules/music/tools/engine/parity.py` separates port error from the reference's own
randomness. On the three test songs: beats F ≥ 0.99, downbeats F ≥ 0.99, stems
match Python's Demucs without random shifts to ~118 dB SNR on identical input,
the Python feature code run on the engine's stems gives identical kick times,
curves correlate ≥ 0.99, intensity within 0.002, and drops and sections are
identical except where a decision sits within noise of its threshold (e.g. a
kick median of 0.491 against a cut-off of 0.5). The engine's CREPE matches
torchcrepe (full, weighted argmax) on the same stem to a median 4.6 cents,
99.9% of jointly voiced frames within 50 cents, 96% voicing agreement.

## Music visualizer video (offline)

`wallpapers/crystallize/modules/music/tools/analysis/render-song.sh AUDIO NAME` analyzes a song with the engine and
renders `build/videos/NAME/NAME-visualizer.mp4`. By hand:

```sh
./build/crystal-analyze song.m4a music.txt
./build/crystallize-music --render-video music.txt 1920 1080 60 |
    ffmpeg -f rawvideo -pix_fmt rgba -s 1920x1080 -r 60 -i - -i song.m4a \
        -map 0:v -map 1:a -vf vflip -c:v libx264 -crf 18 -pix_fmt yuv420p -c:a aac -shortest out.mp4
```

The reference Python pipeline (`wallpapers/crystallize/modules/music/tools/analysis/analyze.py`, `mood.py`,
`export_music.py`) remains for development: it also writes `analysis.png` and
`check-kicks-and-drops.wav` (clicks on kicks, a sweep at each drop) for checking
an analysis by ear.

```sh
# Python 3.12 env with PyTorch, Beat This!, Demucs, librosa, Essentia, OpenVINO
uv venv --python 3.12 tools/analysis/.venv
uv pip install -p tools/analysis/.venv torch torchaudio beat-this demucs librosa \
    soundfile matplotlib scipy einops soxr rotary-embedding-torch tqdm essentia-tensorflow \
    "openvino==2026.4.*"
(cd tools/analysis && mkdir -p models && cd models && for m in \
    feature-extractors/musicnn/msd-musicnn-1.pb \
    classification-heads/mood_relaxed/mood_relaxed-msd-musicnn-1.pb \
    classification-heads/mood_aggressive/mood_aggressive-msd-musicnn-1.pb; do
    curl -fLO "https://essentia.upf.edu/models/$m"; done)
tools/analysis/.venv/bin/python wallpapers/crystallize/modules/music/tools/analysis/analyze.py song.m4a build/analysis/song
tools/analysis/.venv/bin/python wallpapers/crystallize/modules/music/tools/analysis/export_music.py \
    build/analysis/song/analysis.json build/analysis/song/music.txt
```

The per-song curves are normalized within each song, so they shape its
dynamics. The **intensity** (0.3 for the calmest songs up to 1) is comparable
across songs. It combines the mood models (35%), the perceived tempo (20%;
doubled when the beat tracker locked to half time and the kicks come that
fast), the integrated loudness of the master (25%; BS.1770, −10 to −5.5 LUFS)
and the kick rate (20%; 1.2 to 2.1 per second). The engine's intensity differs
from the Python reference's, which uses only mood and tempo. Test songs: Starlight 0.93,
Stronger 0.89, she's all yours 0.57, tomorrow tonight 0.46; the renderer scales
every reaction by it: ring and motion speed, glow, lean-in, flashes, kick
pulses, how often and how hard kicks strike, and the size of the drop (one soft
strike up to three full ones). (The DEAM arousal model was tried and did not
separate the test songs.)

How the music drives the scene:

| Music | Scene |
|---|---|
| Energy, tension | Motion clock: crystal spin, view rotation, shards, motes and twinkle run 0.4× in breakdowns up to ~2× in drops |
| Every kick | Pulses the core, heart glow and ring lights |
| Bass pump | Every kick pushes the rings: thrown out a few percent and shoved forward, inner ring hardest and first, the outer ones rippling after; they spring back before the next beat. Scaled by bass level and intensity |
| Inner ring | Bass: each kick flares its lights and sends a light pulse round it |
| Middle ring | Hi-hats and snares: each hit sends a short, quick pulse and brightens its lights |
| Outer ring | Vocals and risers |
| Ring speed | Near-still when quiet, very fast at energy peaks, winding up further as a build-up nears the drop; each ring weighted by its part |
| Ring lights | The pulses travelling round each ring ride with its speed and brighten with its part |
| Ring glimmer | Sparks on each ring follow its part |
| Build-up | Rings spin up and draw in toward the crystal, which heats up; the camera leans in. Energetic songs also implode: the gem squeezes, background dust is sucked into it as streaks, and the orbiting gems are pulled in, spin faster and arc into the crystal |
| Hypernova (build-up, held breath, brief drop, extended build-up, release) | The build-up and held breath are a normal drop's. The brief drop ends the held breath with a strike, a flash and a ring pump, without stopping the rings. Through the extended build-up the small gems drive golden lightning into the gem, faster and faster; each bolt shifts it further toward gold (nothing is sucked in). The release is a bigger supernova: a golden shockwave and a golden bloom; then the gem fades back to blue |
| Build-up cut-out | Held breath until the impact: the infall stops and the dust hangs, motion slows to a crawl, the gem stays compressed and charged |
| Drop (energetic songs) | Supernova: a white bloom and a shockwave, the dust blasts outward, the gem bursts larger and settles, the orbiting gems are flung out glowing. None at intensity 0.45 and below, in full from 0.75 |
| Drop | The rings and their lights stop dead and blow outward, the rest of the scene nearly freezes, with three full strikes, a white flash, shake and a punch-in; the next kick jolts everything back into motion |
| Beat coming in | One strike, a smaller punch and a partial slow-down |
| Strong kick in a groove | Lightning strike, scaled by kick strength and energy |
| Weaker kick | Arc to a ring and a small flash; very soft kicks crackle on the crystal |
| Tension (build-up) | Crystal heats up, crackles speed up |
| Energy, tension | Glow strength |
| Hi-hat/snare density, risers | Glimmer: sparks over the crystal |
| Melody | Only motes orbiting well outside the main rings respond to sung pitch. They glow as they pass through the corresponding screen height: high notes toward the top, low notes toward the bottom. Inner motes and background dust do not respond to pitch. The height is mostly relative to the current phrase (±7 semitones), partly absolute across the song's vocal range |
| Melody direction | The whole picture rises a little with the pitch and leans toward a rising or falling line; it eases home when nobody sings |
| Sung notes | Each note brightens the glowing motes and sparkles the gem a little |
| No music | The original timed strikes |
