#ifndef AUDIO_IO_H
#define AUDIO_IO_H

#include <stdbool.h>
#include <stddef.h>

/* Decoded audio: planar float channels at `rate`. */
struct pcm {
    int rate, channels;
    size_t frames;
    float *data[2];
};

/* Decodes the first audio stream, downmixing to at most stereo, resampled to
 * `rate` with SoX's high-quality resampler (as ffmpeg -ar and soxr do). */
bool pcm_load(const char *path, int rate, struct pcm *out);
/* Resamples mono audio (soxr HQ). */
float *resample_mono(const float *x, size_t n, int from, int to, size_t *out_n);
void pcm_free(struct pcm *p);

#endif
