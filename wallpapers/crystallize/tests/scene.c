#include "scene.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static struct sim a, b;

static void check_layout(int w, int h)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame f = {0};
    assert(frame_layout(&f, w, h, &cfg));
    assert(f.cols > 0 && f.rows > 0 && f.n == f.cols * f.rows);
    if (w >= f.cw) assert(f.ox >= 0 && f.ox + f.cols * f.cw <= w);
    if (h >= f.ch) assert(f.oy >= 0 && f.oy + f.rows * f.ch <= h);
    sim_init(&a, &cfg, 7);
    for (int i = 0; i < 90; ++i) sim_step(&a, 1 / 60.0);
    scene_render(&a, &f);
    int ink = 0;
    for (int i = 0; i < f.n; ++i) {
        assert(f.out_g[i] < NGLYPHS && f.out_t[i] < NTINTS);
        assert(isfinite(f.glow[i]) && f.glow[i] > -1e-4f); /* rolling sums, as in JS */
        ink += f.out_g[i] != 0;
    }
    if (w >= 400 && h >= 300) assert(ink > f.n / 20);
    frame_free(&f);
}

static void same_frames(void)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame fa = {0}, fb = {0};
    assert(frame_layout(&fa, 1920, 1080, &cfg) && frame_layout(&fb, 1920, 1080, &cfg));
    sim_init(&a, &cfg, 42);
    sim_init(&b, &cfg, 42);
    for (int i = 0; i < 400; ++i) {
        sim_step(&a, 1 / 100.0);
        sim_step(&b, 1 / 100.0);
        if (i % 37) continue;
        scene_render(&a, &fa);
        scene_render(&b, &fb);
        assert(!memcmp(fa.out_g, fb.out_g, fa.n) && !memcmp(fa.out_t, fb.out_t, fa.n));
        assert(!memcmp(fa.glow, fb.glow, fa.n * sizeof(float)));
    }
    frame_free(&fa);
    frame_free(&fb);
}

/* Over two minutes at 60 Hz, strikes recur at the configured rate and the
 * bolt pool never saturates (the original keeps an unbounded list). */
static void long_run(void)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame f = {0};
    assert(frame_layout(&f, 1920, 1200, &cfg));
    sim_init(&a, &cfg, 3);
    int strikes = 0, peak = 0;
    bool striking = false;
    for (int i = 0; i < 120 * 60; ++i) {
        sim_step(&a, 1 / 60.0);
        bool now = false;
        for (int k = 0; k < a.nbolts; ++k) now |= a.bolts[k].nstrokes != 0;
        strikes += now && !striking;
        striking = now;
        if (a.nbolts > peak) peak = a.nbolts;
        if (i % 600 == 0) scene_render(&a, &f);
    }
    /* strike rate 7: ~3.7 s to full charge from 0.05, firing at 0.8..1.0 */
    assert(strikes >= 30 && strikes <= 50);
    assert(peak < MAX_BOLTS);
    printf("long run: %d strikes in 120 s, at most %d concurrent bolts\n", strikes, peak);
    frame_free(&f);
}


static int strike_count(const struct sim *s)
{
    int n = 0;
    for (int k = 0; k < s->nbolts; ++k) n += s->bolts[k].nstrokes != 0;
    return n;
}

/* Music playing at a steady groove, with these kicks since the last step. */
static void groove(struct sim *s, float bass, const float *kicks, int n)
{
    struct music m = {.energy = 0.55f + 0.45f * bass, .drive = 1, .intensity = 1};
    sim_music(s, &m, kicks, n, NULL, 0, 0, 0);
}

