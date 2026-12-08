#ifndef STAGES_H
#define STAGES_H

/* Model stages of the analysis. Audio is mono float unless noted. */

#include <stdbool.h>
#include <stddef.h>

#include "audio_io.h"

struct beats { double *beats, *downbeats; int nbeats, ndownbeats; };
/* Beat This! final0 (CPJKU): mono 44.1 kHz mix -> beats and downbeats (s). */
bool beats_run(const char *models, const char *device, const float *mono, size_t n, int sr, struct beats *out);

/* Demucs htdemucs (Meta): stereo mix -> drums, bass, other, vocals, each
 * downmixed to mono at the mix rate (44.1 kHz). */
enum { STEM_DRUMS, STEM_BASS, STEM_OTHER, STEM_VOCALS, NSTEMS };
bool stems_run(const char *models, const char *device, int cpu_threads, const struct pcm *mix, float *stems[NSTEMS]);

/* Essentia MusiCNN + mood heads (MTG): per ~1.5 s patch. */
struct mood { int n; double *t; float *relaxed, *aggressive; };
bool mood_run(const char *models, const char *device, const float *mono, size_t n, int sr, struct mood *out);

/* CREPE on the vocal stem: f0 (Hz) and periodicity every 10 ms. */
struct pitch { int n; float *hz, *periodicity; };
bool melody_run(const char *models, const char *device, const float *vocals, size_t n, int sr, struct pitch *out);

#endif
