#include "kick.h"

#include <math.h>

#define PI 3.141592653589793

/* Kick fundamentals sit around 45-120 Hz; this band rejects hats, snares and
 * most vocals while keeping the kick's body. */
#define LOW_CUT 35.0
#define HIGH_CUT 130.0
#define HOP_SECONDS 0.005
#define LAG_HOPS 6              /* compare against the energy 30 ms earlier */
#define REFERENCE_SECONDS 20.0 /* loud-kick reference decay: quieter sections strike softer */
#define ONSET_RATIO 2.2        /* energy rise that counts as an onset */
#define FLOOR 1e-5             /* mean square: about -50 dBFS of bass */
#define SILENCE 1e-8           /* mean square: about -80 dBFS overall */
#define REFRACTORY 0.25        /* minimum seconds between kicks */
#define PEAK_WINDOW 0.02       /* follow an onset up to its peak for this long */

static void biquad(struct biquad *f, double rate, double cutoff, bool high)
{
    double w = 2 * PI * cutoff / rate, c = cos(w), alpha = sin(w) / (2 * 0.7071067811865476) /* Q = 1/sqrt(2) */;
    double a0 = 1 + alpha;
    if (high) {
        f->b0 = (1 + c) / 2 / a0; f->b1 = -(1 + c) / a0; f->b2 = f->b0;
    } else {
        f->b0 = (1 - c) / 2 / a0; f->b1 = (1 - c) / a0; f->b2 = f->b0;
    }
    f->a1 = -2 * c / a0;
    f->a2 = (1 - alpha) / a0;
    f->z1 = f->z2 = 0;
}

static double filter(struct biquad *f, double x)
{
    double y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

void kick_init(struct kick_detector *k, double rate)
{
    *k = (struct kick_detector){.rate = rate};
    k->hop = (int)(rate * HOP_SECONDS + 0.5);
    if (k->hop < 1) k->hop = 1;
    k->hop_seconds = k->hop / rate;
    k->since_kick = REFRACTORY;
    biquad(&k->lowpass, rate, HIGH_CUT, false);
    biquad(&k->highpass, rate, LOW_CUT, true);
}

static void hop(struct kick_detector *k, void (*emit)(void *, float), void *user)
{
    double hop_e = k->sum_bass / k->hop, all = k->sum_all / k->hop;
    k->sum_bass = k->sum_all = 0;
    k->audible = all > SILENCE;
    if (!k->started) {
        for (int i = 0; i < 4; ++i) k->raw[i] = hop_e;
        for (int i = 0; i < 8; ++i) k->history[i] = hop_e;
        k->started = true;
    }
    /* A 20 ms window spans a full period of the lowest bass frequencies, so
     * the energy doesn't ripple with the waveform's phase. */
    k->raw[k->position % 4] = hop_e;
    double e = (k->raw[0] + k->raw[1] + k->raw[2] + k->raw[3]) / 4;
    /* Rise over a short lag, not over a long average: sustained bass lines
     * never trigger, and the decay of one kick masks nothing after it. */
    double baseline = k->history[(k->position + 8 - LAG_HOPS) % 8];
    if (baseline < FLOOR / 2) baseline = FLOOR / 2;
    k->history[k->position] = e;
    k->position = (k->position + 1) % 8;
    k->reference *= exp(-k->hop_seconds / REFERENCE_SECONDS);
    k->since_kick += k->hop_seconds;

    if (!k->armed) {
        if (e > FLOOR && e > baseline * ONSET_RATIO && e > k->previous && k->since_kick >= REFRACTORY) {
            k->armed = true;
            k->peak = e;
            k->armed_for = 0;
        }
    } else {
        k->armed_for += k->hop_seconds;
        if (e > k->peak) k->peak = e;
        if (e < k->peak * 0.8 || k->armed_for >= PEAK_WINDOW) {
            double rms = sqrt(k->peak);
            if (rms > k->reference) k->reference = rms;
            emit(user, (float)(rms / k->reference));
            k->armed = false;
            k->since_kick = 0;
        }
    }
    k->previous = e;
    double level = k->reference > 0 ? sqrt(e) / k->reference : 0;
    k->level = (float)(level < 1 ? level : 1);
}

void kick_feed(struct kick_detector *k, const float *samples, size_t frames, int channels,
               void (*emit)(void *user, float strength), void *user)
{
    for (size_t i = 0; i < frames; ++i) {
        double x = 0;
        for (int c = 0; c < channels; ++c) x += samples[i * channels + c];
        x /= channels;
        double b = filter(&k->highpass, filter(&k->lowpass, x));
        k->sum_bass += b * b;
        k->sum_all += x * x;
        if (++k->fill == k->hop) {
            k->fill = 0;
            hop(k, emit, user);
        }
    }
}
