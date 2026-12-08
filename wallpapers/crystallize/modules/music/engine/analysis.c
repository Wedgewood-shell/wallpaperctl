/* Port of tools/analysis/analyze.py (from "features" on) and
 * export_music.py's intensity curve. Comments name the Python originals. */
#include "analysis.h"
#include "dsp.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SR 44100
#define HOP 441
#define FPS 100.0

enum { SEC_GROOVE, SEC_BREAKDOWN, SEC_BUILDUP, SEC_DROP };
static const char *section_names[] = {"groove", "breakdown", "buildup", "drop"};

struct bar { double start, end, energy, drive, density, bright; int kicks; };

static float *fit(float *x, int have, int n)
{
    /* np.pad(mode="edge") / truncate */
    float *y = realloc(x, sizeof(float) * n);
    for (int i = have; i < n; ++i) y[i] = y[have - 1];
    return y;
}

static float *smooth(const float *x, int n, double seconds)
{
    float *y = malloc(sizeof(float) * n);
    gaussian_filter1d(x, n, fmax(seconds * FPS, 0.5), y);
    return y;
}

static float *rms_curve(const float *y, size_t len, int frame, int n)
{
    int frames = frame_count(len, HOP);
    float *r = malloc(sizeof(float) * frames);
    rms_db(y, len, frame, HOP, r, frames);
    return fit(r, frames, n);
}

static double mean_range(const float *x, int n, int a, int b)
{
    if (b > n) b = n;
    if (a >= b) return NAN;
    double s = 0;
    for (int i = a; i < b; ++i) s += x[i];
    return s / (b - a);
}

static double mean_d(const double *x, int a, int b)
{
    double s = 0;
    for (int i = a; i < b; ++i) s += x[i];
    return s / (b - a);
}

