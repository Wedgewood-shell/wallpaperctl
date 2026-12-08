#ifndef SCENE_H
#define SCENE_H

/*
 * C port of the "ASCII Lightning Crystal" Wallpaper Engine scene
 * (Workshop item 3802595109). The simulation, character-grid rasterizer,
 * shading, compositing and glow follow the original canvas implementation;
 * only the final drawing (background, glow upscale, glyph atlas) is done on
 * the GPU in graphics.c.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NGLYPHS 19   /* " .,:;-=+*x%#@|/\\_'·" */
#define NTINTS 12
#define NRINGS 3
#define MAX_LINES 9
#define MAX_POINTS 65
#define MAX_BOLTS 48

struct settings {
    int strikes, spin, size, density, glow; /* Wallpaper Engine user properties */
    bool shake, lock_mode;                  /* start settled in the corner */
    float accent[3];                        /* 0..1 sRGB */
};

/* The values shown in the Wallpaper Engine reference recording. */
void settings_default(struct settings *s);

struct palette {
    uint8_t tint[NTINTS][3];
    uint8_t field[3], vacuum[3];
    float glow[3];
};

struct line {
    float p[MAX_POINTS * 3];
    int n;
    float intensity;
    bool thick;
};

struct bolt {
    int type;
    float age, life, every, regen, light;
    uint32_t seed;
    float strokes[3];
    int nstrokes, stroke_hit;
    int vertex;
    float origin0[3];
    float power;        /* strike intensity, 1 = the original's timed strike */
    struct line base[MAX_LINES], lines[MAX_LINES];
    int nbase, nlines;
    bool has_end;
    float end[3];
    bool gold;          /* a hypernova charging bolt */
    int ring;
    float u, u2;
    int face, face2;
    float r[4];
};

struct shard_state { float phase, rad, size, ax[3], spin, bob; double m[9]; };
struct window_shard {
    uint64_t id;
    struct shard_state shard;
    double born, impact[3];  /* strike endpoint before joining the orbit */
    bool pending;
};

struct mote { float rho, phi, y, w, tw, ts; };

#define DESKTOP_DEPARTURES 24
#define DESKTOP_FRAGMENTS 120
struct departure {
    struct shard_state shard;
    double impact[3], scale, age;
};
struct fragment {
    struct mote orbit;
    double born, impact[3], velocity[3];
};

enum desktop_axis { DESKTOP_COLUMNS, DESKTOP_WORKSPACES, DESKTOP_AXES };
struct desktop_turn { double angle, target; bool tracking; };
enum flip_input { FLIP_SHORTCUT, FLIP_DRAG, FLIP_RELEASE };
struct ring_flip {
    double angle[NRINGS], base[NRINGS], half_turn[NRINGS];
    double progress, from, target, elapsed, duration;
    bool dragging;
    unsigned queued;
};
struct desktop_scene {
    bool enabled;
    float input, input_activity, energy, impulse;
    float overload_charge, arc_timer;
    bool overloaded;
    struct desktop_turn turn[DESKTOP_AXES];
    struct ring_flip flip[DESKTOP_AXES];
    struct window_shard *windows;
    size_t count, capacity;
    double next_birth;
    struct departure departures[DESKTOP_DEPARTURES];
    struct fragment fragments[DESKTOP_FRAGMENTS];
    size_t ndepartures, nfragments, next_fragment;
};

/* Musical state for one simulation step, each 0..1. */
struct music {
    float energy;     /* overall loudness and groove */
    float tension;    /* ramps through a build-up toward the next drop */
    float drive;      /* drums and bass playing */
    float density;    /* hi-hat / snare busyness */
    float brightness; /* risers and sweeps */
    float bass;       /* bass stem level */
    float vocals;     /* vocal stem level */
    float intensity;  /* absolute vigor compared with other songs; scales every reaction */
    float melody;     /* sung pitch, 0..1 across the song's vocal range (held between notes) */
    float voice;      /* singing presence and loudness */
};

#define RING_PULSES 12
/* speed 0: a held light (a sung note) that fades over its last 0.3 s */
struct ring_pulse { float u, speed, age, life, intensity; };

/* Ring motion is simulated separately from the shared motion clock so each
 * ring can follow its own part of the music and change direction. */
struct ring_state {
    double angle;
    double light;                         /* travel of the ring's light pulses */
    float velocity, impulse, direction;  /* direction is +-1 */
    float scale, scale_velocity;          /* radius multiplier on a spring */
    float glimmer, light_gain;
    bool stopped;                         /* halted by a drop until the next kick */
    float pump, pump_delay;               /* a kick's push, arriving after the delay */
    struct ring_pulse pulses[RING_PULSES];
    int npulses;
};

#define NDUST 700
/* Background dust: drifts, is drawn into the gem through a build-up and is
 * blown out by the drop. Only simulated with music. */
struct dust { float p[3], v[3], drift[3], alpha; };

/* Projection of the most recently drawn output; used to aim strikes. */
struct projection { int cols, rows, cw, ch; float focal; };

