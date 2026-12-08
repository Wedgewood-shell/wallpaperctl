#include "video.h"
#include "graphics.h"

#include <EGL/eglext.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* music.txt, one record per line:
 *   fps F
 *   c ENERGY TENSION DRIVE DENSITY BRIGHTNESS BASS VOCALS INTENSITY MELODY VOICE
 *   k T STRENGTH   kick          h T STRENGTH   hi-hat or snare
 *   g T            build-up cut-out (held breath until the next drop)
 *   b T, y T, Y T  hypernova: brief drop, charge start, release
 *   d T            drop          l T            beat entry
 *   n T DUR MIDI VELOCITY        sung note
 * Older tracks with fewer curve columns still load. */
struct event { double t; float strength, midi, dur; char type; };

struct track {
    double fps;
    float (*curve)[10];
    int ncurve;
    struct event *events;
    int nevents;
};

static int by_time(const void *a, const void *b)
{
    double x = ((const struct event *)a)->t, y = ((const struct event *)b)->t;
    return (x > y) - (x < y);
}

static bool load(const char *path, struct track *tr)
{
    FILE *f = fopen(path, "r");
    if (!f) { perror(path); return false; }
    char line[256];
    int cap_c = 0, cap_e = 0, lineno = 0;
    bool ok = true;
    *tr = (struct track){0};
    while (ok && fgets(line, sizeof(line), f)) {
        ++lineno;
        float v[10] = {0, 0, 0, 0, 0, 0, 0, 1, 0.5f, 0};
        double t;
        if (sscanf(line, "fps %lf", &tr->fps) == 1) continue;
        if (line[0] == 'c' && sscanf(line + 1, "%f %f %f %f %f %f %f %f %f %f", v, v + 1, v + 2, v + 3, v + 4,
                                     v + 5, v + 6, v + 7, v + 8, v + 9) >= 5) {
            if (tr->ncurve == cap_c) {
                cap_c = cap_c ? cap_c * 2 : 1024;
                void *p = realloc(tr->curve, (size_t)cap_c * sizeof(*tr->curve));
                if (!p) { ok = false; break; }
                tr->curve = p;
            }
            memcpy(tr->curve[tr->ncurve++], v, sizeof(v));
            continue;
        }
        struct event e = {0};
        if ((line[0] == 'n' && sscanf(line + 1, "%lf %f %f %f", &t, &e.dur, &e.midi, &e.strength) == 4) ||
            ((line[0] == 'k' || line[0] == 'h') && sscanf(line + 1, "%lf %f", &t, &e.strength) == 2) ||
            (strchr("dlgbyY", line[0]) && line[0] && sscanf(line + 1, "%lf", &t) == 1)) {
            e.t = t;
            e.type = line[0];
            if (tr->nevents == cap_e) {
                cap_e = cap_e ? cap_e * 2 : 512;
                void *p = realloc(tr->events, (size_t)cap_e * sizeof(*tr->events));
                if (!p) { ok = false; break; }
                tr->events = p;
            }
            tr->events[tr->nevents++] = e;
            continue;
        }
        if (line[0] != '\n' && line[0] != '#') {
            fprintf(stderr, "%s:%d: unrecognized record\n", path, lineno);
            ok = false;
        }
    }
    fclose(f);
    if (ok && (!(tr->fps > 0) || !tr->ncurve)) {
        fprintf(stderr, "%s: no curve samples\n", path);
        ok = false;
    }
    if (ok) qsort(tr->events, tr->nevents, sizeof(*tr->events), by_time);
    return ok;
}

static struct music sample(const struct track *tr, double t)
{
    double x = t * tr->fps;
    int i = (int)floor(x);
    double u = x - i;
    if (i < 0) { i = 0; u = 0; }
    if (i >= tr->ncurve - 1) { i = tr->ncurve - 1; u = 0; }
    const float *a = tr->curve[i], *b = tr->curve[i + 1 < tr->ncurve ? i + 1 : i];
    float v[10];
    for (int k = 0; k < 10; ++k) v[k] = (float)(a[k] + (b[k] - a[k]) * u);
    return (struct music){v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7], v[8], v[9]};
}

bool render_video(const char *music_path, int width, int height, int fps, const struct settings *cfg)
{
    if (isatty(STDOUT_FILENO)) {
        fprintf(stderr, "refusing to write raw video to a terminal; pipe it into ffmpeg\n");
        return false;
    }
    struct track tr = {0};
    struct graphics *g = calloc(1, sizeof(*g));
    struct sim *s = malloc(sizeof(*s));
    uint8_t *pixels = malloc((size_t)width * height * 4);
    struct target target = {0};
    EGLSurface surface = EGL_NO_SURFACE;
    bool ok = false;
    if (!load(music_path, &tr) || !g || !s || !pixels) goto done;
    sim_init(s, cfg, 1);
    if (!graphics_egl(g, EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, EGL_PBUFFER_BIT)) goto done;
    const EGLint attrs[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE};
    surface = eglCreatePbufferSurface(g->display, g->config, attrs);
    if (surface == EGL_NO_SURFACE || !eglMakeCurrent(g->display, surface, surface, g->context) ||
        !graphics_setup(g)) goto done;

    double duration = (tr.ncurve - 1) / tr.fps;
    int frames = (int)ceil(duration * fps), next = 0;
    for (int i = 0; i < frames; ++i) {
        double t = (double)(i + 1) / fps;
        float kicks[16], hats[16];
        int nk = 0, nh = 0, drops = 0, lifts = 0;
        for (; next < tr.nevents && tr.events[next].t <= t; ++next) {
            const struct event *e = &tr.events[next];
            if (e->type == 'k' && nk < 16) kicks[nk++] = e->strength;
            else if (e->type == 'h' && nh < 16) hats[nh++] = e->strength;
            else if (e->type == 'd') ++drops;
            else if (e->type == 'l') ++lifts;
            else if (e->type == 'g') sim_cut(s);
            else if (e->type == 'b') sim_brief(s);
            else if (e->type == 'y') sim_charge(s);
            else if (e->type == 'Y') sim_release(s);
            else if (e->type == 'n') sim_note(s, e->midi, e->strength, e->dur);
        }
        struct music m = sample(&tr, t);
        sim_music(s, &m, kicks, nk, hats, nh, drops, lifts);
        sim_step(s, 1.0 / fps);
        if (!graphics_frame(g, s, &target, width, height)) goto done;
        glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        if (glGetError() != GL_NO_ERROR || fwrite(pixels, 4, (size_t)width * height, stdout) != (size_t)width * height) goto done;
        if (i % (fps * 10) == 0) fprintf(stderr, "frame %d/%d (%.0f%%)\n", i, frames, 100.0 * i / frames);
    }
    ok = fflush(stdout) == 0;
    fprintf(stderr, "rendered %d frames\n", frames);

done:
    if (g && g->context != EGL_NO_CONTEXT && eglGetCurrentContext() == g->context) graphics_release(&target);
    else frame_free(&target.frame);
    if (g && surface != EGL_NO_SURFACE) eglDestroySurface(g->display, surface);
    if (g) graphics_close(g);
    free(g);
    free(s);
    free(pixels);
    free(tr.curve);
    free(tr.events);
    return ok;
}