static int cmp_f(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static double median_f(const float *x, int a, int b, int n)
{
    if (a < 0) a = 0;
    if (b > n) b = n;
    if (b <= a) return NAN;
    float *t = malloc(sizeof(float) * (b - a));
    memcpy(t, x + a, sizeof(float) * (b - a));
    qsort(t, b - a, sizeof(float), cmp_f);
    int m = b - a;
    double v = m % 2 ? t[m / 2] : 0.5 * ((double)t[m / 2 - 1] + t[m / 2]);
    free(t);
    return v;
}

/* The exact moment a drop (or beat entry) lands, near its bar start: where
 * the bass (or, without a bass change, the drums) first climbs most of the
 * way from its level before to its level after, moved onto the kick that
 * carries it. Bars come from the downbeat tracker, which can sit a beat off. */
static double refine_impact(double bar, const float *bass, const float *drums, int n,
                            const double *kick_t, int nk)
{
    int a0 = (int)((bar - 3) * FPS), a1 = (int)((bar - 1) * FPS), b0 = (int)(bar * FPS), b1 = (int)((bar + 3) * FPS);
    const float *x = bass;
    double pre = median_f(x, a0, a1, n), post = median_f(x, b0, b1, n);
    if (!(post - pre > 12)) {
        x = drums;
        pre = median_f(x, a0, a1, n);
        post = median_f(x, b0, b1, n);
        if (!(post - pre > 6)) return bar;
    }
    double thr = pre + 0.6 * (post - pre), t = bar;
    for (int i = (int)((bar - 1.0) * FPS); i < (int)((bar + 0.5) * FPS) && i < n; ++i) {
        if (i < 0 || x[i] < thr) continue;
        /* must mostly stay up for the next 0.2 s */
        int up = 0;
        for (int j = i; j < i + 20 && j < n; ++j) up += x[j] >= thr;
        if (up >= 14) { t = i / FPS; break; }
    }
    /* the kick that carries it: often just before the sub-bass swells */
    double best = -1, gap = 1e9;
    for (int k = 0; k < nk; ++k) {
        double d = kick_t[k] - t;
        if (d >= -0.15 && d <= 0.12 && fabs(d) < gap) { gap = fabs(d); best = kick_t[k]; }
    }
    return best >= 0 ? best : t;
}

/* Onset-envelope peaks trail the transient; find the sharpest rise of the
 * drum stem's short-time energy (2.5 ms hops) just before t. */
static double transient(const float *x, size_t len, double t)
{
    const int hop = 110;
    long a = (long)((t - 0.08) * SR) / hop, b = (long)((t + 0.02) * SR) / hop;
    double prev = NAN, rise = 0, at = t;
    for (long h = a; h <= b; ++h) {
        if (h < 0 || (size_t)((h + 1) * hop) > len) continue;
        double e = 0;
        for (int i = 0; i < hop; ++i) e += (double)x[h * hop + i] * x[h * hop + i];
        e = 10 * log10(e / hop + 1e-12);
        if (!isnan(prev) && e - prev > rise) { rise = e - prev; at = (double)h * hop / SR; }
        prev = e;
    }
    return rise > 6 ? at : t;
}

/* Where the build-up before an impact cuts out (the riser stops and the
 * track holds its breath): the largest sustained fall of the "other" stem in
 * the last 4 s, if it falls by more than 10 dB. Snapped to a kick or beat. */
static double find_cut(double impact, const float *other, const float *drums, int n, const double *kick_t, int nk,
                       const double *beats, int nb)
{
    double best = 0, at = impact;
    for (int g = (int)((impact - 4) * FPS); g < (int)((impact - 0.3) * FPS); ++g) {
        if (g < 100 || g + 50 >= n) continue;
        double d = median_f(other, g - 100, g, n) - median_f(other, g, g + 50, n);
        if (d > best) { best = d; at = g / FPS; }
    }
    if (best < 10) return impact;
    int g = (int)(at * FPS);
    /* If the drums fall silent with it, the breath starts as they stop. */
    double dpre = median_f(drums, g - 50, g, n), dpost = median_f(drums, g, g + 50, n);
    if (dpre - dpost > 12) {
        for (int i = g - 50 > 0 ? g - 50 : 0; i < g + 50 && i < n; ++i)
            if (drums[i] < dpre - 10) return i / FPS < impact - 0.2 ? i / FPS : impact;
    }
    /* Otherwise the cut is heard where the fall completes, on the next hit. */
    double low = median_f(other, g, g + 50, n), end = at;
    for (int i = g; i < g + 100 && i < n; ++i) if (other[i] <= low + 6) { end = i / FPS; break; }
    double snap = -1;
    for (int k = 0; k < nk && snap < 0; ++k) if (kick_t[k] >= end - 0.05 && kick_t[k] <= end + 0.3) snap = kick_t[k];
    for (int k = 0; k < nb && snap < 0; ++k) if (beats[k] >= end - 0.05 && beats[k] <= end + 0.3) snap = beats[k];
    if (snap < 0) snap = end;
    return snap < impact - 0.2 ? snap : impact;
}

/* Where the voice stops before an impact: the earliest point in the last
 * 4 s after which it stays at least 12 dB under its singing level (mostly:
 * 85% of frames) until the impact, onto a kick or beat. -1 if it never does. */
static double voice_stop(double impact, const float *voc, int n, const double *kick_t, int nk,
                         const double *beats, int nb)
{
    int end = (int)((impact - 0.1) * FPS);
    for (int t = (int)((impact - 4) * FPS); t < (int)((impact - 0.3) * FPS); ++t) {
        if (t < 150 || end > n) continue;
        double pre = median_f(voc, t - 150, t, n);
        if (pre < -45) continue; /* nobody singing before */
        int below = 0;
        for (int j = t; j < end; ++j) below += voc[j] < pre - 12;
        if (below < 0.85 * (end - t)) continue;
        double at = t / FPS, snap = at, gap = 0.15;
        for (int k = 0; k < nk; ++k) if (fabs(kick_t[k] - at) < gap) { gap = fabs(kick_t[k] - at); snap = kick_t[k]; }
        if (snap == at)
            for (int k = 0; k < nb; ++k) if (fabs(beats[k] - at) < gap) { gap = fabs(beats[k] - at); snap = beats[k]; }
        return snap;
    }
    return -1;
}

bool analysis_write(const struct inputs *in, FILE *music, FILE *json, bool verbose)
{
    const size_t len = in->n;
    const int n = (int)ceil((double)len / HOP) + 1;
    const double duration = (double)len / SR;
    const struct beats *bt = in->beats;
    float *drums = in->stems[STEM_DRUMS];

    /* ---- features (independent; run concurrently) */
    float *loud = NULL, *sdb[NSTEMS] = {0}, *kick_env = NULL, *top_env = NULL, *centroid = NULL, *low_db = NULL;
    float *kick_sig = malloc(sizeof(float) * len), *top_sig = malloc(sizeof(float) * len);
    memcpy(kick_sig, drums, sizeof(float) * len);
    memcpy(top_sig, drums, sizeof(float) * len);
    int frames = frame_count(len, HOP);
    #pragma omp parallel sections
    {
        #pragma omp section
        loud = rms_curve(in->mix, len, 2048, n);
        #pragma omp section
        sdb[0] = rms_curve(in->stems[0], len, 2048, n);
        #pragma omp section
        sdb[1] = rms_curve(in->stems[1], len, 2048, n);
        #pragma omp section
        sdb[2] = rms_curve(in->stems[2], len, 2048, n);
        #pragma omp section
        sdb[3] = rms_curve(in->stems[3], len, 2048, n);
        #pragma omp section
        {
            /* band(drums, 0, 150): kick */
            struct sos s[8];
            int k = butter_sos(4, 0, 150, SR, s);
            sosfiltfilt(s, k, kick_sig, len);
            kick_env = malloc(sizeof(float) * frames);
            onset_strength(kick_sig, len, SR, HOP, 32, 300, true, kick_env, frames);
            kick_env = fit(kick_env, frames, n);
            low_db = rms_curve(kick_sig, len, 1024, n);
        }
        #pragma omp section
        {
            /* band(drums, 180, 12000): snare / hats */
            struct sos s[8];
            int k = butter_sos(4, 180, 12000, SR, s);
            sosfiltfilt(s, k, top_sig, len);
            top_env = malloc(sizeof(float) * frames);
            onset_strength(top_sig, len, SR, HOP, 128, SR / 2.0, false, top_env, frames);
            top_env = fit(top_env, frames, n);
        }
        #pragma omp section
        {
            centroid = malloc(sizeof(float) * frames);
            spectral_centroid(in->stems[STEM_OTHER], len, SR, HOP, centroid, frames);
            centroid = fit(centroid, frames, n);
        }
    }
    free(kick_sig);
    free(top_sig);

    /* ---- kicks */
    int *peaks;
    int nk = find_peaks(kick_env, n, percentile(kick_env, n, 75), (int)(0.2 * FPS), percentile(kick_env, n, 60), &peaks);
    double *kick_t = malloc(sizeof(double) * (nk + 1));
    float *kraw = malloc(sizeof(float) * (nk + 1)), *klev = malloc(sizeof(float) * (nk + 1));
    float *a01 = malloc(sizeof(float) * (nk + 1)), *b01 = malloc(sizeof(float) * (nk + 1));
    float *strength = malloc(sizeof(float) * (nk + 1));
    for (int i = 0; i < nk; ++i) {
        kick_t[i] = peaks[i] / FPS;
        kraw[i] = kick_env[peaks[i]];
        klev[i] = low_db[peaks[i] + 2 < n ? peaks[i] + 2 : n - 1];
    }
    if (nk) {
        norm01(kraw, nk, 0, 99, a01);
        norm01(klev, nk, 5, 99, b01);
        for (int i = 0; i < nk; ++i) strength[i] = 0.5f * a01[i] + 0.5f * b01[i];
    }
    free(peaks);

    /* ---- curves */
    float *t0 = malloc(sizeof(float) * n), *t1 = malloc(sizeof(float) * n), *t2 = malloc(sizeof(float) * n);
    float *mix3 = malloc(sizeof(float) * n);
    norm01(loud, n, 5, 98, t0);
    norm01(sdb[STEM_DRUMS], n, 5, 98, t1);
    norm01(sdb[STEM_BASS], n, 5, 98, t2);
    for (int i = 0; i < n; ++i) mix3[i] = 0.45f * t0[i] + 0.3f * t1[i] + 0.25f * t2[i];
    float *energy = malloc(sizeof(float) * n), *sm = smooth(mix3, n, 0.5);
    norm01(sm, n, 5, 98, energy);
    free(sm);
    for (int i = 0; i < n; ++i) mix3[i] = fmaxf(sdb[STEM_DRUMS][i], sdb[STEM_BASS][i]);
    float *drive = malloc(sizeof(float) * n);
    sm = smooth(mix3, n, 0.25);
    norm01(sm, n, 5, 98, drive);
    free(sm);
    float *density = smooth(top_env, n, 1.0);
    int *hp;
    int nh = find_peaks(top_env, n, percentile(top_env, n, 80), (int)(0.09 * FPS), -INFINITY, &hp);
    float *hraw = malloc(sizeof(float) * (nh + 1)), *hstr = malloc(sizeof(float) * (nh + 1));
    for (int i = 0; i < nh; ++i) hraw[i] = top_env[hp[i]];
    if (nh) norm01(hraw, nh, 0, 99, hstr);
    float *bright = malloc(sizeof(float) * n);
    sm = smooth(centroid, n, 0.75);
    norm01(sm, n, 5, 98, bright);
    free(sm);

    /* ---- bars */
    int nb_src = bt->ndownbeats > 2 ? bt->ndownbeats : (bt->nbeats + 3) / 4;
    double *bs = malloc(sizeof(double) * (nb_src + 1));
    for (int i = 0; i < nb_src; ++i) bs[i] = bt->ndownbeats > 2 ? bt->downbeats[i] : bt->beats[i * 4];
    bs[nb_src] = duration;
    int nbar = nb_src;
    struct bar *bars = calloc(nbar + 1, sizeof(struct bar));
    double *E = malloc(sizeof(double) * (nbar + 1)), *D = malloc(sizeof(double) * (nbar + 1));
    float *bden = malloc(sizeof(float) * (nbar + 1)), *dens = malloc(sizeof(float) * (nbar + 1));
    double *br = malloc(sizeof(double) * (nbar + 1));
    for (int i = 0; i < nbar; ++i) {
        int a = (int)(bs[i] * FPS), b = (int)(bs[i + 1] * FPS);
        if (b < a + 1) b = a + 1;
        struct bar *x = &bars[i];
        x->start = bs[i];
        x->end = bs[i + 1];
        x->energy = mean_range(energy, n, a, b);
        x->drive = mean_range(drive, n, a, b);
        x->density = mean_range(density, n, a, b);
        x->bright = mean_range(bright, n, a, b);
        for (int k = 0; k < nk; ++k) x->kicks += kick_t[k] >= bs[i] && kick_t[k] < bs[i + 1];
        E[i] = x->energy;
        D[i] = x->drive;
        bden[i] = (float)x->density;
        br[i] = x->bright;
    }
    if (nbar) norm01(bden, nbar, 0, 100, dens);

    /* ---- drops */
    int *cand = malloc(sizeof(int) * (nbar + 1)), ncand = 0;
    double *score = malloc(sizeof(double) * (nbar + 1));
    for (int i = 2; i < nbar - 2; ++i) {
        double before = fmax(mean_d(E, i - 4 > 0 ? i - 4 : 0, i), 1e-3);
        double after = mean_d(E, i, i + 4 < nbar ? i + 4 : nbar);
        double jump = after - before;
        double drive_jump = mean_d(D, i, i + 2) - mean_d(D, i - 2 > 0 ? i - 2 : 0, i);
        if (jump > 0.18 && drive_jump > 0.15 && after > 0.55) { cand[ncand] = i; score[ncand++] = jump + drive_jump; }
    }
    /* sorted(key=-score) is stable: insertion sort on descending score */
    for (int i = 1; i < ncand; ++i) {
        int ci = cand[i];
        double si = score[i];
        int j = i - 1;
        while (j >= 0 && score[j] < si) { cand[j + 1] = cand[j]; score[j + 1] = score[j]; --j; }
        cand[j + 1] = ci;
        score[j + 1] = si;
    }
    int *kept = malloc(sizeof(int) * (ncand + 1)), nkept = 0;
    for (int i = 0; i < ncand; ++i) {
        bool ok = true;
        for (int j = 0; j < nkept; ++j) if (abs(cand[i] - kept[j]) < 8) ok = false;
        if (ok) kept[nkept++] = cand[i];
    }
    bool *is_drop = calloc(nbar + 1, 1), *is_lift = calloc(nbar + 1, 1);
    float *tmp = malloc(sizeof(float) * (nk + 1));
    /* Relentless songs barely change on average, so the jump test above
     * misses their drops. Those come as the bass slamming back in after a
     * short dropout (0.8-8 s) inside a loud stretch. */
    double *reentry = calloc(nbar + 1, sizeof(double)), *dip = calloc(nbar + 1, sizeof(double));
    {
        float *bs_ = smooth(sdb[STEM_BASS], n, 0.1);
        double G = percentile(bs_, n, 75);
        /* candidates: bass out (below G - 15) for at least 0.8 s, then back
         * in hard (above G - 4 for 0.2 s) within 8 s of going out; whatever
         * hums in between (a sub tail, a riser) does not end the dropout */
        struct { double out, back, len; int bar; } cd[64];
        int ncd = 0, t = 0;
        while (t < n && ncd < 64) {
            if (bs_[t] >= G - 15) { ++t; continue; }
            int a = t, low = 0;
            while (t < n && bs_[t] < G - 15) { ++t; ++low; }
            if (low < 0.8 * FPS) continue;
            int back = -1;
            for (int j = t; j < a + 8 * FPS && j + 20 < n; ++j) {
                if (bs_[j] <= G - 4) continue;
                int up = 0;
                for (int q = j; q < j + 20; ++q) up += bs_[q] > G - 4;
                if (up >= 16) { back = j; break; }
            }
            if (back < 0) continue;
            double rt = back / FPS;
            int bi = -1;
            double best = 1e9;
            for (int i = 0; i < nbar; ++i) if (fabs(bars[i].start - rt) < best) { best = fabs(bars[i].start - rt); bi = i; }
            t = back;
            if (bi < 6 || bi >= nbar - 2 || best > 0.6 * (bars[bi].end - bars[bi].start)) continue;
            double e_after = mean_d(E, bi, bi + 4 < nbar ? bi + 4 : nbar);
            double e_before = mean_d(E, bi - 6, bi - 2);
            if (e_after < 0.85 || e_before < 0.75) continue;
            cd[ncd].out = a / FPS; cd[ncd].back = rt; cd[ncd].len = rt - a / FPS; cd[ncd].bar = bi; ++ncd;
        }
        /* longest dropouts first, at least 8 bars from any other drop */
        for (int k = 1; k < ncd; ++k)
            for (int q = k; q > 0 && cd[q].len > cd[q - 1].len; --q) { __typeof__(cd[0]) x = cd[q]; cd[q] = cd[q - 1]; cd[q - 1] = x; }
        for (int k = 0; k < ncd; ++k) {
            int bi = cd[k].bar;
            bool clash = false;
            for (int q = 0; q < nkept; ++q) if (abs(kept[q] - bi) < 8) clash = true;
            for (int i = 0; i < nbar; ++i) if (reentry[i] > 0 && abs(i - bi) < 8) clash = true;
            if (clash) continue;
            reentry[bi] = cd[k].back;
            dip[bi] = cd[k].out;
        }
        free(bs_);
    }
    for (int i = 0; i < nbar; ++i) {
        if (reentry[i] <= 0) continue;
        int m = 0;
        double a = bars[i].start, b = bars[i + 4 < nbar - 1 ? i + 4 : nbar - 1].end;
        for (int k = 0; k < nk; ++k) if (kick_t[k] >= a && kick_t[k] < b) tmp[m++] = strength[k];
        double med = 0;
        if (m) {
            qsort(tmp, m, sizeof(float), cmp_f);
            med = m % 2 ? tmp[m / 2] : 0.5 * ((double)tmp[m / 2 - 1] + tmp[m / 2]);
        }
        /* the slam itself: a strong kick where the bass comes back */
        float slam = 0;
        for (int k = 0; k < nk; ++k) if (fabs(kick_t[k] - reentry[i]) < 0.15 && strength[k] > slam) slam = strength[k];
        if (med > 0.35 && slam > 0.6) is_drop[i] = true;
        else reentry[i] = 0;
    }
    for (int q = 0; q < nkept; ++q) {
        int i = kept[q];
        double a = bars[i].start, b = bars[i + 4 < nbar - 1 ? i + 4 : nbar - 1].end;
        int m = 0;
        for (int k = 0; k < nk; ++k) if (kick_t[k] >= a && kick_t[k] < b) tmp[m++] = strength[k];
        double med = 0;
        if (m) {
            qsort(tmp, m, sizeof(float), cmp_f);
            med = m % 2 ? tmp[m / 2] : 0.5 * ((double)tmp[m / 2 - 1] + tmp[m / 2]);
        }
        double e4 = mean_d(E, i, i + 4 < nbar ? i + 4 : nbar);
        if (e4 > 0.88 && med > 0.5) is_drop[i] = true;
        else is_lift[i] = true;
    }
    free(tmp);

    /* ---- hypernova: a brief drop, then the drums fall silent while the rest
     * keeps going full (an extended build-up after the drop), then the final
     * release on the next strong kick once the drums are back */
    struct { double brief, start, release; } hy[8];
    int nhy = 0;
    {
        float *dr = smooth(sdb[STEM_DRUMS], n, 0.05), *lm = smooth(loud, n, 0.1);
        double dG = percentile(dr, n, 75), mG = percentile(lm, n, 75);
        int t = 0;
        while (t < n && nhy < 8) {
            if (dr[t] >= dG - 20) { ++t; continue; }
            int a = t;
            while (t < n && dr[t] < dG - 20) ++t;
            int b = t;
            double len_s = (b - a) / FPS;
            if (len_s < 0.8 || len_s > 4) continue;
            if (median_f(lm, a, b, n) < mG - 5) continue; /* a quiet hold, not this */
            double brief = -1, release = -1;
            for (int k = 0; k < nk; ++k)
                if (kick_t[k] < a / FPS && kick_t[k] > a / FPS - 0.7 && strength[k] >= 0.75) brief = kick_t[k];
            if (brief < 0) continue;
            for (int k = 0; k < nk && release < 0; ++k)
                if (kick_t[k] >= b / FPS - 0.1 && kick_t[k] <= b / FPS + 2 && strength[k] >= 0.6) release = kick_t[k];
            if (release < 0) continue;
            /* it sits inside a loud stretch: full before the brief drop and
             * after the release */
            int bb = 0;
            for (int i = 0; i < nbar; ++i) if (bars[i].start <= brief) bb = i;
            double e_before = mean_d(E, bb - 4 > 0 ? bb - 4 : 0, bb), e_after = mean_d(E, bb + 1, bb + 5 < nbar ? bb + 5 : nbar);
            if (len_s < 1.2 || e_before < 0.8 || e_after < 0.85) continue;
            hy[nhy].brief = transient(drums, len, brief);
            hy[nhy].start = a / FPS;
            hy[nhy].release = transient(drums, len, release);
            ++nhy;
        }
        free(dr);
        free(lm);
    }
    /* A hypernova is a drop of its own: its build-up and held breath come
     * before the brief drop, which starts the charge; the release ends it.
     * It replaces any ordinary drop or beat entry around it. */
    int *hyper_of = malloc(sizeof(int) * (nbar + 1));
    for (int i = 0; i < nbar; ++i) hyper_of[i] = -1;
    for (int h = 0; h < nhy; ++h) {
        for (int i = 0; i < nbar; ++i)
            if ((is_drop[i] || is_lift[i]) && bars[i].start > hy[h].brief - 4 && bars[i].start < hy[h].release + 4)
                is_drop[i] = is_lift[i] = false;
        int hb = -1;
        double best = 1e9;
        for (int i = 0; i < nbar; ++i) if (fabs(bars[i].start - hy[h].brief) < best) { best = fabs(bars[i].start - hy[h].brief); hb = i; }
        if (hb >= 0) { is_drop[hb] = true; hyper_of[hb] = h; reentry[hb] = 0; }
    }

    /* ---- sections */
    int *label = malloc(sizeof(int) * (nbar + 1));
    for (int i = 0; i < nbar; ++i) label[i] = D[i] < 0.35 ? SEC_BREAKDOWN : SEC_GROOVE;
    double *E4 = malloc(sizeof(double) * (nbar + 1));
    uniform_filter1d(E, nbar, 3, E4);
    for (int d = 0; d < nbar; ++d) {
        if (!is_drop[d]) continue;
        for (int j = d; j < nbar && E4[j] > 0.62 && D[j] > 0.45 && bars[j].start - bars[d].start < 48; ++j)
            label[j] = SEC_DROP;
        for (int k = d - 1; k >= 0 && bars[d].start - bars[k].start <= 16 && label[k] != SEC_DROP && !is_lift[k + 1]; --k) {
            int p = k - 1 > 0 ? k - 1 : 0;
            bool rising = dens[k] >= dens[p] - 0.05 || br[k] >= br[p] - 0.03;
            if (!rising && d - k > 4) break;
            label[k] = SEC_BUILDUP;
        }
    }
    int nsec = 0;
    struct { int label; double start, end; } *sec = malloc(sizeof(*sec) * (nbar + 1));
    for (int i = 0; i < nbar; ++i) {
        if (nsec && sec[nsec - 1].label == label[i]) sec[nsec - 1].end = bars[i].end;
        else { sec[nsec].label = label[i]; sec[nsec].start = bars[i].start; sec[nsec].end = bars[i].end; ++nsec; }
    }

    /* ---- exact impact times and build-up cut-outs */
    double *impact = calloc(nbar + 1, sizeof(double)), *cut = calloc(nbar + 1, sizeof(double));
    for (int i = 0; i < nbar; ++i) {
        if (!is_drop[i] && !is_lift[i]) continue;
        if (hyper_of[i] >= 0) {
            /* the brief drop is the impact; the held breath before it is where
             * the voice stops or, failing that, where the rest cuts out */
            impact[i] = hy[hyper_of[i]].brief;
            double c = voice_stop(impact[i], sdb[STEM_VOCALS], n, kick_t, nk, bt->beats, bt->nbeats);
            if (c < 0) c = find_cut(impact[i], sdb[STEM_OTHER], sdb[STEM_DRUMS], n, kick_t, nk, bt->beats, bt->nbeats);
            cut[i] = c;
            continue;
        }
        if (reentry[i] > 0) {
            /* the kick that brings the bass back, and the bass dropping out */
            double t = reentry[i], gap = 0.15;
            for (int k = 0; k < nk; ++k) if (fabs(kick_t[k] - reentry[i]) < gap) { gap = fabs(kick_t[k] - reentry[i]); t = kick_t[k]; }
            impact[i] = transient(drums, len, t);
            /* held breath: where the rest cuts out, if it does after the
             * bass went; else the bass going out */
            double c = find_cut(impact[i], sdb[STEM_OTHER], sdb[STEM_DRUMS], n, kick_t, nk, bt->beats, bt->nbeats);
            if (!(c > dip[i] && c < impact[i] - 0.2)) {
                c = dip[i];
                gap = 0.2;
                for (int k = 0; k < nk; ++k) if (fabs(kick_t[k] - dip[i]) < gap) { gap = fabs(kick_t[k] - dip[i]); c = kick_t[k]; }
            }
            cut[i] = c < impact[i] - 0.2 ? c : impact[i];
            if (cut[i] < impact[i]) cut[i] = transient(drums, len, cut[i]);
            continue;
        }
        impact[i] = refine_impact(bars[i].start, sdb[STEM_BASS], sdb[STEM_DRUMS], n, kick_t, nk);
        impact[i] = transient(drums, len, impact[i]);
        cut[i] = is_drop[i] ? find_cut(impact[i], sdb[STEM_OTHER], sdb[STEM_DRUMS], n, kick_t, nk, bt->beats, bt->nbeats) : impact[i];
        if (cut[i] < impact[i]) cut[i] = transient(drums, len, cut[i]);
    }

    /* ---- tension */
    float *tension = calloc(n, sizeof(float));
    for (int s = 0; s < nsec; ++s) {
        if (sec[s].label != SEC_BUILDUP) continue;
        int a = (int)(sec[s].start * FPS), b = (int)(sec[s].end * FPS), w = b - a > 1 ? b - a : 1;
        for (int i = 0; i < w && a + i < n; ++i) {
            double r = w > 1 ? pow((double)i / (w - 1), 1.6) : 0;
            if (a + i >= 0 && r > tension[a + i]) tension[a + i] = (float)r;
        }
    }
    sm = smooth(top_env, n, 0.5);
    norm01(sm, n, 5, 98, t0);
    free(sm);
    for (int i = 0; i < n; ++i) {
        float v = tension[i] * (0.6f + 0.4f * t0[i]);
        tension[i] = v < 0 ? 0 : v > 1 ? 1 : v;
    }
    /* Each drop's build-up peaks where it cuts out, holds there until the
     * impact, and is released at the impact itself. */
    for (int d = 0; d < nbar; ++d) {
        if (!is_drop[d]) continue;
        int s0 = -1;
        for (int q = 0; q < nsec; ++q) if (sec[q].label == SEC_BUILDUP && fabs(sec[q].end - bars[d].start) < 1e-6) s0 = q;
        if (s0 < 0) continue;
        int a = (int)(sec[s0].start * FPS), g = (int)(cut[d] * FPS), m = (int)(impact[d] * FPS);
        int e = (int)(bars[d].start * FPS) > m ? (int)(bars[d].start * FPS) : m;
        for (int i = a; i < e && i < n; ++i) {
            if (i < 0) continue;
            if (i >= m) { tension[i] = 0; continue; }
            if (i >= g) { tension[i] = 1; continue; }
            double r = pow((double)(i - a) / fmax(g - a - 1, 1), 1.6);
            tension[i] = (float)fmin(1, r * (0.6 + 0.4 * t0[i]) / fmax(0.6 + 0.4 * t0[g > 0 ? g - 1 : 0], 0.6));
        }
    }
    /* The hypernova's charge: a second, rising build-up from the brief drop
     * to the release. */
    for (int h = 0; h < nhy; ++h) {
        int a = (int)(hy[h].brief * FPS), m = (int)(hy[h].release * FPS);
        for (int i = a; i < m && i < n; ++i)
            if (i >= 0) tension[i] = (float)(0.55 + 0.45 * pow((double)(i - a) / fmax(m - a, 1), 1.2));
        for (int i = m; i < m + 2 * (int)FPS && i < n; ++i) tension[i] = 0;
    }

    /* ---- tempo */
    int ni = bt->nbeats > 1 ? bt->nbeats - 1 : 1;
    double *ibi = malloc(sizeof(double) * ni), *ibm = malloc(sizeof(double) * ni);
    if (bt->nbeats > 1) for (int i = 0; i < ni; ++i) ibi[i] = bt->beats[i + 1] - bt->beats[i];
    else ibi[0] = 0.5;
    median_filter1d(ibi, ni, 9, ibm);
    for (int i = 0; i < ni; ++i) { ibm[i] = 60 / ibm[i]; if (ibm[i] < 110) ibm[i] *= 2; }
    double bpm = median_d(ibm, ni);
    double bpm_raw = bt->nbeats > 2 ? 60 / median_d(ibi, ni) : 110;

    /* ---- 25 fps curves */
    float *dens01 = malloc(sizeof(float) * n), *bass01 = malloc(sizeof(float) * n), *voc01 = malloc(sizeof(float) * n);
    norm01(density, n, 0, 100, dens01);
    sm = smooth(sdb[STEM_BASS], n, 0.15);
    norm01(sm, n, 10, 99, bass01);
    free(sm);
    sm = smooth(sdb[STEM_VOCALS], n, 0.3);
    norm01(sm, n, 10, 99, voc01);
    free(sm);
    int nc = (n + 3) / 4;

    /* ---- melody: notes from CREPE on the vocal stem */
    const struct pitch *pt = in->pitch;
    float *mf = malloc(sizeof(float) * n), *mraw = malloc(sizeof(float) * n);
    const float *vdb = sdb[STEM_VOCALS];
    double vtop = percentile(vdb, n, 95);
    int nvoiced = 0;
    for (int t = 0; t < n; ++t) {
        float hz = t < pt->n ? pt->hz[t] : 0, per = t < pt->n ? pt->periodicity[t] : 0;
        bool v = per > 0.5f && vdb[t] > vtop - 35 && hz > 50 && hz < 1500;
        mraw[t] = v ? (float)(69 + 12 * log2(hz / 440.0)) : NAN;
        nvoiced += v;
    }
    for (int t = 0; t < n; ++t) { /* 5-frame median over voiced neighbours */
        if (isnan(mraw[t])) { mf[t] = NAN; continue; }
        float w[5];
        int k = 0;
        for (int j = t - 2; j <= t + 2; ++j) if (j >= 0 && j < n && !isnan(mraw[j])) w[k++] = mraw[j];
        qsort(w, k, sizeof(float), cmp_f);
        mf[t] = k % 2 ? w[k / 2] : 0.5f * (w[k / 2 - 1] + w[k / 2]);
    }
    float *vdb_voiced = malloc(sizeof(float) * (nvoiced + 1)), *mv = malloc(sizeof(float) * (nvoiced + 1));
    int q0 = 0;
    for (int t = 0; t < n; ++t) if (!isnan(mf[t])) { vdb_voiced[q0] = vdb[t]; mv[q0++] = mf[t]; }
    double vlo = q0 ? percentile(vdb_voiced, q0, 10) : -60, vhi = q0 ? percentile(vdb_voiced, q0, 99) : 0;
    double plo = q0 ? percentile(mv, q0, 5) : 48, phi = q0 ? percentile(mv, q0, 95) : 72;
    struct note { double t, dur; float midi, vel; } *notes = malloc(sizeof(struct note) * (n / 8 + 1));
    int nn = 0;
    float *buf = malloc(sizeof(float) * n);
    {
        int start = -1, last = -1, gap = 0, dev = 0, cnt = 0;
        double anchor = 0, dbsum = 0;
        for (int t = 0; t <= n; ++t) {
            bool v = t < n && !isnan(mf[t]);
            bool split = false, end = false;
            if (start >= 0) {
                if (!v) { if (++gap >= 6 || t == n) end = true; }
                else {
                    gap = 0;
                    dev = fabs(mf[t] - anchor) > 0.8 ? dev + 1 : 0;
                    if (dev >= 4) split = true;
                }
            }
            if ((end || split) && start >= 0) {
                int stop = split ? t - dev + 1 : last + 1;
                int k = 0;
                double dsum = 0;
                for (int j = start; j < stop; ++j) if (!isnan(mf[j])) { buf[k++] = mf[j]; dsum += vdb[j]; }
                if (stop - start >= 8 && k >= 6) {
                    qsort(buf, k, sizeof(float), cmp_f);
                    struct note *nt = &notes[nn++];
                    nt->t = start / FPS;
                    nt->dur = (stop - start) / FPS;
                    nt->midi = k % 2 ? buf[k / 2] : 0.5f * (buf[k / 2 - 1] + buf[k / 2]);
                    nt->vel = (float)fmin(fmax((dsum / k - vlo) / fmax(vhi - vlo, 1e-6), 0), 1);
                }
                start = -1;
                if (split) { start = t - dev + 1; anchor = mf[start]; dev = 0; last = t; cnt = 1; }
            }
            if (v && start < 0) { start = t; anchor = mf[t]; cnt = 1; gap = 0; dev = 0; }
            else if (v && !split) { anchor += (mf[t] - anchor) * (cnt < 5 ? 1.0 / ++cnt : 0.15); }
            if (v) last = t;
            (void)dbsum;
        }
    }
    free(buf);
    /* melody height (0..1 across the song's vocal range, held through gaps)
     * and voice presence */
    float *mel = malloc(sizeof(float) * n), *voice = malloc(sizeof(float) * n), *vtmp = malloc(sizeof(float) * n);
    {
        float held = q0 ? (float)plo : 0;
        for (int t = 0; t < n; ++t) if (!isnan(mf[t])) { held = mf[t]; break; }
        /* the phrase's own centre: a 4 s weighted mean over sung frames */
        float *wm = malloc(sizeof(float) * n), *ww = malloc(sizeof(float) * n);
        float *cm = malloc(sizeof(float) * n), *cw = malloc(sizeof(float) * n);
        for (int t = 0; t < n; ++t) { bool v = !isnan(mf[t]); wm[t] = v ? mf[t] : 0; ww[t] = v; }
        gaussian_filter1d(wm, n, 2.0 * FPS, cm);
        gaussian_filter1d(ww, n, 2.0 * FPS, cw);
        double centre = 0.5 * (plo + phi);
        for (int t = 0; t < n; ++t) {
            if (!isnan(mf[t])) held = mf[t];
            if (cw[t] > 0.02) centre = cm[t] / cw[t];
            /* height: mostly relative to the phrase (+-7 semitones), partly
             * absolute across the song's vocal range */
            double rel = 0.5 + 0.5 * fmin(fmax((held - centre) / 7.0, -1), 1);
            double ab = fmin(fmax((held - plo) / fmax(phi - plo, 1e-6), 0), 1);
            vtmp[t] = (float)(0.6 * rel + 0.4 * ab);
        }
        free(wm); free(ww); free(cm); free(cw);
        gaussian_filter1d(vtmp, n, 0.05 * FPS, mel);
        for (int t = 0; t < n; ++t) vtmp[t] = !isnan(mf[t]) ? voc01[t] : 0;
        gaussian_filter1d(vtmp, n, 0.06 * FPS, voice);
    }
    free(vtmp);
    free(vdb_voiced);
    free(mv);

    /* ---- intensity (export_music.py): mood vigor, its local trend, tempo */
    const struct mood *md = in->mood;
    float *intensity = malloc(sizeof(float) * nc);
    {
        double *vig = malloc(sizeof(double) * (md->n + 1));
        float *vf = malloc(sizeof(float) * (md->n + 1)), *loc = malloc(sizeof(float) * (md->n + 1));
        for (int i = 0; i < md->n; ++i) vf[i] = (float)(vig[i] = 0.5 * (1 - md->relaxed[i]) + 0.5 * md->aggressive[i]);
        double track = median_d(vig, md->n);
        double step = md->n > 1 ? md->t[1] - md->t[0] : 1;
        gaussian_filter1d(vf, md->n, md->n > 1 ? 6 / step : 1, loc);
        /* Perceived tempo: the beat tracker can lock to half time; take
         * double when the kicks come that fast. */
        double span = nk > 1 ? kick_t[nk - 1] - kick_t[0] : duration;
        double kps = nk > 1 ? (nk - 1) / fmax(span, 1) : 0;
        double perceived = bpm_raw < 100 && kps >= 0.7 * 2 * bpm_raw / 60 ? 2 * bpm_raw : bpm_raw;
        double tempo = fmin(fmax((perceived - 70) / 90, 0), 1);
        /* Absolute drive: how loud the master is and how often it kicks. */
        double loud = fmin(fmax((in->lufs + 10) / 4.5, 0), 1);
        double kick_rate = fmin(fmax((kps - 1.2) / 0.9, 0), 1);
        for (int c = 0; c < nc; ++c) {
            double t = c / 25.0, l;
            if (t <= md->t[0]) l = loc[0];
            else if (t >= md->t[md->n - 1]) l = loc[md->n - 1];
            else {
                int i = (int)((t - md->t[0]) / step);
                if (i >= md->n - 1) i = md->n - 2;
                double u = (t - md->t[i]) / (md->t[i + 1] - md->t[i]);
                l = loc[i] + (loc[i + 1] - loc[i]) * u;
            }
            double mv = 0.6 * track + 0.4 * l;
            double x = 0.35 * mv + 0.2 * tempo + 0.25 * loud + 0.2 * kick_rate;
            intensity[c] = (float)fmin(fmax(0.3 + 0.7 * x, 0), 1);
        }
        if (verbose)
            fprintf(stderr, "intensity terms: mood %.2f, tempo %.0f bpm -> %.2f, loudness %.1f LUFS -> %.2f, "
                            "%.2f kicks/s -> %.2f\n", track, perceived, tempo, in->lufs, loud, kps, kick_rate);
        free(vig);
        free(vf);
        free(loc);
    }

    /* ---- music track */
    fprintf(music, "fps 25\n");
    for (int c = 0; c < nc; ++c) {
        int i = c * 4;
        fprintf(music, "c %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f\n", energy[i], tension[i], drive[i],
                dens01[i], bright[i], bass01[i], voc01[i], intensity[c], mel[i], voice[i]);
    }
    for (int i = 0; i < nk; ++i) fprintf(music, "k %.3f %.3f\n", kick_t[i], strength[i]);
    for (int i = 0; i < nh; ++i) fprintf(music, "h %.3f %.3f\n", hp[i] / FPS, hstr[i]);
    for (int i = 0; i < nbar; ++i)
        if (is_drop[i]) {
            if (cut[i] < impact[i]) fprintf(music, "g %.3f\n", cut[i]);
            if (hyper_of[i] < 0) fprintf(music, "d %.3f\n", impact[i]);
        }
    for (int i = 0; i < nbar; ++i) if (is_lift[i]) fprintf(music, "l %.3f\n", impact[i]);
    for (int h = 0; h < nhy; ++h) /* the charge starts with the brief drop */
        fprintf(music, "b %.3f\ny %.3f\nY %.3f\n", hy[h].brief, hy[h].brief, hy[h].release);
    for (int i = 0; i < nn; ++i)
        fprintf(music, "n %.3f %.3f %.2f %.3f\n", notes[i].t, notes[i].dur, notes[i].midi, notes[i].vel);

    if (json) {
        fprintf(json, "{\"duration\": %.3f, \"bpm\": %.2f, \"bpm_raw\": %.2f,\n \"beats\": [", duration, bpm, bpm_raw);
        for (int i = 0; i < bt->nbeats; ++i) fprintf(json, "%s%.3f", i ? ", " : "", bt->beats[i]);
        fprintf(json, "],\n \"downbeats\": [");
        for (int i = 0; i < bt->ndownbeats; ++i) fprintf(json, "%s%.3f", i ? ", " : "", bt->downbeats[i]);
        fprintf(json, "],\n \"kicks\": [");
        for (int i = 0; i < nk; ++i) fprintf(json, "%s{\"t\": %.3f, \"strength\": %.4f}", i ? ", " : "", kick_t[i], strength[i]);
        fprintf(json, "],\n \"hats\": %d,\n \"drops\": [", nh);
        int q = 0;
        for (int i = 0; i < nbar; ++i) if (is_drop[i] && hyper_of[i] < 0) fprintf(json, "%s%.3f", q++ ? ", " : "", impact[i]);
        fprintf(json, "],\n \"hypernovas\": [");
        for (int h = 0; h < nhy; ++h)
        {
            double c = hy[h].brief;
            for (int i = 0; i < nbar; ++i) if (hyper_of[i] == h) c = cut[i];
            fprintf(json, "%s{\"cut\": %.3f, \"brief\": %.3f, \"release\": %.3f}", h ? ", " : "", c, hy[h].brief,
                    hy[h].release);
        }
        fprintf(json, "],\n \"cuts\": [");
        q = 0;
        for (int i = 0; i < nbar; ++i) if (is_drop[i] && hyper_of[i] < 0) fprintf(json, "%s%.3f", q++ ? ", " : "", cut[i]);
        fprintf(json, "],\n \"lifts\": [");
        q = 0;
        for (int i = 0; i < nbar; ++i) if (is_lift[i]) fprintf(json, "%s%.3f", q++ ? ", " : "", impact[i]);
        fprintf(json, "],\n \"sections\": [");
        for (int s = 0; s < nsec; ++s)
            fprintf(json, "%s{\"label\": \"%s\", \"start\": %.3f, \"end\": %.3f}", s ? ", " : "",
                    section_names[sec[s].label], sec[s].start, sec[s].end);
        fprintf(json, "],\n \"notes\": [");
        for (int i = 0; i < nn; ++i)
            fprintf(json, "%s{\"t\": %.3f, \"dur\": %.3f, \"midi\": %.2f, \"vel\": %.3f}", i ? ", " : "",
                    notes[i].t, notes[i].dur, notes[i].midi, notes[i].vel);
        fprintf(json, "],\n \"mood\": {\"t\": [");
        for (int i = 0; i < md->n; ++i) fprintf(json, "%s%.3f", i ? ", " : "", md->t[i]);
        fprintf(json, "], \"relaxed\": [");
        for (int i = 0; i < md->n; ++i) fprintf(json, "%s%.4f", i ? ", " : "", md->relaxed[i]);
        fprintf(json, "], \"aggressive\": [");
        for (int i = 0; i < md->n; ++i) fprintf(json, "%s%.4f", i ? ", " : "", md->aggressive[i]);
        fprintf(json, "]}}\n");
    }
    if (verbose) {
        float imin = 1, imax = 0, *is = malloc(sizeof(float) * nc);
        for (int c = 0; c < nc; ++c) { imin = fminf(imin, intensity[c]); imax = fmaxf(imax, intensity[c]); is[c] = intensity[c]; }
        fprintf(stderr, "bpm %.1f (%d beats, %d downbeats); %d kicks, %d hats; intensity %.2f..%.2f (median %.2f)\n",
                bpm, bt->nbeats, bt->ndownbeats, nk, nh, imin, imax, percentile(is, nc, 50));
        free(is);
        fprintf(stderr, "melody: %d vocal notes, %.1f%% of frames voiced, range MIDI %.0f-%.0f\n", nn,
                100.0 * nvoiced / n, plo, phi);
        for (int i = 0; i < nbar; ++i)
            if (hyper_of[i] >= 0)
                fprintf(stderr, "  hypernova: build-up holds its breath at %.3f, brief drop and charge from %.3f, release at %.3f\n",
                        cut[i], hy[hyper_of[i]].brief, hy[hyper_of[i]].release);
        for (int i = 0; i < nbar; ++i)
            if ((is_drop[i] && hyper_of[i] < 0) || is_lift[i]) {
                fprintf(stderr, "  %s at %.3f (bar %.2f)", is_drop[i] ? "drop" : "beat entry", impact[i], bars[i].start);
                if (is_drop[i] && cut[i] < impact[i]) fprintf(stderr, ", build-up cuts out at %.3f", cut[i]);
                fprintf(stderr, "\n");
            }
        for (int s = 0; s < nsec; ++s)
            fprintf(stderr, "  %7.2f-%7.2f  %s\n", sec[s].start, sec[s].end, section_names[sec[s].label]);
    }

    free(loud);
    for (int s = 0; s < NSTEMS; ++s) free(sdb[s]);
    free(kick_env); free(top_env); free(centroid); free(low_db);
    free(kick_t); free(kraw); free(klev); free(a01); free(b01); free(strength);
    free(t0); free(t1); free(t2); free(mix3); free(energy); free(drive); free(density);
    free(hp); free(hraw); free(hstr); free(bright); free(bs); free(bars); free(E); free(D);
    free(bden); free(dens); free(br); free(cand); free(score); free(kept); free(is_drop); free(is_lift); free(reentry); free(dip); free(hyper_of);
    free(label); free(E4); free(sec); free(tension); free(ibi); free(ibm);
    free(dens01); free(bass01); free(voc01); free(intensity);
    free(mf); free(mraw); free(notes); free(mel); free(voice); free(impact); free(cut);
    return !ferror(music) && (!json || !ferror(json));
}
