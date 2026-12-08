#ifndef KICK_H
#define KICK_H

/* Bass-kick onset detector. Pure DSP: no audio I/O, so it is unit-testable. */

#include <stdbool.h>
#include <stddef.h>

struct biquad { double b0, b1, b2, a1, a2, z1, z2; };

struct kick_detector {
    double rate, hop_seconds;
    int hop, fill;
    struct biquad lowpass, highpass;
    double sum_bass, sum_all;     /* mean-square accumulators for this hop */
    double raw[4];                /* last hops' mean-square bass (20 ms window) */
    double history[8];            /* recent windowed energies */
    int position;
    double previous, peak, armed_for, since_kick;
    double reference;             /* decaying RMS of the loudest recent kick */
    bool started, armed;
    float level;                  /* current bass RMS relative to reference, 0..1 */
    bool audible;                 /* this hop was not silence */
};

void kick_init(struct kick_detector *k, double rate);

/* Feeds interleaved frames (channels are averaged). For every detected kick,
 * calls emit with its strength: its RMS relative to the loudest recent kick,
 * in (0, 1]. */
void kick_feed(struct kick_detector *k, const float *samples, size_t frames, int channels,
               void (*emit)(void *user, float strength), void *user);

#endif