static void kicks_drive_lightning(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 9);
    /* With music playing and no kicks, the timed strikes pause. */
    for (int i = 0; i < 20 * 60; ++i) {
        groove(&a, 0.2f, NULL, 0);
        sim_step(&a, 1 / 60.0);
        assert(strike_count(&a) == 0);
    }
    /* A strong kick strikes at full power; a second within 0.35 s only arcs. */
    float strong = 1, weak = 0.3f;
    int before = a.nbolts;
    groove(&a, 1, &strong, 1);
    sim_step(&a, 1 / 60.0);
    assert(strike_count(&a) == 1);
    for (int k = 0; k < a.nbolts; ++k)
        if (a.bolts[k].nstrokes) assert(a.bolts[k].power == 1 && a.bolts[k].light > 1.8f);
    groove(&a, 1, &strong, 1);
    sim_step(&a, 1 / 60.0);
    assert(strike_count(&a) == 1 && a.nbolts > before);
    /* Weak kicks add arcs, never strikes; strikes scale with kick strength. */
    for (int i = 0; i < 60; ++i) { groove(&a, 0.3f, NULL, 0); sim_step(&a, 1 / 60.0); }
    assert(strike_count(&a) == 0);
    before = a.nbolts;
    groove(&a, 0.3f, &weak, 1);
    sim_step(&a, 1 / 60.0);
    assert(strike_count(&a) == 0 && a.nbolts > before);
    float soft = STRONG_KICK;
    groove(&a, 0.6f, &soft, 1);
    sim_step(&a, 1 / 60.0);
    for (int k = 0; k < a.nbolts; ++k)
        if (a.bolts[k].nstrokes) assert(a.bolts[k].power < 0.6f);
    assert(strike_count(&a) == 1);
    puts("kicks drive lightning");
}

/* Rings wind up through a build-up (no reversals), stop dead on the drop,
 * stay stopped until the next kick, then spin up again. */
static void rings_build_stop_restart(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 5);
    struct music m = {.energy = 0.3f, .drive = 0.8f, .density = 0.6f, .bass = 0.5f, .intensity = 1};
    float dir = a.rings[0].direction;
    for (int i = 0; i < 60; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    float quiet = fabsf(a.rings[0].velocity);
    for (int i = 0; i < 12 * 60; ++i) {               /* 12 s build-up to full energy */
        m.tension = i / (12 * 60.0f);
        m.energy = 0.3f + 0.7f * m.tension;
        float kick = 0.5f, hat = 0.6f;
        sim_music(&a, &m, &kick, i % 23 == 0, &hat, i % 11 == 0, 0, 0);
        sim_step(&a, 1 / 60.0);
        assert(a.rings[0].direction == dir);
    }
    float wound = fabsf(a.rings[0].velocity);
    assert(wound > 8 * quiet);
    m.tension = 0;
    sim_music(&a, &m, NULL, 0, NULL, 0, 1, 0);         /* the drop */
    sim_step(&a, 1 / 60.0);
    double lights[NRINGS];
    for (int r = 0; r < NRINGS; ++r) lights[r] = a.rings[r].light;
    for (int i = 0; i < 40; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    for (int r = 0; r < NRINGS; ++r) {
        assert(a.rings[r].stopped && fabsf(a.rings[r].velocity) < 1e-3f);
        assert(a.rings[r].light - lights[r] < 1e-3);  /* the lights stopped too */
    }
    assert(a.calm == 1);
    float kick = 0.9f;
    sim_music(&a, &m, &kick, 1, NULL, 0, 0, 0);       /* next kick */
    for (int i = 0; i < 30; ++i) { sim_step(&a, 1 / 60.0); sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); }
    for (int r = 0; r < NRINGS; ++r) assert(!a.rings[r].stopped && fabsf(a.rings[r].velocity) > 2 * quiet);
    assert(a.calm < 0.3f && fabsf(a.rings[0].scale - 1) < 0.1f);
    printf("rings: %.2f rad/s quiet, %.2f wound up, 0 after the drop, %.2f half a second after the next kick\n",
           quiet, wound, fabsf(a.rings[0].velocity));
}

static double dust_radius(const struct sim *s)
{
    double r = 0;
    for (int k = 0; k < NDUST; ++k)
        r += sqrt(s->dust[k].p[0] * s->dust[k].p[0] + s->dust[k].p[1] * s->dust[k].p[1] + s->dust[k].p[2] * s->dust[k].p[2]);
    return r / NDUST;
}