struct sim {
    struct settings cfg;
    struct palette pal, pal_gold;     /* the accent, and the hypernova's gold */
    uint64_t rng;
    double time;
    bool lock_target;
    double lock_mix, lock_velocity;
    double lock_ring_spin[NRINGS], lock_ring_side[NRINGS];
    double orient[9], crystal_m[9], orbit_m[9], ring_m[NRINGS][9];
    float auto_spin, cam_d, target_d, flash, shake, charge, next_strike;
    float crackle_t, arc_t, bob, audio_bass;
    struct projection ref;
    struct shard_state shards[7];
    struct desktop_scene desktop;
    struct mote motes[150];
    float stars[260 * 4];
    struct bolt bolts[MAX_BOLTS];
    int nbolts;
    /* music input */
    bool music, pitch_orbits;           /* inclined vocal motes in offline music mode */
    struct music m;
    double phase;           /* animation clock: runs faster with musical energy */
    float glow_boost, glimmer, last_kick_strike;
    float chaos;            /* wind-up approaching a drop: rings spin ever faster */
    float calm;             /* the freeze after a drop: held until the next kick */
    float stopped_at;
    struct ring_state rings[NRINGS];
    /* drop effects */
    struct dust dust[NDUST];
    float pull;                       /* build-up gravity toward the gem, 0..1 */
    float shock_age, shock_power;     /* supernova shockwave; age < 0: none */
    float gem_scale, gem_scale_v;     /* gem squeezes in a build-up, bursts on the drop */
    float shard_scale, shard_scale_v; /* orbit radius of the small gems */
    double shard_orbit, shard_spin;   /* their orbit angle and spin clocks */
    float shard_glow;
    float note_spark;                 /* sparkle burst on note onsets */
    float nova;                       /* 0..1: how much this song implodes and goes supernova */
    /* Hypernova: after a brief drop the small gems charge the gem with golden
     * lightning until the release, a golden-blue hypernova. */
    float gold;                       /* 0..1: the gem's shift to gold */
    bool hyper;                       /* charging */
    float hyper_t;                    /* seconds charging */
    bool shock_gold;                  /* the current shockwave is a hypernova */
    int pending_briefs, pending_charges, pending_releases;
    /* Melody: the orbiting motes glow in a band at the height of the sung
     * pitch, and the picture rises and leans with the tune. */
    float mel_h, mel_hv;              /* sung height (0..1) on a critically damped spring */
    float mel_on, mel_slope;          /* singing presence; smoothed rate of rise */
    float mel_flash;                  /* note onset brightening, decays */
    float lean_rise, lean_roll;
    double view[9];                   /* orient with the lean applied */
    bool hushed;                      /* between a build-up's cut-out and its drop */
    float hush;                       /* 0..1, eased */
    int pending_cuts;
    int npending_notes;
    float pending_notes[16][3];       /* midi, velocity, duration */
    int npending, npending_hats, pending_drops, pending_lifts;
    float pending[16], pending_hats[16];
};

/* Per-output character grid (canvas layout()). */
struct frame {
    int width, height, cols, rows, cw, ch, ox, oy, n, blur_x, blur_y;
    float focal;
    unsigned tick;
    float *zb, *va, *vb, *line_i, *emis, *glow, *tmp;
    float *hue, *emis_g, *glow_g;     /* per cell gold amount; its emission and glow */
    double *falloff; /* cols + rows scratch for separable Gaussians */
    uint8_t *mat, *line_g, *line_k, *out_g, *out_t;
    uint16_t *fid;
};

void sim_init(struct sim *s, const struct settings *cfg, uint64_t seed);
void sim_step(struct sim *s, double dt);
void sim_set_lock(struct sim *s, bool locked);
/* Jumps to Lock mode without animating (nobody is watching, e.g. the lid is closed). */
void sim_snap_lock(struct sim *s);

void sim_desktop_start(struct sim *s);
void sim_desktop_stop(struct sim *s);
void sim_desktop_quiet(struct sim *s);
void sim_desktop_motion(struct sim *s, enum desktop_axis axis, double distance, bool tracking);
/* Drag progress in workspace/column units; release to -1, 0 (cancel) or 1. */
void sim_desktop_ring_flip(struct sim *s, enum desktop_axis axis, enum flip_input input, double progress);
void sim_desktop_window(struct sim *s, uint64_t id, bool open, bool animate);

/* Kicks at or above this strength strike; weaker kicks spawn arcs. */
#define STRONG_KICK 0.65f

/* Offline-analyzed music for the next step: continuous curves plus the kicks
 * (strengths), drops and beat entries ("lifts") since the previous step.
 * Speed, heat, zoom, glow, glimmer and lightning all follow it. While music
 * plays, the timed strikes pause and strikes land on strong kicks, scaled by
 * their strength. */
void sim_music(struct sim *s, const struct music *m, const float *kicks, int nkicks,
               const float *hats, int nhats, int drops, int lifts);
/* The build-up has cut out: everything holds its breath until the drop. */
void sim_cut(struct sim *s);
/* Hypernova: a brief drop, the charge (an extended build-up), the release. */
void sim_brief(struct sim *s);
void sim_charge(struct sim *s);
void sim_release(struct sim *s);
/* A sung note starting now (MIDI pitch, velocity 0..1, seconds). */
void sim_note(struct sim *s, float midi, float velocity, float duration);
double sim_random(struct sim *s);

bool frame_layout(struct frame *f, int width, int height, const struct settings *cfg);
void frame_free(struct frame *f);
void scene_render(struct sim *s, struct frame *f);

/* Random per-draw offsets: whole-frame shake and glitched rows (+-1 cell). */
void scene_shake(struct sim *s, const struct frame *f, int *sx, int *sy, int8_t *rows);

#endif