/* Build-up: dust falls into the gem, gem and orbit squeeze, small gems feed
 * arcs. Drop: supernova (dust blast, shockwave, gem and orbit burst). */
static void supernova(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 11);
    struct music m = {.energy = 0.5f, .drive = 0.8f, .density = 0.5f, .bass = 0.5f, .intensity = 1};
    for (int i = 0; i < 120; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    double idle = dust_radius(&a);
    int arcs = 0;
    for (int i = 0; i < 10 * 60; ++i) {
        m.tension = i / 600.0f;
        sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
        sim_step(&a, 1 / 60.0);
        for (int k = 0; k < a.nbolts; ++k) arcs += a.bolts[k].type == 4 && a.bolts[k].age <= 1.5f / 60;
    }
    double pulled = 0;
    for (int k = 0; k < NDUST; ++k) {
        const struct dust *d = &a.dust[k];
        double r = sqrt(d->p[0] * d->p[0] + d->p[1] * d->p[1] + d->p[2] * d->p[2]);
        double radial = (d->p[0] * d->v[0] + d->p[1] * d->v[1] + d->p[2] * d->v[2]) / (r + 1e-9);
        pulled += radial < 0;
    }
    assert(pulled > 0.8 * NDUST && arcs >= 5);
    assert(a.gem_scale < 0.9f && a.shard_scale < 0.6f);
    m.tension = 0;
    sim_music(&a, &m, NULL, 0, NULL, 0, 1, 0);
    sim_step(&a, 1 / 60.0);
    for (int i = 0; i < 9; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    assert(a.shock_age > 0 && a.gem_scale > 1.05f && a.shard_scale > 1.1f);
    double blast = dust_radius(&a);
    for (int i = 0; i < 4 * 60; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    assert(a.shock_age < 0 && fabsf(a.gem_scale - 1) < 0.02f && fabsf(a.shard_scale - 1) < 0.05f);
    struct frame f = {0};
    assert(frame_layout(&f, 1280, 720, &cfg));
    scene_render(&a, &f);
    frame_free(&f);
    printf("supernova: dust mean radius %.1f idle, %d%% falling in at the drop, %.1f just after; %d shard arcs\n",
           idle, (int)(100 * pulled / NDUST), blast, arcs);
}

/* Motes at the height of the sung pitch glow: high notes light the top of
 * the cloud, low notes the bottom. */
static double mote_glow_balance(float melody)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame f = {0};
    assert(frame_layout(&f, 1920, 1080, &cfg));
    sim_init(&a, &cfg, 21);
    struct music m = {.energy = 0.4f, .drive = 0.5f, .intensity = 0.6f, .melody = melody, .voice = 0.8f};
    for (int i = 0; i < 90; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    double balance[2] = {0};
    for (int pass = 0; pass < 2; ++pass) {
        if (pass) a.mel_on = 0;
        scene_render(&a, &f);
        for (int i = 0; i < f.n; ++i) {
            if (f.mat[i] != 4 /* M_POINT */ || f.vb[i] < 0.5f) continue;
            balance[pass] += (i / f.cols < f.rows / 2 ? 1 : -1) * f.va[i];
        }
    }
    frame_free(&f);
    return balance[0] - balance[1];
}

/* Track one mote with a fixed pitch: it must visit all four sides of the
 * gem, not just slide across the same row. */
static void melody_orbit(void)
{
    struct settings cfg;
    settings_default(&cfg);
    cfg.size = 50; /* keep all four test positions inside the viewport */
    struct frame f = {0};
    assert(frame_layout(&f, 1920, 1080, &cfg));
    sim_init(&a, &cfg, 21);
    struct music m = {.intensity = 0.6f, .melody = 0.5f, .voice = 0.8f};
    sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
    for (size_t i = 0; i < sizeof(a.motes) / sizeof(a.motes[0]); ++i)
        a.motes[i] = (struct mote){.rho = 100}; /* keep the rest offscreen */
    a.motes[0] = (struct mote){.rho = 4.0f, .w = 0.2f, .tw = 1.0f};
    for (int q = 0; q < 4; ++q) {
        a.phase = q * acos(0.0) / (a.motes[0].w * 4.5);
        scene_render(&a, &f);
        int i = 0;
        while (i < f.n && (f.mat[i] != 4 /* M_POINT */ || f.vb[i] < 0.5f)) ++i;
        assert(i < f.n);
        int x = i % f.cols - f.cols / 2, y = i / f.cols - f.rows / 2;
        assert(q == 0 ? x > 10 : q == 1 ? y < -10 : q == 2 ? x < -10 : y > 10);
    }

    /* At the same screen height, only the mote outside the rings responds. */
    a.phase = 0;
    a.motes[1] = (struct mote){.rho = 1.3f};
    scene_render(&a, &f);
    int inner = -1, outer = -1;
    for (int i = 0; i < f.n; ++i) {
        if (f.mat[i] != 4 /* M_POINT */ || f.vb[i] < 0.5f) continue;
        if (inner < 0) inner = i;
        else outer = i;
    }
    assert(inner >= 0 && outer >= 0 && inner / f.cols == outer / f.cols);
    double cells_per_unit = f.focal / (f.cw * a.cam_d);
    assert(outer % f.cols - f.cols * 0.5 > 5.0 * cells_per_unit);
    float base_inner = f.va[inner], base_outer = f.va[outer];
    a.mel_on = 1;
    scene_render(&a, &f);
    assert(f.va[inner] == base_inner && f.va[outer] > base_outer + 0.2f);
    frame_free(&f);
}

static void melody_glow(void)
{
    melody_orbit();
    double high = mote_glow_balance(0.95f), low = mote_glow_balance(0.05f);
    assert(high > 1 && low < -1);
    assert(a.lean_rise < 0);  /* the picture sank with the low tune */
    printf("melody: only outer motes react; top-minus-bottom glow shifts %+.2f on high notes, %+.2f on low\n", high, low);
}

/* Calm songs neither implode nor go supernova at a drop. */
static void calm_drop(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 5);
    struct music m = {.energy = 0.5f, .tension = 1, .drive = 0.6f, .intensity = 0.41f};
    for (int i = 0; i < 60; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    assert(a.pull == 0);
    sim_music(&a, &m, NULL, 0, NULL, 0, 1, 0);
    sim_step(&a, 1 / 60.0);
    assert(a.shock_age < 0 && a.shard_glow == 0);
    puts("calm drop: no implosion, no supernova at intensity 0.41");
}

/* Each bass kick pumps the rings: thrown out a little and shoved forward,
 * then back before the next beat. */
static void bass_pump(void)
{
    struct settings cfg;
    settings_default(&cfg);
    struct music m = {.energy = 0.6f, .drive = 0.7f, .bass = 0.9f, .intensity = 0.9f};
    double travel[2];
    float peak = 0, after = 0;
    for (int run = 0; run < 2; ++run) {
        sim_init(&a, &cfg, 9);
        for (int i = 0; i < 60; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
        double a0 = a.rings[0].angle;
        float kick = 0.9f;
        sim_music(&a, &m, run ? &kick : NULL, run, NULL, 0, 0, 0);
        sim_step(&a, 1 / 60.0);
        for (int i = 0; i < 36; ++i) {
            sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
            sim_step(&a, 1 / 60.0);
            if (run && a.rings[0].scale > peak) peak = a.rings[0].scale;
        }
        travel[run] = fabs(a.rings[0].angle - a0);
        after = a.rings[0].scale;
    }
    assert(peak > 1.04f && after < 1.015f && travel[1] > travel[0] * 1.3);
    printf("bass pump: inner ring out to %.3f and back to %.3f in 0.6 s, %.0f%% more travel\n", peak, after,
           100 * (travel[1] / travel[0] - 1));
}

/* Hypernova: after the brief drop, the small gems charge the gem with golden
 * lightning (and nothing falls in); the release is a golden shockwave, then
 * the gold fades. */
static void hypernova(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 17);
    struct music m = {.energy = 0.95f, .tension = 0.7f, .drive = 0.9f, .bass = 0.8f, .intensity = 0.93f};
    for (int i = 0; i < 60; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    sim_cut(&a);  /* the build-up holds its breath before the brief drop */
    for (int i = 0; i < 30; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    assert(a.hushed && a.hush > 0.9f);
    sim_brief(&a);
    sim_charge(&a);
    int gold_bolts = 0;
    for (int i = 0; i < 144; ++i) {
        sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
        sim_step(&a, 1 / 60.0);
        for (int k = 0; k < a.nbolts; ++k) gold_bolts += a.bolts[k].gold && a.bolts[k].age < 1 / 60.0f + 1e-4f;
    }
    float charged = a.gold;
    assert(a.hyper && !a.hushed && charged > 0.7f && gold_bolts > 15 && a.pull == 0);  /* no infall */
    sim_release(&a);
    m.tension = 0;
    sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
    sim_step(&a, 1 / 60.0);
    assert(!a.hyper && a.shock_gold && a.shock_age >= 0 && a.shock_power > 1.2f && a.gold > 0.95f);
    for (int i = 0; i < 360; ++i) { sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0); sim_step(&a, 1 / 60.0); }
    assert(a.gold < 0.15f && !a.shock_gold);
    for (int k = 0; k < a.nbolts; ++k) assert(!a.bolts[k].gold);  /* no golden lightning afterwards */
    printf("hypernova: %d golden bolts, gem %.0f%% gold at the release, shock power %.2f, back to blue after 6 s\n",
           gold_bolts, charged * 100, 1.6 * (0.4 + 0.6 * 0.93));
}

static void lock_mode(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 7);
    sim_init(&b, &cfg, 7);
    sim_set_lock(&a, true);
    sim_set_lock(&b, true);
    for (int i = 0; i < 24; ++i) sim_step(&a, 1 / 60.0);
    for (int i = 0; i < 48; ++i) sim_step(&b, 1 / 120.0);
    assert(a.lock_mix > 0.7 && a.lock_mix < 1);
    assert(fabs(a.lock_mix - b.lock_mix) < 1e-9);
    double pos = a.lock_mix, velocity = a.lock_velocity;
    sim_set_lock(&a, false);
    assert(a.lock_mix == pos && a.lock_velocity == velocity);
    for (int i = 0; i < 120; ++i) sim_step(&a, 1 / 60.0);
    assert(a.lock_mix == 0 && a.lock_velocity == 0);

    cfg.lock_mode = true;
    sim_init(&a, &cfg, 7);
    assert(a.lock_target && a.lock_mix == 1);
    double angle = a.rings[0].angle;
    for (int i = 0; i < 180; ++i) sim_step(&a, 1 / 60.0);
    assert(a.nbolts == 0 && fabs(a.phase - 0.18) < 1e-9);
    assert(a.rings[0].angle == angle && a.lock_ring_spin[0] > 0.1);

    struct frame f = {0};
    assert(frame_layout(&f, 1280, 720, &cfg));
    scene_render(&a, &f);
    int gem = 0, shards = 0, motes = 0, stars = 0, rings[NRINGS] = {0};
    for (int i = 0; i < f.n; ++i) {
        if (f.mat[i] == 1 /* M_CRYSTAL */) {
            assert(i % f.cols > f.cols / 2);
            ++gem;
        }
        if (f.mat[i] == 2 /* M_RING */) ++rings[f.fid[i]];
        if (f.mat[i] == 3 /* M_SHARD */) ++shards;
        if (f.mat[i] == 4 /* M_POINT */ && f.va[i] > 0) {
            if (f.vb[i] > 0.5f) ++motes;
            else ++stars;
        }
    }
    assert(gem > 100 && rings[0] > 0 && rings[1] > 0 && rings[2] > 0);
    assert(shards > 0 && motes > 0 && stars > 0);
    frame_free(&f);
    puts("lock mode: continuous easing, flat rings, corner crop, visible shards and dots");
}

static bool sim_finite(const struct sim *s)
{
    for (int i = 0; i < 9; ++i)
        if (!isfinite(s->view[i])) return false;
    return isfinite(s->mel_h) && isfinite(s->mel_hv) && isfinite(s->lean_rise) &&
           isfinite(s->lean_roll) && isfinite(s->bob);
}

/* A melody jumping between notes moves the melody spring's target. Frame times are uneven
 * on a real desktop: a hitch, or the first frame after
 * the compositor stops sending frames to a hidden wallpaper, gives a long step (capped at
 * 0.1 s). The state must stay finite, or every vertex becomes NaN and each triangle is
 * rasterised over the whole grid: a white screen at a few frames per second. */
static void uneven_frames_stay_finite(void)
{
    struct settings cfg;
    settings_default(&cfg);
    struct frame f = {0};
    assert(frame_layout(&f, 1920, 1200, &cfg));
    sim_init(&a, &cfg, 11);
    const double steps[] = {1 / 60.0, 0.1, 0.05, 1 / 30.0, 0.1, 0.1, 1 / 144.0, 0.07};
    for (int i = 0; i < 60 * 60; ++i) {
        /* A sung line jumping between low and high notes, with pauses. */
        struct music m = {.energy = 0.6f, .drive = 0.8f, .intensity = 0.9f,
                          .voice = (i / 45) % 4 == 3 ? 0 : 1, .melody = (i / 45) % 2 ? 0.95f : 0.05f};
        sim_music(&a, &m, NULL, 0, NULL, 0, 0, 0);
        sim_step(&a, steps[i % 8]);
        assert(sim_finite(&a));
        assert(a.mel_h > -0.1f && a.mel_h < 1.1f);
    }
    scene_render(&a, &f);
    frame_free(&f);
    puts("uneven frames: the melody spring stays finite with 0.1 s steps");
}

static void desktop_reaction(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 29);
    sim_desktop_start(&a);
    for (int i = 0; i < 1200; ++i) {
        sim_step(&a, 1.0 / 60);
        assert(a.nbolts == 0);
    }
    float idle = fabsf(a.rings[0].velocity);
    assert(a.phase < 3 && a.charge < 0.05f);
    /* A single input event and its idle-notification tail do nothing. */
    for (int i = 0; i < 60; ++i) {
        a.desktop.input = i < 8 ? 1 : i < 23 ? 0.25f : 0;
        sim_step(&a, 1.0 / 60);
        assert(a.rings[0].velocity == idle && a.charge < 0.05f && a.nbolts == 0);
    }
    /* Repeated moderate input charges the scene, but not enough for arcs. */
    for (int i = 0; i < 120; ++i) {
        a.desktop.input = i % 15 < 8 ? 1 : 0.25f;
        sim_step(&a, 1.0 / 60);
        assert(!a.desktop.overloaded && a.nbolts == 0);
    }
    float slow = fabsf(a.rings[0].velocity), heat = a.charge;
    a.desktop.input = 1;
    for (int i = 0; i < 60; ++i) {
        sim_step(&a, 1.0 / 60);
        assert(!a.desktop.overloaded && a.nbolts == 0);
    }
    for (int i = 0; a.nbolts == 0 && i < 100; ++i) sim_step(&a, 1.0 / 60);
    assert(slow > 2 * idle && fabsf(a.rings[0].velocity) > 2 * slow && a.charge > 2 * heat);
    assert(a.desktop.overloaded && a.nbolts > 0);
    for (int i = 0; i < a.nbolts; ++i) {
        const struct bolt *arc = &a.bolts[i];
        assert(arc->nlines == 2 && arc->has_end && arc->ring == NRINGS - 1);
        assert(arc->vertex == 0 || arc->vertex == 13);
        const float *start = arc->lines[0].p;
        const float *end = start + 3 * (arc->lines[0].n - 1);
        assert(hypot(hypot(end[0], end[1]), end[2]) > hypot(hypot(start[0], start[1]), start[2]) + 0.4);
        for (int j = 0; j < 3; ++j) assert(end[j] == arc->end[j]);
    }
    struct frame f = {0};
    assert(frame_layout(&f, 1600, 900, &cfg));
    scene_render(&a, &f);
    a.desktop.input = 0;
    for (int i = 0; i < 500; ++i) sim_step(&a, 1.0 / 60);
    assert(fabsf(a.rings[0].velocity) < 1.03f * idle);
    assert(!a.desktop.overloaded && a.nbolts == 0);

    sim_desktop_motion(&a, DESKTOP_WORKSPACES, 0.25, true);
    sim_step(&a, 1.0 / 60);
    assert(a.desktop.turn[DESKTOP_WORKSPACES].angle < -0.65);
    sim_desktop_motion(&a, DESKTOP_WORKSPACES, -0.25, true);
    for (int i = 0; i < 15; ++i) sim_step(&a, 1.0 / 60);
    assert(fabs(a.desktop.turn[DESKTOP_WORKSPACES].angle) < 0.001);

    for (int i = 1; i <= 30; ++i) sim_desktop_window(&a, i, true, false);
    sim_desktop_window(&a, 31, true, true);
    assert(a.desktop.count == 31 && a.desktop.windows[30].pending);
    sim_step(&a, 1.0 / 60);
    assert(a.nbolts == 1 && a.bolts[0].has_end && !a.desktop.windows[30].pending);
    assert(a.shake > 1.25f);
    for (int j = 0; j < 3; ++j)
        assert(fabs(a.bolts[0].end[j] - a.desktop.windows[30].impact[j]) < 1e-6);
    /* Closing a still-growing shard hits where it actually was drawn. */
    sim_desktop_window(&a, 31, true, true);
    sim_desktop_window(&a, 31, false, true);
    assert(a.desktop.count == 30 && a.desktop.ndepartures == 1);
    for (int j = 0; j < 3; ++j)
        assert(fabs(a.bolts[0].end[j] - a.desktop.departures[0].impact[j]) < 1e-6);
    sim_step(&a, 1.0 / 60);
    assert(a.nbolts == 2 && a.bolts[1].has_end && a.desktop.nfragments == 0);
    sim_step(&a, 1.0 / 60);
    scene_render(&a, &f);  /* bolt in flight */
    assert(a.desktop.ndepartures == 1 && a.desktop.nfragments == 0);
    for (int i = 0; i < 6; ++i) sim_step(&a, 1.0 / 60);
    assert(a.desktop.ndepartures == 0 && a.desktop.nfragments == 9);
    for (int i = 0; i < 9; ++i)
        for (int j = 0; j < 3; ++j)
            assert(fabs(a.desktop.fragments[i].impact[j] - a.bolts[1].end[j]) < 1e-6);
    scene_render(&a, &f);  /* fragments scatter and then stay as orbiting motes */
    for (int i = 0; i < 150; ++i) sim_step(&a, 1.0 / 60);
    scene_render(&a, &f);
    assert(a.nbolts == 0 && a.desktop.nfragments == 9);

    sim_desktop_window(&a, 17, false, true);
    assert(a.desktop.ndepartures == 1);
    sim_set_lock(&a, true);
    double angle = a.desktop.turn[DESKTOP_COLUMNS].angle;
    sim_desktop_motion(&a, DESKTOP_COLUMNS, -1, true);
    sim_desktop_window(&a, 32, true, true);
    sim_step(&a, 0.1);
    assert(a.desktop.count == 30 && !a.desktop.windows[29].pending);
    assert(a.desktop.turn[DESKTOP_COLUMNS].angle == angle);
    assert(a.desktop.ndepartures == 0 && a.desktop.nfragments == 9 && a.nbolts == 0);
    frame_free(&f);
    sim_desktop_stop(&a);
    puts("desktop reaction: input overload, strike birth and shatter, lock");
}

static void ring_half_turns(void)
{
    struct settings cfg;
    settings_default(&cfg);
    sim_init(&a, &cfg, 42);
    sim_init(&b, &cfg, 42);
    sim_desktop_start(&a);
    sim_desktop_start(&b);  /* control: same idle ring rotation, no half-turn */
    const double half = acos(-1);
    struct ring_flip *flip = &a.desktop.flip[DESKTOP_COLUMNS];
    sim_desktop_ring_flip(&a, DESKTOP_COLUMNS, FLIP_SHORTCUT, 0);
    /* Isolate the gem's shortcut tween without speeding up the base rings. */
    a.desktop.turn[DESKTOP_COLUMNS].target = -half;
    sim_step(&a, 0.1);
    sim_step(&b, 0.1);
    assert(fabs(a.desktop.turn[DESKTOP_COLUMNS].angle) < half * 0.40);
    assert(flip->progress < 0.15);
    for (int i = 0; i < 60; ++i) {
        double previous = flip->progress;
        sim_step(&a, 1.0 / 60);
        sim_step(&b, 1.0 / 60);
        assert(flip->progress >= previous && flip->progress <= 1);  /* no rebound or overshoot */
    }
    for (int r = 0; r < NRINGS; ++r) {
        assert(fabs(flip->angle[r]) == half);
        for (int j = 1; j < 9; j += 3)  /* local Y normals reverse, leaving the same plane */
            assert(fabs(a.ring_m[r][j] + b.ring_m[r][j]) < 1e-12);
    }

    flip = &a.desktop.flip[DESKTOP_WORKSPACES];
    sim_desktop_ring_flip(&a, DESKTOP_WORKSPACES, FLIP_DRAG, 0.4);
    double angles[NRINGS];
    for (int r = 0; r < NRINGS; ++r) {
        angles[r] = flip->angle[r];
        assert(fabs(angles[r]) == half * 0.4);
    }
    for (int i = 0; i < 25; ++i) sim_step(&a, 0.02);
    for (int r = 0; r < NRINGS; ++r) assert(flip->angle[r] == angles[r]);
    sim_desktop_ring_flip(&a, DESKTOP_WORKSPACES, FLIP_DRAG, -0.4);
    for (int r = 0; r < NRINGS; ++r) assert(flip->angle[r] == -angles[r]);
    sim_desktop_ring_flip(&a, DESKTOP_WORKSPACES, FLIP_RELEASE, 0);
    for (int i = 0; i < 25; ++i) sim_step(&a, 0.02);
    for (int r = 0; r < NRINGS; ++r) assert(flip->angle[r] == 0);
    sim_desktop_ring_flip(&a, DESKTOP_WORKSPACES, FLIP_DRAG, -0.8);
    sim_desktop_ring_flip(&a, DESKTOP_WORKSPACES, FLIP_RELEASE, -1);
    for (int i = 0; i < 25; ++i) sim_step(&a, 0.02);
    for (int r = 0; r < NRINGS; ++r) assert(fabs(flip->angle[r]) == half);
    sim_desktop_stop(&a);
    sim_desktop_stop(&b);
    puts("ring flips: local diameters, exact half-turns, held and cancelled swipes");
}

int main(void)
{
    check_layout(1, 1);
    check_layout(800, 450);
    check_layout(1920, 1080);
    check_layout(1920, 1200);
    check_layout(1080, 1920);
    check_layout(3840, 2160);
    check_layout(8192, 2);
    same_frames();
    long_run();
    kicks_drive_lightning();
    rings_build_stop_restart();
    supernova();
    melody_glow();
    calm_drop();
    bass_pump();
    hypernova();
    lock_mode();
    uneven_frames_stay_finite();
    desktop_reaction();
    ring_half_turns();
    puts("scene tests passed");
    return 0;
}
