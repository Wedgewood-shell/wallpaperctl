#include "scene.h"

#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define PI 3.141592653589793
#define TAU 6.283185307179586
#define AUTO_YAW 0.32
#define BASE_D 7.4
#define NEAR 0.35

enum { G_SPACE, G_DOT, G_COMMA, G_COLON, G_SEMI, G_DASH, G_EQ, G_PLUS, G_STAR, G_X,
       G_PCT, G_HASH, G_AT, G_PIPE, G_SL, G_BS, G_US, G_APOS, G_MID };
enum { M_NONE, M_CRYSTAL, M_RING, M_SHARD, M_POINT };
enum { K_NONE, K_EDGE, K_BOLT, K_HALO, K_DUST, K_GOLD };
enum { B_CRACKLE, B_ARC, B_RING_ARC, B_STRIKE, B_SHARD_ARC, B_OVERLOAD_ARC, B_DISCHARGE };
#define SHATTER_TIME 0.085
#define FRAGMENT_FLIGHT 1.25

static const float BAYER[16] = {
    0.5f/16-0.5f, 8.5f/16-0.5f, 2.5f/16-0.5f, 10.5f/16-0.5f,
    12.5f/16-0.5f, 4.5f/16-0.5f, 14.5f/16-0.5f, 6.5f/16-0.5f,
    3.5f/16-0.5f, 11.5f/16-0.5f, 1.5f/16-0.5f, 9.5f/16-0.5f,
    15.5f/16-0.5f, 7.5f/16-0.5f, 13.5f/16-0.5f, 5.5f/16-0.5f,
};

/* ------------------------------------------------------------------ helpers */

static double clampd(double v, double a, double b) { return v < a ? a : v > b ? b : v; }
static double smooth01(double x) { x = clampd(x, 0, 1); return x * x * (3 - 2 * x); }
static double jsround(double x) { return floor(x + 0.5); } /* Math.round */

double sim_random(struct sim *s)
{
    s->rng ^= s->rng >> 12;
    s->rng ^= s->rng << 25;
    s->rng ^= s->rng >> 27;
    return (double)((s->rng * 0x2545F4914F6CDD1DULL) >> 11) * (1.0 / 9007199254740992.0);
}
#define RAND() sim_random(s)

static double hash2(int32_t i, int32_t j)
{
    uint32_t h = (uint32_t)i * 374761393u + (uint32_t)j * 668265263u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return h / 4294967296.0;
}

static void rot_axis(double x, double y, double z, double a, double *o)
{
    double l = sqrt(x * x + y * y + z * z);
    if (l == 0) l = 1;
    x /= l; y /= l; z /= l;
    double c = cos(a), sn = sin(a), t = 1 - c;
    o[0] = t*x*x + c;   o[1] = t*x*y - sn*z; o[2] = t*x*z + sn*y;
    o[3] = t*x*y + sn*z; o[4] = t*y*y + c;   o[5] = t*y*z - sn*x;
    o[6] = t*x*z - sn*y; o[7] = t*y*z + sn*x; o[8] = t*z*z + c;
}

static void mul3(const double *a, const double *b, double *o)
{
    double r[9];
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j)
            r[i*3+j] = a[i*3] * b[j] + a[i*3+1] * b[3+j] + a[i*3+2] * b[6+j];
    memcpy(o, r, sizeof(r));
}

static void ortho(double *m)
{
    double l = sqrt(m[0]*m[0] + m[1]*m[1] + m[2]*m[2]);
    m[0] /= l; m[1] /= l; m[2] /= l;
    double d = m[0]*m[3] + m[1]*m[4] + m[2]*m[5];
    m[3] -= d*m[0]; m[4] -= d*m[1]; m[5] -= d*m[2];
    l = sqrt(m[3]*m[3] + m[4]*m[4] + m[5]*m[5]);
    m[3] /= l; m[4] /= l; m[5] /= l;
    m[6] = m[1]*m[5] - m[2]*m[4];
    m[7] = m[2]*m[3] - m[0]*m[5];
    m[8] = m[0]*m[4] - m[1]*m[3];
}

static void norm3(double *v)
{
    double l = sqrt(v[0]*v[0] + v[1]*v[1] + v[2]*v[2]);
    if (l == 0) l = 1;
    v[0] /= l; v[1] /= l; v[2] /= l;
}

static void rand_unit(struct sim *s, double *o)
{
    double x, y, z, l;
    do {
        x = RAND() * 2 - 1; y = RAND() * 2 - 1; z = RAND() * 2 - 1;
        l = x*x + y*y + z*z;
    } while (l > 1 || l < 1e-4);
    l = sqrt(l);
    o[0] = x / l; o[1] = y / l; o[2] = z / l;
}

static uint8_t to_byte(double v) { return (uint8_t)jsround(clampd(v, 0, 1) * 255); }

/* ----------------------------------------------------------------- geometry */

static struct {
    int nv, nf, ne;
    float pos[14 * 3];
    int tri[24 * 3];
    float fn[24 * 3];
    int edges[36][4];
    int nb[24][3], nnb[24];
} crystal;

struct ring_def {
    double R, r;
    int nu, nv, gap; /* 0: none, 1: i % 7 == 6, 2: i % 16 >= 14 */
    bool nodes;
    double axis[3], speed, base[9];
    int pulses;
    double pspeed;
};
static struct ring_def ring_defs[NRINGS] = {
    {1.46, 0.050, 84, 6, 1, false, {1, 0, 0}, 0.52, {0}, 2, 0.21},
    {1.78, 0.055, 96, 6, 2, false, {0, 1, 0}, -0.37, {0}, 3, -0.16},
    {2.10, 0.058, 112, 6, 0, true, {1, 1, 0}, 0.23, {0}, 1, 0.12},
};
#define RING_VERTS ((112 + 1) * 6)
static struct ring_mesh {
    int nvert, ntri;
    float pos[RING_VERTS * 3], slim[RING_VERTS * 3], nrm[RING_VERTS * 3], uu[RING_VERTS];
    uint16_t tri[112 * 6 * 6];
} rings[NRINGS];

static struct { float pos[18]; int tri[24]; float fn[24]; } shard;
static bool geometry_ready;

static void face_normal(const double V[][3], int *f, float *n)
{
    int a = f[0], b = f[1], c = f[2];
    double e1[3] = {V[b][0]-V[a][0], V[b][1]-V[a][1], V[b][2]-V[a][2]};
    double e2[3] = {V[c][0]-V[a][0], V[c][1]-V[a][1], V[c][2]-V[a][2]};
    double nx = e1[1]*e2[2] - e1[2]*e2[1], ny = e1[2]*e2[0] - e1[0]*e2[2], nz = e1[0]*e2[1] - e1[1]*e2[0];
    double cx = V[a][0]+V[b][0]+V[c][0], cy = V[a][1]+V[b][1]+V[c][1], cz = V[a][2]+V[b][2]+V[c][2];
    if (nx*cx + ny*cy + nz*cz < 0) { int t = f[1]; f[1] = f[2]; f[2] = t; nx = -nx; ny = -ny; nz = -nz; }
    double l = sqrt(nx*nx + ny*ny + nz*nz);
    n[0] = (float)(nx / l); n[1] = (float)(ny / l); n[2] = (float)(nz / l);
}

static double node_bump(double u, int n)
{
    double f = u * n, d = fabs(f - jsround(f)) / n;
    return exp(-(d / 0.011) * (d / 0.011));
}

static void build_geometry(void)
{
    if (geometry_ready) return;
    /* crystal */
    double V[14][3] = {{0, 1.24, 0}};
    for (int k = 0; k < 6; ++k) {
        double a = k * TAU / 6;
        V[1+k][0] = 0.56 * cos(a); V[1+k][1] = 0.15; V[1+k][2] = 0.56 * sin(a);
        a += TAU / 12;
        V[7+k][0] = 0.56 * cos(a); V[7+k][1] = -0.15; V[7+k][2] = 0.56 * sin(a);
    }
    V[13][0] = 0; V[13][1] = -1.02; V[13][2] = 0;
    crystal.nv = 14;
    for (int i = 0; i < 14; ++i) for (int j = 0; j < 3; ++j) crystal.pos[i*3+j] = (float)V[i][j];
    int nf = 0;
    for (int k = 0; k < 6; ++k) {
        int u0 = 1 + k, u1 = 1 + (k + 1) % 6, d0 = 7 + k, d1 = 7 + (k + 1) % 6;
        int F[4][3] = {{0, u0, u1}, {u0, d0, u1}, {u1, d0, d1}, {13, d1, d0}};
        for (int i = 0; i < 4; ++i, ++nf) {
            face_normal(V, F[i], &crystal.fn[nf * 3]);
            memcpy(&crystal.tri[nf * 3], F[i], sizeof(F[i]));
        }
    }
    crystal.nf = nf;
    for (int k = 0; k < nf; ++k) {
        for (int e = 0; e < 3; ++e) {
            int a = crystal.tri[k*3+e], b = crystal.tri[k*3+(e+1)%3], found = -1;
            for (int i = 0; i < crystal.ne; ++i)
                if ((crystal.edges[i][0] == a && crystal.edges[i][1] == b) ||
                    (crystal.edges[i][0] == b && crystal.edges[i][1] == a)) found = i;
            if (found >= 0) crystal.edges[found][3] = k;
            else { int *E = crystal.edges[crystal.ne++]; E[0] = a; E[1] = b; E[2] = k; E[3] = -1; }
        }
    }
    for (int i = 0; i < crystal.ne; ++i) {
        int *E = crystal.edges[i];
        if (E[3] < 0) continue;
        crystal.nb[E[2]][crystal.nnb[E[2]]++] = E[3];
        crystal.nb[E[3]][crystal.nnb[E[3]]++] = E[2];
    }

    /* rings */
    rot_axis(0, 0, 1, 0.38, ring_defs[0].base);
    rot_axis(1, 0, 0, 1.15, ring_defs[1].base);
    rot_axis(1, 0, 0, TAU / 4, ring_defs[2].base);
    for (int r = 0; r < NRINGS; ++r) {
        const struct ring_def *d = &ring_defs[r];
        struct ring_mesh *m = &rings[r];
        m->nvert = (d->nu + 1) * d->nv;
        for (int i = 0; i <= d->nu; ++i) {
            double u = (double)i / d->nu, ang = u * TAU, cu = cos(ang), su = sin(ang);
            double rr = d->r * (d->nodes ? 1 + 0.85 * node_bump(u, 4) : 1);
            for (int j = 0; j < d->nv; ++j) {
                double v = (j + 0.5) / d->nv * TAU, cv = cos(v), sv = sin(v);
                int k = i * d->nv + j;
                m->pos[k*3] = (float)((d->R + rr * cv) * cu);
                m->pos[k*3+1] = (float)(rr * sv);
                m->pos[k*3+2] = (float)((d->R + rr * cv) * su);
                m->slim[k*3] = (float)((d->R + rr * cv * 0.43) * cu);
                m->slim[k*3+1] = (float)(rr * sv * 0.43);
                m->slim[k*3+2] = (float)((d->R + rr * cv * 0.43) * su);
                m->nrm[k*3] = (float)(cv * cu); m->nrm[k*3+1] = (float)sv; m->nrm[k*3+2] = (float)(cv * su);
                m->uu[k] = (float)u;
            }
        }
        int t = 0;
        for (int i = 0; i < d->nu; ++i) {
            if ((d->gap == 1 && i % 7 == 6) || (d->gap == 2 && i % 16 >= 14)) continue;
            for (int j = 0; j < d->nv; ++j) {
                int a = i*d->nv + j, b = (i+1)*d->nv + j, c = (i+1)*d->nv + (j+1) % d->nv, e = i*d->nv + (j+1) % d->nv;
                uint16_t q[6] = {a, b, c, a, c, e};
                memcpy(&m->tri[t], q, sizeof(q));
                t += 6;
            }
        }
        m->ntri = t;
        const float *P = m->pos, *N = m->nrm;
        for (int k = 0; k < t; k += 3) {
            int a = m->tri[k], b = m->tri[k+1], c = m->tri[k+2];
            float e1x = P[b*3]-P[a*3], e1y = P[b*3+1]-P[a*3+1], e1z = P[b*3+2]-P[a*3+2];
            float e2x = P[c*3]-P[a*3], e2y = P[c*3+1]-P[a*3+1], e2z = P[c*3+2]-P[a*3+2];
            float nx = e1y*e2z - e1z*e2y, ny = e1z*e2x - e1x*e2z, nz = e1x*e2y - e1y*e2x;
            float sgn = nx*(N[a*3]+N[b*3]+N[c*3]) + ny*(N[a*3+1]+N[b*3+1]+N[c*3+1]) + nz*(N[a*3+2]+N[b*3+2]+N[c*3+2]);
            if (sgn < 0) { m->tri[k+1] = c; m->tri[k+2] = b; }
        }
    }

    /* shard */
    double SV[6][3] = {{1, 0, 0}, {-1, 0, 0}, {0, 1.8, 0}, {0, -1.8, 0}, {0, 0, 1}, {0, 0, -1}};
    int SF[8][3] = {{2,0,4}, {2,4,1}, {2,1,5}, {2,5,0}, {3,4,0}, {3,1,4}, {3,5,1}, {3,0,5}};
    for (int i = 0; i < 6; ++i) for (int j = 0; j < 3; ++j) shard.pos[i*3+j] = (float)SV[i][j];
    for (int k = 0; k < 8; ++k) {
        face_normal(SV, SF[k], &shard.fn[k*3]);
        memcpy(&shard.tri[k*3], SF[k], sizeof(SF[k]));
    }
    geometry_ready = true;
}

/* --------------------------------------------------------------- settings */

void settings_default(struct settings *s)
{
    /* As set in the reference recording ("small" symbols, strike rate 7). */
    *s = (struct settings){.strikes = 7, .spin = 35, .size = 100, .density = 1,
                           .glow = 60, .shake = true,
                           .accent = {0x86 / 255.0f, 0x98 / 255.0f, 0xdf / 255.0f}};
}

static void make_palette(struct palette *p, const float *accent)
{
    double r = accent[0], g = accent[1], b = accent[2];
    double m = fmax(r, fmax(g, b));
    if (!(m > 0.04)) { r = 0.18; g = 0.55; b = 0.96; }
    double k = 1 / fmax(r, fmax(g, b));
    r *= k; g *= k; b *= k;
    for (int t = 0; t < NTINTS; ++t) {
        double c[3];
        if (t <= 5) { double f = 0.22 + 0.78 * (t / 5.0); c[0] = r*f; c[1] = g*f; c[2] = b*f; }
        else { double f = (t - 5) / 6.0; c[0] = r+(1-r)*f; c[1] = g+(1-g)*f; c[2] = b+(1-b)*f; }
        for (int i = 0; i < 3; ++i) p->tint[t][i] = to_byte(c[i]);
    }
    p->glow[0] = (float)(pow(r, 1.4) * 255); p->glow[1] = (float)(pow(g, 1.4) * 255); p->glow[2] = (float)(pow(b, 1.4) * 255);
    p->vacuum[0] = to_byte(r * 0.01); p->vacuum[1] = to_byte(g * 0.012); p->vacuum[2] = to_byte(b * 0.03 + 0.012);
    p->field[0] = to_byte(r * 0.1 + 0.008); p->field[1] = to_byte(g * 0.1 + 0.01); p->field[2] = to_byte(b * 0.16 + 0.02);
}

/* ------------------------------------------------------------- simulation */

static void update_models(struct sim *s)
{
    double a[9], b[9];
    rot_axis(0, 1, 0, s->phase * 0.33, a);
    rot_axis(1, 0, 0, sin(s->phase * 0.6) * 0.08, b);
    mul3(b, a, s->crystal_m);
    if (s->desktop.enabled && !s->music) {
        /* Turn about the screen axes, not the already tilting gem axes. */
        rot_axis(s->orient[0], s->orient[1], s->orient[2], s->desktop.turn[DESKTOP_WORKSPACES].angle, a);
        rot_axis(s->orient[3], s->orient[4], s->orient[5], s->desktop.turn[DESKTOP_COLUMNS].angle, b);
        mul3(a, b, a);
        mul3(a, s->crystal_m, s->crystal_m);
        /* A quick, local tremor; reserve strong full-frame shake for a window opening. */
        double tremor = smooth01((s->desktop.overload_charge - 0.50) / 0.50) * (1 - s->lock_mix);
        if (s->cfg.shake && tremor > 0) {
            rot_axis(1, 0.65, 0.4, tremor * (0.050 * sin(s->time * 91) + 0.023 * sin(s->time * 47)), a);
            mul3(a, s->crystal_m, s->crystal_m);
        }
    }
    for (int r = 0; r < NRINGS; ++r) {
        const struct ring_def *d = &ring_defs[r];
        rot_axis(d->axis[0], d->axis[1], d->axis[2], s->rings[r].angle, a);
        mul3(a, d->base, s->ring_m[r]);
        if (s->desktop.enabled && !s->music) {
            /* The mesh lies in its local XZ plane. Post-multiplying turns
             * each ring over its own diameter, not a screen-space axis. */
            static const double diameter[NRINGS][2] = {{1, 0}, {0.77, 0.64}, {0.42, -0.91}};
            double flip = s->desktop.flip[DESKTOP_WORKSPACES].angle[r] + s->desktop.flip[DESKTOP_COLUMNS].angle[r];
            if (flip != 0) {
                rot_axis(diameter[r][0], 0, diameter[r][1], flip, b);
                mul3(s->ring_m[r], b, s->ring_m[r]);
            }
        }
    }
    rot_axis(1, 0, 0, 0.42, a); rot_axis(0, 0, 1, 0.2, b); mul3(a, b, s->orbit_m);
    s->bob = (float)(0.07 * sin(s->phase * 0.9) + s->lean_rise);
    rot_axis(0, 0, 1, s->lean_roll, a);
    mul3(a, s->orient, s->view);
}

void sim_set_lock(struct sim *s, bool locked)
{
    if (locked && s->lock_mix == 0) {
        for (int r = 0; r < NRINGS; ++r) {
            double mv[9];
            mul3(s->view, s->ring_m[r], mv);
            /* Both faces are equivalent. Turn toward the nearer face and
             * keep that choice throughout this transition, including reversal. */
            s->lock_ring_side[r] = mv[7] >= 0 ? 1 : -1;
            s->lock_ring_spin[r] = 0;
        }
    }
    s->lock_target = locked;
    if (locked) sim_desktop_quiet(s);
}

void sim_snap_lock(struct sim *s)
{
    sim_set_lock(s, true);
    s->lock_mix = 1;
    s->lock_velocity = 0;
}

static void step_lock(struct sim *s, double dt)
{
    double target = s->lock_target ? 1 : 0;
    if (s->lock_mix == target && s->lock_velocity == 0) return;
    /* Analytic critically damped spring: starts from the current position
     * AND velocity on retarget, and is independent of output refresh rate. */
    const double w = 7.2;
    double y = s->lock_mix - target, v = s->lock_velocity;
    double k = v + w * y, decay = exp(-w * dt);
    s->lock_mix = clampd(target + (y + k * dt) * decay, 0, 1);
    s->lock_velocity = (v - w * k * dt) * decay;
    if (fabs(s->lock_mix - target) < 0.0005 && fabs(s->lock_velocity) < 0.004) {
        s->lock_mix = target;
        s->lock_velocity = 0;
    }
}

static void crystal_vertex(const struct sim *s, int idx, double *o)
{
    const float *p = &crystal.pos[idx * 3];
    const double *M = s->crystal_m, k = s->gem_scale;
    o[0] = k * (M[0]*p[0] + M[1]*p[1] + M[2]*p[2]);
    o[1] = k * (M[3]*p[0] + M[4]*p[1] + M[5]*p[2]);
    o[2] = k * (M[6]*p[0] + M[7]*p[1] + M[8]*p[2]);
}

/* Orbit position of small gem k (object space), as drawn. */
static void orbit_pos(const struct sim *s, const struct shard_state *sh, double phase, double *o)
{
    double th = phase + s->shard_orbit, rad = sh->rad * s->shard_scale;
    double lx = cos(th) * rad, ly = sin(s->phase * 0.8 + sh->bob) * 0.13, lz = sin(th) * rad;
    const double *OM = s->orbit_m;
    o[0] = OM[0]*lx + OM[1]*ly + OM[2]*lz;
    o[1] = OM[3]*lx + OM[4]*ly + OM[5]*lz;
    o[2] = OM[6]*lx + OM[7]*ly + OM[8]*lz;
}

static double window_shard_pos(const struct sim *s, const struct window_shard *w, double *pos)
{
    orbit_pos(s, &w->shard, w->shard.phase, pos);
    if (w->born < 0 || s->time - w->born >= 0.72) return 1;
    double age = s->time - w->born;
    double t = smooth01((age - 0.22) / 0.50);
    for (int j = 0; j < 3; ++j) pos[j] = w->impact[j] + t * (pos[j] - w->impact[j]);
    return 0.35 + 0.65 * clampd(age / 0.16, 0, 1);
}

static void shard_pos(const struct sim *s, int k, double *o)
{
    orbit_pos(s, &s->shards[k], s->shards[k].phase, o);
}

static void crystal_surface(const struct sim *s, int face, double r1, double r2, double *o)
{
    const int *t = &crystal.tri[face * 3];
    const float *p = crystal.pos;
    double q = sqrt(r1), wa = 1 - q, wb = q * (1 - r2), wc = q * r2, v[3];
    for (int i = 0; i < 3; ++i) v[i] = p[t[0]*3+i] * wa + p[t[1]*3+i] * wb + p[t[2]*3+i] * wc;
    const double *M = s->crystal_m, k = s->gem_scale;
    o[0] = k * (M[0]*v[0] + M[1]*v[1] + M[2]*v[2]);
    o[1] = k * (M[3]*v[0] + M[4]*v[1] + M[5]*v[2]);
    o[2] = k * (M[6]*v[0] + M[7]*v[1] + M[8]*v[2]);
}

static void ring_point(const struct sim *s, int r, double u, double *o)
{
    double R = ring_defs[r].R * s->rings[r].scale, a = u * TAU, x = R * cos(a), z = R * sin(a);
    const double *M = s->ring_m[r];
    o[0] = M[0]*x + M[2]*z; o[1] = M[3]*x + M[5]*z; o[2] = M[6]*x + M[8]*z;
}

static void project(const struct sim *s, const struct projection *p, double x, double y, double z, float *out)
{
    const double *O = s->view;
    double Fx = p->focal / p->cw, Fy = p->focal / p->ch;
    double vx = O[0]*x + O[1]*y + O[2]*z;
    double vy = O[3]*x + O[4]*y + O[5]*z + s->bob;
    double vz = O[6]*x + O[7]*y + O[8]*z + s->cam_d;
    double iz = 1 / (vz > 0.05 ? vz : 0.05);
    out[0] = (float)(p->cols * 0.5 + vx * iz * Fx);
    out[1] = (float)(p->rows * 0.5 - vy * iz * Fy);
    out[2] = (float)vz; out[3] = (float)vx; out[4] = (float)vy;
}

static void fractal(struct sim *s, const double *a, const double *b, int depth, double rough, struct line *ln)
{
    int n = 1 << depth;
    float *p = ln->p;
    ln->n = n + 1;
    for (int i = 0; i < 3; ++i) { p[i] = (float)a[i]; p[n*3+i] = (float)b[i]; }
    for (int step = n; step > 1; step >>= 1) {
        int h = step >> 1;
        for (int i = 0; i < n; i += step) {
            int i0 = i*3, i1 = (i+step)*3, im = (i+h)*3;
            double dx = p[i1]-p[i0], dy = p[i1+1]-p[i0+1], dz = p[i1+2]-p[i0+2];
            double L = sqrt(dx*dx + dy*dy + dz*dz);
            if (L == 0) L = 1e-6;
            double ux = dx/L, uy = dy/L, uz = dz/L;
            double rx = RAND() - 0.5, ry = RAND() - 0.5, rz = RAND() - 0.5;
            double d = rx*ux + ry*uy + rz*uz;
            rx -= d*ux; ry -= d*uy; rz -= d*uz;
            double rl = sqrt(rx*rx + ry*ry + rz*rz);
            if (rl == 0) rl = 1;
            double off = (RAND() * 2 - 1) * L * rough / rl;
            p[im] = (float)((p[i0] + p[i1]) * 0.5 + rx * off);
            p[im+1] = (float)((p[i0+1] + p[i1+1]) * 0.5 + ry * off);
            p[im+2] = (float)((p[i0+2] + p[i1+2]) * 0.5 + rz * off);
        }
    }
}

static void branch_from(struct sim *s, const struct line *main, int idx, const double *dir,
                        double len, int depth, double rough, struct line *out)
{
    double st[3] = {main->p[idx*3], main->p[idx*3+1], main->p[idx*3+2]}, ru[3];
    rand_unit(s, ru);
    double bd[3] = {dir[0] + ru[0]*0.95, dir[1] + ru[1]*0.95, dir[2] + ru[2]*0.95};
    norm3(bd);
    double e[3] = {st[0] + bd[0]*len, st[1] + bd[1]*len, st[2] + bd[2]*len};
    fractal(s, st, e, depth, rough, out);
}

static struct bolt *new_bolt(struct sim *s, int type)
{
    if (s->nbolts >= MAX_BOLTS) return NULL;
    struct bolt *b = &s->bolts[s->nbolts++];
    memset(b, 0, offsetof(struct bolt, base));
    b->nbase = b->nlines = 0;
    b->has_end = false;
    b->gold = false;
    b->type = type;
    return b;
}

/* power 1 reproduces the original strike; lower values are fainter, with
 * fewer branches, less light, flash and shake. */
static void strike_to(struct sim *s, float power, int vidx, const double *dir, const double *target);

static void spawn_strike(struct sim *s, float power)
{
    int vidx = 0;
    double dir[3] = {0, 1, 0}, target[3] = {0, 2, 0}, best = -1e9;
    for (int c = 0; c < 10; ++c) {
        double r = RAND();
        int v = r < 0.3 ? 0 : r < 0.52 ? 13 : 1 + (int)(RAND() * 12);
        double ov[3], pn[3], ru[3];
        crystal_vertex(s, v, ov);
        memcpy(pn, ov, sizeof(pn)); norm3(pn);
        rand_unit(s, ru);
        double d[3] = {pn[0] + ru[0]*0.85, pn[1] + ru[1]*0.85, pn[2] + ru[2]*0.85};
        norm3(d);
        double len = 2.5 + RAND() * 1.3;
        double e[3] = {ov[0] + d[0]*len, ov[1] + d[1]*len, ov[2] + d[2]*len};
        float pj[5];
        project(s, &s->ref, e[0], e[1], e[2], pj);
        double sx = fabs(pj[0] / fmax(1, s->ref.cols) * 2 - 1), sy = fabs(pj[1] / fmax(1, s->ref.rows) * 2 - 1);
        double m = fmax(sx, sy);
        double score = m < 0.86 ? m : 0.86 - (m - 0.86) * 5;
        if (pj[2] < 3) score -= 5;
        score += RAND() * 0.12;
        if (score > best) { best = score; vidx = v; memcpy(dir, d, sizeof(d)); memcpy(target, e, sizeof(e)); }
    }
    strike_to(s, power, vidx, dir, target);
}

static void strike_to(struct sim *s, float power, int vidx, const double *dir, const double *target)
{
    struct bolt *b = new_bolt(s, B_STRIKE);
    if (!b) return;
    float bright = 0.5f + 0.5f * power;
    double o[3];
    crystal_vertex(s, vidx, o);
    double len = sqrt((target[0]-o[0])*(target[0]-o[0]) + (target[1]-o[1])*(target[1]-o[1]) + (target[2]-o[2])*(target[2]-o[2]));
    struct line *main = &b->base[0];
    fractal(s, o, target, 6, 0.36, main);
    main->intensity = bright; main->thick = true;
    b->nbase = 1;
    int nb = 2 + (int)(RAND() * (1 + 2 * power));
    for (int k = 0; k < nb; ++k) {
        int idx = (int)(6 + RAND() * 38);
        double bl = len * (1 - idx / 64.0) * (0.3 + RAND() * 0.35);
        struct line *br = &b->base[b->nbase++];
        branch_from(s, main, idx, dir, bl, 4, 0.34, br);
        br->intensity = 0.62f * bright; br->thick = false;
        if (RAND() < 0.55) {
            int sidx = (int)(3 + RAND() * 9);
            double bd[3] = {br->p[48] - br->p[0], br->p[49] - br->p[1], br->p[50] - br->p[2]};
            norm3(bd);
            struct line *sub = &b->base[b->nbase++];
            branch_from(s, br, sidx, bd, bl * 0.45, 3, 0.36, sub);
            sub->intensity = 0.4f * bright; sub->thick = false;
        }
    }
    b->life = (float)(0.62 + RAND() * 0.25);
    b->every = 0.05f; b->regen = 0.05f; b->light = 1.9f * power;
    b->power = power;
    b->strokes[0] = 0; b->strokes[1] = (float)(0.09 + RAND() * 0.05); b->strokes[2] = (float)(0.23 + RAND() * 0.08);
    b->nstrokes = 3; b->stroke_hit = 1;
    b->vertex = vidx;
    for (int i = 0; i < 3; ++i) { b->origin0[i] = (float)o[i]; b->end[i] = (float)target[i]; }
    b->has_end = true;
    memcpy(b->lines, b->base, sizeof(b->base[0]) * b->nbase);
    b->nlines = b->nbase;
    b->seed = (uint32_t)(RAND() * 1e6);
    s->flash = fmaxf(s->flash, 0.8f * power);
    if (s->cfg.shake) s->shake = fmaxf(s->shake, power);
    s->charge = 0.05f;
    s->next_strike = (float)(0.8 + RAND() * 0.2);
}

static void jitter_strike(struct sim *s, struct bolt *b)
{
    double now[3];
    crystal_vertex(s, b->vertex, now);
    double dx = now[0] - b->origin0[0], dy = now[1] - b->origin0[1], dz = now[2] - b->origin0[2];
    for (int l = 0; l < b->nbase; ++l) {
        const struct line *src = &b->base[l];
        struct line *q = &b->lines[l];
        int n = src->n;
        q->n = n; q->intensity = src->intensity; q->thick = src->thick;
        for (int k = 0; k < n; ++k) {
            double t = (double)k / (n - 1), w = l == 0 ? 1 - t : 0.5;
            double j = (k == 0 || k == n - 1) ? 0 : 0.028;
            q->p[k*3] = (float)(src->p[k*3] + dx * w + (RAND() - 0.5) * j);
            q->p[k*3+1] = (float)(src->p[k*3+1] + dy * w + (RAND() - 0.5) * j);
            q->p[k*3+2] = (float)(src->p[k*3+2] + dz * w + (RAND() - 0.5) * j);
        }
    }
    b->nlines = b->nbase;
}

static bool spawn_ring_arc(struct sim *s)
{
    int r = (int)(RAND() * 2);
    double a[3], c[3], best = 1e9, bu1 = 0, bu2 = 0;
    for (int k = 0; k < 14; ++k) {
        double u1 = RAND();
        ring_point(s, r, u1, a);
        for (int m = 0; m < 24; ++m) {
            double u2 = m / 24.0;
            ring_point(s, r + 1, u2, c);
            double d = sqrt((a[0]-c[0])*(a[0]-c[0]) + (a[1]-c[1])*(a[1]-c[1]) + (a[2]-c[2])*(a[2]-c[2]));
            if (d < best) { best = d; bu1 = u1; bu2 = u2; }
        }
    }
    if (best > 0.62) return false;
    struct bolt *b = new_bolt(s, B_RING_ARC);
    if (!b) return true;
    b->life = (float)(0.16 + RAND() * 0.12);
    b->every = 0.045f; b->regen = 0; b->light = 0.5f;
    b->seed = (uint32_t)(RAND() * 1e6);
    b->ring = r; b->u = (float)bu1; b->u2 = (float)bu2;
    return true;
}

static void spawn_arc(struct sim *s)
{
    if (RAND() < 0.3 && spawn_ring_arc(s)) return;
    int vidx = RAND() < 0.5 ? (RAND() < 0.5 ? 0 : 13) : 1 + (int)(RAND() * 12);
    double pn[3], q[3], best = -9, bu = 0;
    int br = 0;
    crystal_vertex(s, vidx, pn); norm3(pn);
    for (int k = 0; k < 10; ++k) {
        int r = (int)(RAND() * 3);
        double u = RAND();
        ring_point(s, r, u, q); norm3(q);
        double d = q[0]*pn[0] + q[1]*pn[1] + q[2]*pn[2] - r * 0.12;
        if (d > best) { best = d; br = r; bu = u; }
    }
    struct bolt *b = new_bolt(s, B_ARC);
    if (b) {
        b->life = (float)(0.26 + RAND() * 0.22);
        b->every = 0.055f; b->regen = 0; b->light = 0.9f;
        b->seed = (uint32_t)(RAND() * 1e6);
        b->vertex = vidx; b->ring = br; b->u = (float)bu;
    }
    s->flash = fmaxf(s->flash, 0.22f);
}

/* Build-up: the small gems feed arcs into the big one. */
static struct bolt *spawn_shard_arc(struct sim *s)
{
    struct bolt *b = new_bolt(s, B_SHARD_ARC);
    if (!b) return NULL;
    b->life = (float)(0.22 + RAND() * 0.2);
    b->every = 0.05f; b->regen = 0; b->light = 0.6f;
    b->seed = (uint32_t)(RAND() * 1e6);
    b->ring = (int)(RAND() * 7);
    b->vertex = RAND() < 0.5 ? (RAND() < 0.5 ? 0 : 13) : 1 + (int)(RAND() * 12);
    return b;
}

static void spawn_crackle(struct sim *s)
{
    int f = (int)(RAND() * crystal.nf);
    int g = crystal.nb[f][(int)(RAND() * crystal.nnb[f])];
    double r1 = RAND(), r2 = RAND(), r3 = RAND(), r4 = RAND();
    struct bolt *b = new_bolt(s, B_CRACKLE);
    if (!b) return;
    b->life = (float)(0.1 + RAND() * 0.1);
    b->every = 0.035f; b->regen = 0; b->light = 0;
    b->seed = (uint32_t)(RAND() * 1e6);
    b->face = f; b->face2 = g;
    b->r[0] = (float)r1; b->r[1] = (float)r2; b->r[2] = (float)r3; b->r[3] = (float)r4;
}

static void spawn_overload_arc(struct sim *s, float heat)
{
    struct bolt *b = new_bolt(s, B_OVERLOAD_ARC);
    if (!b) return;
    b->life = 0.19f + 0.08f * (float)RAND();
    b->every = 0.046f;
    b->power = heat;
    b->light = 0.65f * heat;
    b->seed = (uint32_t)(RAND() * 1e6);
    b->vertex = RAND() < 0.6 ? 0 : 13;
    b->ring = NRINGS - 1;
    /* Bridge the open space from a gem tip to the outer ring. Favor a
     * contact out along the tip and away from the projected silhouette. */
    double tip[3], outward[3], best = -INFINITY;
    crystal_vertex(s, b->vertex, tip);
    memcpy(outward, tip, sizeof(outward));
    norm3(outward);
    float from[5];
    project(s, &s->ref, tip[0], tip[1], tip[2], from);
    for (int i = 0; i < 20; ++i) {
        double u = (i + RAND()) / 20, q[3];
        ring_point(s, b->ring, u, q);
        float to[5];
        project(s, &s->ref, q[0], q[1], q[2], to);
        double gap = hypot((to[0] - from[0]) * s->ref.cw, (to[1] - from[1]) * s->ref.ch) * s->cam_d / s->ref.focal;
        norm3(q);
        double facing = q[0]*outward[0] + q[1]*outward[1] + q[2]*outward[2];
        double score = 2 * facing + 0.65 * fmin(1, gap) - 0.18 * (to[2] - s->cam_d);
        if (score > best) { best = score; b->u = (float)u; }
    }
}

static void regenerate(struct sim *s, struct bolt *b)
{
    double o[3], e[3];
    switch (b->type) {
    case B_STRIKE:
        jitter_strike(s, b);
        break;
    case B_DISCHARGE:
        crystal_vertex(s, b->vertex, o);
        for (int j = 0; j < 3; ++j) e[j] = b->end[j];
        fractal(s, o, e, 5, 0.32, &b->lines[0]);
        b->lines[0].intensity = 1;
        b->lines[0].thick = true;
        b->nlines = 1;
        break;
    case B_OVERLOAD_ARC:
    case B_ARC: {
        crystal_vertex(s, b->vertex, o);
        ring_point(s, b->ring, b->u, e);
        fractal(s, o, e, 5, 0.3, &b->lines[0]);
        bool overload = b->type == B_OVERLOAD_ARC;
        b->lines[0].intensity = overload ? 0.86f + 0.14f * b->power : 0.88f;
        b->lines[0].thick = overload;
        b->nlines = 1;
        if (overload || RAND() < 0.5) {
            double d[3] = {e[0]-o[0], e[1]-o[1], e[2]-o[2]};
            norm3(d);
            int idx = (int)(4 + RAND() * 16);
            branch_from(s, &b->lines[0], idx, d, 0.35 + RAND() * 0.3, 3, 0.35, &b->lines[1]);
            b->lines[1].intensity = 0.45f; b->lines[1].thick = false;
            b->nlines = 2;
        }
        for (int i = 0; i < 3; ++i) b->end[i] = (float)e[i];
        b->has_end = true;
        break;
    }
    case B_RING_ARC:
        ring_point(s, b->ring, b->u, o);
        ring_point(s, b->ring + 1, b->u2, e);
        fractal(s, o, e, 4, 0.38, &b->lines[0]);
        b->lines[0].intensity = 0.7f; b->lines[0].thick = false;
        b->nlines = 1;
        for (int i = 0; i < 3; ++i) b->end[i] = (float)e[i];
        b->has_end = true;
        break;
    case B_SHARD_ARC:
        shard_pos(s, b->ring, o);
        crystal_vertex(s, b->vertex, e);
        fractal(s, o, e, b->gold ? 5 : 4, b->gold ? 0.42 : 0.35, &b->lines[0]);
        b->lines[0].intensity = b->gold ? 1.0f : 0.75f; b->lines[0].thick = b->gold;
        b->nlines = 1;
        for (int i = 0; i < 3; ++i) b->end[i] = (float)e[i];
        b->has_end = true;
        break;
    case B_CRACKLE: {
        crystal_surface(s, b->face, b->r[0], b->r[1], o);
        crystal_surface(s, b->face2, b->r[2], b->r[3], e);
        struct line *ln = &b->lines[0];
        fractal(s, o, e, 3, 0.4, ln);
        int n = ln->n;
        double L = sqrt((e[0]-o[0])*(e[0]-o[0]) + (e[1]-o[1])*(e[1]-o[1]) + (e[2]-o[2])*(e[2]-o[2]));
        for (int k = 1; k < n - 1; ++k) {
            double t = (double)k / (n - 1), amt = sin(PI * t) * (L * 0.3 + 0.04);
            double x = ln->p[k*3], y = ln->p[k*3+1], z = ln->p[k*3+2], l = sqrt(x*x + y*y + z*z);
            if (l == 0) l = 1;
            ln->p[k*3] = (float)(x + x / l * amt);
            ln->p[k*3+1] = (float)(y + y / l * amt);
            ln->p[k*3+2] = (float)(z + z / l * amt);
        }
        ln->intensity = 0.6f; ln->thick = false;
        b->nlines = 1;
        break;
    }
    }
}

static double bolt_env(const struct bolt *b)
{
    double a = b->age;
    if (b->nstrokes) {
        double v = 0;
        for (int k = 0; k < b->nstrokes; ++k)
            if (a >= b->strokes[k]) v = fmax(v, exp(-(a - b->strokes[k]) / 0.08));
        double fade = 1 - smooth01((a - b->life * 0.5) / (b->life * 0.5));
        return fmax(v, 0.45) * fade;
    }
    double att = fmin(1, a / 0.02);
    double fade = 1 - smooth01((a - b->life * 0.45) / (b->life * 0.55));
    double flick = 0.6 + 0.4 * hash2((int32_t)b->seed, (int32_t)(a * 45));
    return att * fade * flick;
}

static void respawn_dust(struct sim *s, struct dust *d, double r0, double r1, float alpha)
{
    double u[3], w[3];
    rand_unit(s, u);
    rand_unit(s, w);
    double r = r0 + RAND() * (r1 - r0);
    for (int i = 0; i < 3; ++i) {
        d->p[i] = (float)(u[i] * r);
        d->v[i] = 0;
        d->drift[i] = (float)(w[i] * 0.08);
    }
    d->alpha = alpha;
}

/* Build-up: fall toward the gem, swirling, faster the closer and the more
 * tense; absorbed dust reappears far out. After the drop's blast: drag back
 * to a slow drift, and dust that flies too far fades back in from the shell. */
static void update_dust(struct sim *s, double dt)
{
    /* Held breath: the infall stops and the dust hangs where it is. */
    const double pull = s->pull * (1 - s->hush);
    const double k = 1 - exp(-dt * (s->hush > 0.5 ? 6.0 : pull > 0.02 ? 3.0 : 1.2));
    for (int n = 0; n < NDUST; ++n) {
        struct dust *d = &s->dust[n];
        double r = sqrt(d->p[0]*d->p[0] + d->p[1]*d->p[1] + d->p[2]*d->p[2]) + 1e-6;
        double target[3];
        double fall = pull * 7 * (1 + 2.5 / r), swirl = pull * 2.2;
        double tx = -d->p[2] / r, tz = d->p[0] / r; /* around the vertical axis */
        for (int i = 0; i < 3; ++i) target[i] = d->drift[i] * (1 - s->hush) - d->p[i] / r * fall;
        target[0] += tx * swirl;
        target[2] += tz * swirl;
        for (int i = 0; i < 3; ++i) {
            d->v[i] += (float)((target[i] - d->v[i]) * k);
            d->p[i] += (float)(d->v[i] * dt);
        }
        if (d->alpha < 1) d->alpha = (float)fmin(1, d->alpha + dt);
        if (r < 0.45 * s->gem_scale && pull > 0.02) respawn_dust(s, d, 6, 10, 0);
        else if (r > 15) respawn_dust(s, d, 5, 9, 0);
    }
}

/* The drop: dust bursts outward, half of it from inside the gem. */
static void explode_dust(struct sim *s, float power)
{
    for (int n = 0; n < NDUST; ++n) {
        struct dust *d = &s->dust[n];
        double u[3];
        rand_unit(s, u);
        if (RAND() < 0.5) {
            double r = 0.3 + RAND() * 0.6;
            for (int i = 0; i < 3; ++i) d->p[i] = (float)(u[i] * r);
        } else {
            double r = sqrt(d->p[0]*d->p[0] + d->p[1]*d->p[1] + d->p[2]*d->p[2]) + 1e-6;
            for (int i = 0; i < 3; ++i) u[i] = d->p[i] / r;
        }
        double speed = (4 + RAND() * 10) * (0.45 + 0.55 * power);
        for (int i = 0; i < 3; ++i) d->v[i] = (float)(u[i] * speed);
        d->alpha = 1;
    }
}

void sim_init(struct sim *s, const struct settings *cfg, uint64_t seed)
{
    build_geometry();
    memset(s, 0, sizeof(*s));
    s->cfg = *cfg;
    s->rng = seed ? seed : 0x9e3779b97f4a7c15ULL;
    make_palette(&s->pal, cfg->accent);
    make_palette(&s->pal_gold, (const float[3]){1.0f, 0.74f, 0.26f});
    for (int k = 0; k < 7; ++k) {
        s->shards[k].phase = (float)(k / 7.0 * TAU + RAND() * 0.35);
        s->shards[k].rad = (float)(2.34 + RAND() * 0.12);
        s->shards[k].size = (float)(0.075 + RAND() * 0.05);
        double ax[3];
        rand_unit(s, ax);
        for (int i = 0; i < 3; ++i) s->shards[k].ax[i] = (float)ax[i];
        s->shards[k].spin = (float)((0.7 + RAND() * 1.5) * (RAND() < 0.5 ? -1 : 1));
        s->shards[k].bob = (float)(RAND() * TAU);
    }
    for (int k = 0; k < 150; ++k) {
        double rho = 0.85 + pow(RAND(), 0.8) * 2.2;
        s->motes[k].rho = (float)rho;
        s->motes[k].phi = (float)(RAND() * TAU);
        s->motes[k].y = (float)((RAND() * 2 - 1) * 1.8);
        s->motes[k].w = (float)((0.12 + RAND() * 0.22) / sqrt(rho));
        s->motes[k].tw = (float)(RAND() * TAU);
        s->motes[k].ts = (float)(1 + RAND() * 3);
    }
    for (int k = 0; k < 260; ++k) {
        double u[3];
        rand_unit(s, u);
        double R = 13 + RAND() * 4;
        s->stars[k*4] = (float)(u[0] * R); s->stars[k*4+1] = (float)(u[1] * R);
        s->stars[k*4+2] = (float)(u[2] * R); s->stars[k*4+3] = (float)(RAND() * TAU);
    }
    rot_axis(1, 0, 0, -0.34, s->orient);
    s->auto_spin = (float)(AUTO_YAW * (cfg->spin / 35.0));
    s->target_d = (float)clampd(BASE_D / (cfg->size / 100.0), 3.6, 24);
    s->cam_d = s->target_d;
    s->charge = 0.3f; s->next_strike = 0.95f; s->crackle_t = 0.9f; s->arc_t = 2.4f;
    s->last_kick_strike = -10;
    s->glow_boost = 1;
    for (int r = 0; r < NRINGS; ++r) {
        s->rings[r] = (struct ring_state){.direction = 1, .scale = 1, .light_gain = 1};
        s->rings[r].velocity = (float)ring_defs[r].speed;
    }
    s->ref = (struct projection){274, 83, 7, 13, 1.26f * 1080};
    s->gem_scale = s->shard_scale = 1;
    s->shock_age = -1;
    s->mel_h = 0.5f;
    for (int k = 0; k < NDUST; ++k) respawn_dust(s, &s->dust[k], 3.5, 9, 1);
    update_models(s);
    if (cfg->lock_mode) {
        sim_set_lock(s, true);
        s->lock_mix = 1;
    }
}

#define BASE_DESKTOP_SHARDS 4

void sim_desktop_start(struct sim *s)
{
    s->desktop.enabled = true;
    s->charge = 0.04f;
}

void sim_desktop_stop(struct sim *s)
{
    free(s->desktop.windows);
    s->desktop = (struct desktop_scene){0};
}

void sim_desktop_quiet(struct sim *s)
{
    struct desktop_scene *d = &s->desktop;
    d->input = d->input_activity = d->energy = d->impulse = d->overload_charge = d->arc_timer = 0;
    d->overloaded = false;
    d->ndepartures = 0;
    for (int k = 0; k < DESKTOP_AXES; ++k) {
        struct desktop_turn *t = &d->turn[k];
        t->target = t->angle;
        t->tracking = false;
        struct ring_flip *f = &d->flip[k];
        f->dragging = false;
        f->duration = 0;
        f->queued = 0;
    }
    for (size_t k = 0; k < d->count; ++k) d->windows[k].pending = false;
    if (d->enabled) {
        s->shake = 0;
        int kept = 0;
        for (int k = 0; k < s->nbolts; ++k) {
            if (s->bolts[k].type == B_OVERLOAD_ARC || s->bolts[k].type == B_DISCHARGE) continue;
            if (kept != k) s->bolts[kept] = s->bolts[k];
            ++kept;
        }
        s->nbolts = kept;
    }
}

void sim_desktop_motion(struct sim *s, enum desktop_axis axis, double distance, bool tracking)
{
    if (!s->desktop.enabled || s->lock_target) return;
    struct desktop_turn *t = &s->desktop.turn[axis];
    double rotation = -distance * (axis == DESKTOP_WORKSPACES ? TAU : TAU / 2);
    t->target = t->angle + clampd(t->target - t->angle + rotation, -1.5 * TAU, 1.5 * TAU);
    t->tracking = tracking;
    s->desktop.impulse = fmaxf(s->desktop.impulse, tracking ? 0.36f : 0.48f);
}

static void pose_flip(struct ring_flip *f, double progress)
{
    f->progress = progress;
    for (int r = 0; r < NRINGS; ++r)
        f->angle[r] = remainder(f->base[r] + f->half_turn[r] * progress, TAU);
}

static void init_flip(struct sim *s, struct ring_flip *f)
{
    for (int r = 0; r < NRINGS; ++r) {
        f->base[r] = f->angle[r];
        f->half_turn[r] = RAND() < 0.5 ? PI : -PI;
    }
    f->progress = 0;
}

static void animate_flip(struct ring_flip *f, double target)
{
    f->from = f->progress;
    f->target = target;
    f->elapsed = 0;
    f->duration = 0.14 + 0.40 * fabs(target - f->from);
    if (target == f->from) f->duration = 0;
}

void sim_desktop_ring_flip(struct sim *s, enum desktop_axis axis, enum flip_input input, double progress)
{
    if (!s->desktop.enabled || s->lock_target) return;
    struct ring_flip *f = &s->desktop.flip[axis];
    switch (input) {
    case FLIP_SHORTCUT:
        if (f->duration || f->dragging) {
            /* Finish the current half-turn before starting the next one. */
            if (f->queued < 4) ++f->queued;
            return;
        }
        init_flip(s, f);
        animate_flip(f, 1);
        break;
    case FLIP_DRAG:
        if (!f->dragging) {
            init_flip(s, f);
            f->dragging = true;
            f->duration = 0;
            f->queued = 0;
        }
        pose_flip(f, clampd(progress, -1, 1));
        break;
    case FLIP_RELEASE:
        if (!f->dragging) return;
        f->dragging = false;
        animate_flip(f, progress);
        break;
    }
}

static void step_ring_flip(struct sim *s, struct ring_flip *f, double dt)
{
    if (f->dragging) return;
    while (f->duration || f->queued) {
        if (!f->duration) {
            --f->queued;
            init_flip(s, f);
            animate_flip(f, 1);
        }
        double remaining = f->duration - f->elapsed;
        if (dt < remaining) {
            f->elapsed += dt;
            double t = smooth01(f->elapsed / f->duration);
            pose_flip(f, f->from + (f->target - f->from) * t);
            return;
        }
        dt -= remaining;
        pose_flip(f, f->target);
        f->duration = 0;
    }
}

void sim_desktop_window(struct sim *s, uint64_t id, bool open, bool animate)
{
    struct desktop_scene *d = &s->desktop;
    size_t k = 0;
    while (k < d->count && d->windows[k].id != id) ++k;
    if (!open) {
        if (k == d->count) return;
        const struct window_shard *w = &d->windows[k];
        /* The shard stops counting immediately. Its last drawn position becomes
         * a short-lived target for the outgoing bolt, even during a birth. */
        if (animate && !w->pending && !s->lock_target && s->lock_mix < 0.08 && d->ndepartures < DESKTOP_DEPARTURES) {
            struct departure *out = &d->departures[d->ndepartures++];
            *out = (struct departure){.shard = w->shard, .age = -1};
            out->scale = window_shard_pos(s, w, out->impact);
        }
        d->windows[k] = d->windows[--d->count];
        return;
    }
    if (k < d->count) return;
    if (k == d->capacity) {
        size_t cap = d->capacity ? d->capacity * 2 : 16;
        struct window_shard *windows = realloc(d->windows, cap * sizeof(*windows));
        if (!windows) return;
        d->windows = windows;
        d->capacity = cap;
    }
    struct window_shard *w = &d->windows[d->count++];
    *w = (struct window_shard){.id = id, .born = -1, .pending = animate && !s->lock_target};
    /* Choose a free-ish gap without moving any existing shard. */
    double best = -1;
    for (int i = 0; i < 24; ++i) {
        double a = TAU * RAND(), score = TAU;
        for (int b = 0; b < BASE_DESKTOP_SHARDS; ++b)
            score = fmin(score, fabs(remainder(a - b * TAU / BASE_DESKTOP_SHARDS, TAU)));
        for (size_t j = 0; j < k; ++j)
            score = fmin(score, fabs(remainder(a - d->windows[j].shard.phase, TAU)));
        if (score > best) { w->shard.phase = (float)a; best = score; }
    }
    double ax[3];
    rand_unit(s, ax);
    for (int i = 0; i < 3; ++i) w->shard.ax[i] = (float)ax[i];
    w->shard.rad = (float)(2.22 + 0.48 * RAND());
    w->shard.size = (float)(0.078 + 0.03 * RAND());
    w->shard.spin = (float)(0.9 + 0.6 * RAND());
    w->shard.bob = (float)(TAU * RAND());
}

static void step_desktop(struct sim *s, double dt)
{
    struct desktop_scene *d = &s->desktop;
    d->impulse *= (float)exp(-dt / 0.48);
    /* Ignore short bursts before they can charge the gem or speed up the
     * rings. Desktop navigation and window impulses bypass this gate. */
    float raw = s->lock_target ? 0 : d->input;
    d->input_activity += (float)((raw - d->input_activity) * (1 - exp(-dt / 0.52)));
    const float threshold = 0.43f;
    float input = fmaxf(0, (d->input_activity - threshold) / (1 - threshold));
    float level = s->lock_target ? 0 : fmaxf(input, d->impulse);
    d->energy += (float)((level - d->energy) * (1 - exp(-dt / (level > d->energy ? 0.19 : 1.2))));
    for (int k = 0; k < DESKTOP_AXES; ++k) {
        struct desktop_turn *t = &d->turn[k];
        /* Follow the finger while held, then let the gem finish its turn
         * even after the compositor's camera has stopped. */
        t->angle += (t->target - t->angle) * (1 - exp(-dt / (t->tracking ? 0.025 : 0.25)));
        if (fabs(t->angle - t->target) < 0.0001) t->angle = t->target = remainder(t->target, TAU);
        step_ring_flip(s, &d->flip[k], dt);
    }
    /* Only real input can sustain overload. Window strikes and swipe impulses
     * contribute to energy, but never to this separate reservoir. */
    bool dense = raw > 0.85f && d->input_activity > 0.67f;
    d->overload_charge += (float)(((dense ? 1 : 0) - d->overload_charge) * (1 - exp(-dt / (dense ? 0.67 : 0.63))));
    d->overloaded = d->overload_charge > (d->overloaded ? 0.55f : 0.83f);
    if (!d->overloaded || s->lock_mix >= 0.08) { d->arc_timer = 0; return; }
    d->arc_timer -= (float)dt;
    if (d->arc_timer <= 0) {
        spawn_overload_arc(s, d->overload_charge);
        d->arc_timer = 0.15f + 0.10f * (float)RAND();
    }
}

static int nearest_crystal_vertex(const struct sim *s, const double *point, double *dir)
{
    int vertex = 0;
    double nearest = INFINITY;
    for (int v = 0; v < crystal.nv; ++v) {
        double from[3];
        crystal_vertex(s, v, from);
        double x = point[0] - from[0], y = point[1] - from[1], z = point[2] - from[2];
        double dist = x*x + y*y + z*z;
        if (dist < nearest) {
            vertex = v;
            nearest = dist;
            dir[0] = x; dir[1] = y; dir[2] = z;
        }
    }
    norm3(dir);
    return vertex;
}

static void shatter(struct sim *s, const double *impact)
{
    struct desktop_scene *d = &s->desktop;
    double ph = atan2(impact[2], impact[0]), rho = hypot(impact[0], impact[2]);
    for (int i = 0; i < 9; ++i) {
        /* Keep settled fragments in the normal mote population, recycling its
         * oldest additions if many windows are closed in a session. */
        struct fragment *p = &d->fragments[d->next_fragment];
        d->next_fragment = (d->next_fragment + 1) % DESKTOP_FRAGMENTS;
        if (d->nfragments < DESKTOP_FRAGMENTS) ++d->nfragments;
        struct mote *m = &p->orbit;
        m->rho = (float)clampd(rho + 1.25 * (RAND() - 0.5), 1.1, 3.1);
        m->w = (float)((0.12 + RAND() * 0.22) / sqrt(m->rho));
        m->phi = (float)remainder(ph + 0.85 * (RAND() - 0.5) - s->phase * m->w, TAU);
        m->y = (float)clampd(impact[1] + 1.7 * (RAND() - 0.5), -1.8, 1.8);
        m->tw = (float)(RAND() * TAU);
        m->ts = (float)(1 + RAND() * 3);
        p->born = s->time;
        double dir[3];
        rand_unit(s, dir);
        double speed = 1.8 + 3.5 * RAND();
        for (int j = 0; j < 3; ++j) { p->impact[j] = impact[j]; p->velocity[j] = dir[j] * speed; }
    }
}

static void step_departures(struct sim *s, double dt)
{
    struct desktop_scene *d = &s->desktop;
    for (size_t k = 0; k < d->ndepartures; ) {
        struct departure *out = &d->departures[k];
        if (out->age < 0) {
            struct bolt *b = new_bolt(s, B_DISCHARGE);
            if (b) {
                double dir[3];
                b->vertex = nearest_crystal_vertex(s, out->impact, dir);
                for (int j = 0; j < 3; ++j) b->end[j] = (float)out->impact[j];
                b->seed = (uint32_t)(RAND() * 1e6);
                b->life = 0.29f; b->every = 0.043f; b->regen = b->every; b->light = 0.70f;
                b->has_end = true;
                regenerate(s, b);
            }
            out->age = 0;
        } else if ((out->age += dt) >= SHATTER_TIME) {
            shatter(s, out->impact);
            d->impulse = fmaxf(d->impulse, 0.36f);
            s->flash = fmaxf(s->flash, 0.20f);
            d->departures[k] = d->departures[--d->ndepartures];
            continue;
        }
        ++k;
    }
}

static void birth_shard(struct sim *s)
{
    struct desktop_scene *d = &s->desktop;
    if (s->lock_target || s->lock_mix > 0.08 || s->time < d->next_birth) return;
    for (size_t k = 0; k < d->count; ++k) {
        struct window_shard *w = &d->windows[k];
        if (!w->pending) continue;
        w->pending = false;
        w->born = s->time;
        orbit_pos(s, &w->shard, w->shard.phase, w->impact);
        double dir[3];
        int vertex = nearest_crystal_vertex(s, w->impact, dir);
        strike_to(s, 0.72f, vertex, dir, w->impact);
        if (s->cfg.shake) s->shake = fmaxf(s->shake, 1.38f);
        d->impulse = fmaxf(d->impulse, 0.55f);
        d->next_birth = s->time + 0.18;
        return;
    }
}

static void launch_pulse(struct sim *s, struct ring_state *st, float intensity, float speed, float life)
{
    if (st->npulses == RING_PULSES) memmove(st->pulses, st->pulses + 1, sizeof(st->pulses[0]) * --st->npulses);
    st->pulses[st->npulses++] = (struct ring_pulse){
        .u = (float)RAND(), .speed = speed * (RAND() < 0.5 ? -1 : 1), .life = life, .intensity = intensity};
}

static void restart_rings(struct sim *s, float kick)
{
    for (int r = 0; r < NRINGS; ++r) {
        struct ring_state *st = &s->rings[r];
        st->stopped = false;
        st->impulse += 2.5f * kick;   /* a jolt back into motion */
        st->light_gain = 1 + kick;
    }
}

static void update_rings(struct sim *s, double dt)
{
    const struct music *m = &s->m;
    for (int r = 0; r < NRINGS; ++r) {
        struct ring_state *st = &s->rings[r];
        double nominal = ring_defs[r].speed;
        if (s->music) {
            /* Speed: near-still when quiet, very fast at energy peaks, and
             * winding up further as a build-up nears its drop. Each ring
             * leans on its own part: bass, hats/snares, vocals and risers. */
            double band = r == 0 ? m->bass : r == 1 ? m->density : fmax(m->brightness, m->vocals);
            double I = m->intensity;
            double rate = (0.3 + 3.2 * m->energy * m->energy * I) * (0.7 + 0.6 * band) * (1 + 1.5 * s->chaos);
            double target = st->stopped ? 0 : nominal * st->direction * (rate + st->impulse) * (1 - 0.8 * s->hush);
            st->velocity += (float)((target - st->velocity) * (1 - exp(-dt / 0.15)));
            float glimmer = r == 0 ? m->bass * m->energy * 0.6f : r == 1 ? m->density * 0.8f
                                   : 0.5f * m->vocals + 0.5f * m->brightness;
            st->glimmer = (glimmer + 0.3f * s->chaos) * (1 - 0.6f * s->calm);
            /* Radius: drawn in by tension, blown out by drops; critically
             * damped so it settles without bouncing. */
            double rest = 1 - 0.18 * m->tension * (1 - s->calm);
            st->scale_velocity += (float)((70 * (rest - st->scale) - 16.7 * st->scale_velocity) * dt);
            st->scale += (float)(st->scale_velocity * dt);
            /* Lights brighten with the ring's part and flare on hits. */
            float level = 0.35f + 0.8f * (float)band + 0.4f * m->energy;
            st->light_gain = level + (st->light_gain - level) * (float)exp(-dt / 0.25);
        } else {
            float energy = s->desktop.energy;
            st->velocity = (float)(nominal * (s->desktop.enabled ? 0.07 + 1.1 * energy : 1));
            st->glimmer = s->desktop.enabled ? 0.32f * energy : 0;
            st->scale = 1;
            st->scale_velocity = 0;
            st->light_gain = s->desktop.enabled ? 0.64f + 0.66f * energy : 1;
        }
        /* Bass pump: the kick's push arrives (inner ring first, rippling
         * outward), throwing the ring out a little and shoving it forward;
         * the spring and the speed easing bring it back before the next. */
        if (st->pump > 0) {
            st->pump_delay -= (float)dt;
            if (st->pump_delay <= 0) {
                if (s->music && !st->stopped) {
                    st->scale_velocity += 1.9f * st->pump;
                    st->velocity += (float)(nominal * st->direction * 2.2 * st->pump);
                    st->impulse += 1.4f * st->pump;
                }
                st->pump = 0;
            }
        }
        st->impulse *= (float)exp(-dt * 2.5);
        st->angle += st->velocity * dt * (1 - s->lock_mix);
        if (s->lock_mix > 0) {
            s->lock_ring_spin[r] += (0.057 + 0.022 * r) * dt * s->lock_mix;
            if (s->lock_mix == 1) s->lock_ring_spin[r] = remainder(s->lock_ring_spin[r], TAU);
        }
        /* The travelling lights ride with the ring's speed. */
        double travel = s->music ? fabs(st->velocity / nominal) : 1;
        st->light += dt * (travel * (1 - s->lock_mix) + 0.09 * s->lock_mix);
        int kept = 0;
        for (int k = 0; k < st->npulses; ++k) {
            struct ring_pulse *p = &st->pulses[k];
            p->age += (float)dt;
            if (p->age < p->life) st->pulses[kept++] = *p;
        }
        st->npulses = kept;
    }
}

static void queue_kicks(struct sim *s, const float *kicks, int n)
{
    for (int i = 0; i < n && s->npending < 16; ++i) {
        float k = kicks[i];
        s->pending[s->npending++] = k < 0 ? 0 : k > 1 ? 1 : k;
    }
}

void sim_music(struct sim *s, const struct music *m, const float *kicks, int nkicks,
               const float *hats, int nhats, int drops, int lifts)
{
    s->music = true;
    s->pitch_orbits = true;
    s->m = *m;
    queue_kicks(s, kicks, nkicks);
    for (int i = 0; i < nhats && s->npending_hats < 16; ++i) s->pending_hats[s->npending_hats++] = hats[i];
    s->pending_drops += drops;
    s->pending_lifts += lifts;
}

void sim_cut(struct sim *s) { s->pending_cuts++; }
void sim_brief(struct sim *s) { s->pending_briefs++; }
void sim_charge(struct sim *s) { s->pending_charges++; }
void sim_release(struct sim *s) { s->pending_releases++; }

/* Melody height on a stiff, critically damped spring (steps stay crisp
 * without jumping), and the lean. The spring is solved exactly, like the
 * lock spring: explicit integration of this stiffness diverges for steps
 * above 1/w (45 ms), which real frame times reach. */
static void update_melody(struct sim *s, double dt)
{
    const bool music = s->music;
    float target_on = music ? fminf(1, s->m.voice * 1.6f) : 0;
    s->mel_on += (target_on - s->mel_on) * (float)(1 - exp(-dt / (target_on > s->mel_on ? 0.06 : 0.35)));
    const double w = 22, h0 = s->mel_h;
    double target = music ? s->m.melody : 0.5;
    double y = s->mel_h - target, v = s->mel_hv;
    double c = v + w * y, decay = exp(-w * dt);
    s->mel_h = (float)(target + (y + c * dt) * decay);
    s->mel_hv = (float)((v - w * c * dt) * decay);
    double slope = dt > 0 ? (s->mel_h - h0) / dt : 0;
    s->mel_slope += (float)((slope - s->mel_slope) * (1 - exp(-dt / 0.35)));
    /* lean: the picture rises with the pitch and rolls toward a rising or
     * falling line; eases home when nobody sings */
    double I = music ? 0.6 + 0.4 * s->m.intensity : 0;
    double rise = 0.16 * (s->mel_h - 0.5) * s->mel_on * I;
    double roll = clampd(0.09 * s->mel_slope, -0.06, 0.06) * s->mel_on * I;
    double k = 1 - exp(-dt / 0.25);
    s->lean_rise += (float)((rise - s->lean_rise) * k);
    s->lean_roll += (float)((roll - s->lean_roll) * k);
    s->mel_flash *= (float)exp(-dt * 4);
}

void sim_note(struct sim *s, float midi, float velocity, float duration)
{
    if (s->npending_notes >= 16) return;
    float *n = s->pending_notes[s->npending_notes++];
    n[0] = midi; n[1] = velocity; n[2] = duration;
}

void sim_step(struct sim *s, double dt)
{
    s->time += dt;
    step_lock(s, dt);
    const double lock = s->lock_mix;
    const struct music *m = &s->m;
    bool music = s->music;
    bool desktop = s->desktop.enabled && !music;
    if (desktop) step_desktop(s, dt);
    /* Motion (spin, rings, shards, motes, twinkle, sparks) runs on its own
     * clock: slow in breakdowns, fast in drops, hurrying into a drop. */
    /* chaos: a build-up gets frantic as it nears the drop. calm: the drop
     * itself lands almost frozen, then eases back into the groove. */
    /* Intensity (absolute, across songs) sets how big every reaction is. */
    const float I = music ? m->intensity : 1;
    s->chaos = music ? powf(m->tension, 1.5f) * I : 0;
    /* Held while the rings are stopped; a drop without a following kick
     * releases on its own after 2 s. */
    if (s->rings[0].stopped && s->time - s->stopped_at > 2) restart_rings(s, 0.6f);
    if (s->rings[0].stopped) s->calm = 1;
    else s->calm *= (float)exp(-dt / 0.35);
    if (s->pending_cuts) { s->hushed = music; s->pending_cuts = 0; }
    s->hush += (float)(((s->hushed ? 1 : 0) - s->hush) * (1 - exp(-dt / (s->hushed ? 0.12 : 0.05))));
    double speed = music ? (0.4 + (1.3 * m->energy + 0.4 * m->tension) * I + 0.8 * s->chaos) * (1 - 0.88 * s->calm) : 1;
    if (desktop) speed = 0.13 + 0.8 * s->desktop.energy;
    /* Held breath: motion slows to a crawl until the impact. */
    speed *= (1 - 0.85 * s->hush) * (1 - 0.94 * lock);
    s->phase += dt * speed;
    /* Build-up gravity: rises with the square of tension, scaled by intensity. */
    /* Only energetic songs implode and go supernova: none at intensity 0.45
     * and below, in full from 0.75. */
    double nova = clampd((I - 0.45) / 0.3, 0, 1);
    nova = nova * nova * (3 - 2 * nova);
    s->nova = (float)nova;
    s->pull = music ? (float)(m->tension * m->tension * I * nova) : 0;
    /* The hypernova's charge is the golden lightning alone: no infall. */
    if (s->hyper) s->pull = 0;
    const float pull = s->pull;
    /* Small gems: orbit and spin faster, pulled in tight by the build-up. */
    s->shard_orbit += dt * 0.21 * speed * (1 + 3 * pull);
    s->shard_spin += dt * speed * (1 + 4 * pull);
    /* Never interacted with: always idle, no inertial drag. */
    double spin_target = AUTO_YAW * (s->cfg.spin / 35.0);
    s->auto_spin += (float)((spin_target - s->auto_spin) * (1 - exp(-dt * 0.6)));
    if (fabsf(s->auto_spin) > 1e-4f) {
        double a[9];
        rot_axis(0, 1, 0, s->auto_spin * dt * speed * (1 - lock), a);
        mul3(s->orient, a, s->orient);
        ortho(s->orient);
    }
    double base_d = clampd(BASE_D / (s->cfg.size / 100.0), 3.6, 24);
    s->target_d = (float)(music ? base_d * (1 - 0.16 * m->tension * I) : base_d); /* lean in */
    s->cam_d += (float)((s->target_d - s->cam_d) * (1 - exp(-dt * 9)));
    update_models(s);

    s->flash *= (float)exp(-dt * 5.2);
    s->shake *= (float)exp(-dt * 8);
    int st = s->cfg.strikes;
    if (music) {
        /* The crystal heats up through a build-up instead of on a timer. */
        double heat = 0.1 + 0.9 * m->tension;
        s->charge += (float)((heat - s->charge) * (1 - exp(-dt * 3)));
        s->glow_boost = 0.65f + (0.55f * m->energy + 0.35f * m->tension) * I;
        s->glimmer = m->density * (0.4f + 0.6f * m->energy) + 0.5f * m->tension * m->brightness;
    } else if (desktop) {
        float energy = s->desktop.energy;
        birth_shard(s);
        s->charge += (float)(((0.04 + 0.7 * energy) - s->charge) * (1 - exp(-dt * 3)));
        s->glow_boost = 0.78f + 0.42f * energy;
        s->glimmer = 0.4f * energy;
    } else {
        double charge_time = st > 0 ? 14 * pow(0.8, st - 1) : 12;
        s->charge = (float)fmin(1, s->charge + dt * (1 - lock) / charge_time);
        s->charge += (float)((0.22 - s->charge) * (1 - exp(-dt * 3 * lock)));
        if (lock < 0.08 && !s->lock_target && st > 0 && s->charge >= s->next_strike) spawn_strike(s, 1);
        s->glow_boost = 1;
        s->glimmer = 0;
    }
    s->audio_bass *= (float)exp(-dt * (music ? 6 : 4));

    /* Hypernova. The brief drop: a strike, a flash and a pump, the rings keep
     * going. The charge starts. The release is a drop, bigger and golden. */
    bool release = false;
    if (music) {
        for (; s->pending_briefs > 0; --s->pending_briefs) {
            /* the held breath ends; the build-up goes on, as the charge */
            s->hushed = false;
            s->hush = 0;
            spawn_strike(s, 0.5f + 0.5f * I);
            s->flash = fmaxf(s->flash, 0.5f * I);
            s->gem_scale_v += 2.0f * I;
            s->shard_glow = fmaxf(s->shard_glow, 0.6f);
            s->cam_d *= 1 - 0.08f * I;
            for (int r = 0; r < NRINGS; ++r) s->rings[r].scale_velocity += 1.6f;
        }
        for (; s->pending_charges > 0; --s->pending_charges) { s->hyper = true; s->hyper_t = 0; }
        for (; s->pending_releases > 0; --s->pending_releases) { s->pending_drops++; release = true; }
    }
    s->pending_briefs = s->pending_charges = s->pending_releases = 0;

    /* The drop: a burst of full strikes, a white flash, shake and a punch-in. */
    for (; s->pending_drops > 0; --s->pending_drops) {
        /* Three strikes for an EDM drop, a single softer one for a ballad's. */
        int strikes = 1 + (int)floor(2.99 * pow(I, 1.5));
        for (int k = 0; k < strikes; ++k) spawn_strike(s, 0.4f + 0.6f * I);
        s->flash = fmaxf(s->flash, 0.45f + 0.55f * I);
        if (s->cfg.shake) s->shake = fmaxf(s->shake, I * I);
        s->cam_d *= 1 - 0.22f * I;
        s->audio_bass = 0.5f + 0.5f * I;
        s->last_kick_strike = (float)s->time;
        s->calm = 1;
        s->hushed = false;
        s->hush = 0;
        s->stopped_at = (float)s->time;
        /* The rings stop dead and blow outward; their lights halt with them. */
        for (int r = 0; r < NRINGS; ++r) {
            struct ring_state *st = &s->rings[r];
            st->stopped = true;
            st->impulse = 0;
            st->velocity = 0;
            st->scale_velocity += 2.5f;
            st->light_gain = 1.6f;
        }
        /* Supernova: the gem bursts, the small gems are flung out glowing,
         * the dust blasts outward and a shockwave races across the screen. */
        float nv = s->nova * I, big = release ? 1.6f : 1;
        if (nv > 0.01f) {
            s->gem_scale_v += 4.5f * nv * big;
            s->shard_scale_v += 7 * nv * big;
            s->shard_glow = nv;
            explode_dust(s, nv * big);
            s->shock_age = 0;
            s->shock_power = (0.4f + 0.6f * I) * s->nova * big;
        }
        s->shock_gold = release && nv > 0.01f;
        if (release) { s->hyper = false; s->gold = s->shock_gold ? 1 : 0; }
    }
    /* The beat coming in: one strike and a smaller punch. */
    for (; s->pending_lifts > 0; --s->pending_lifts) {
        spawn_strike(s, 0.85f * (0.4f + 0.6f * I));
        s->cam_d *= 1 - 0.1f * I;
        s->last_kick_strike = (float)s->time;
        s->calm = fmaxf(s->calm, 0.5f);
        for (int r = 0; r < NRINGS; ++r) s->rings[r].scale_velocity += 1.2f;
    }
    for (int k = 0; k < s->npending; ++k) {
        float kick = s->pending[k];
        if (music) {
            /* The first kick after a drop sets the stopped rings going again. */
            if (s->rings[0].stopped && s->time - s->stopped_at > 0.15) restart_rings(s, kick);
            /* Inner ring: kicks. A shove, a flare of its lights, and a light
             * pulse racing round it. */
            struct ring_state *in = &s->rings[0];
            if (!in->stopped) {
                in->light_gain = fmaxf(in->light_gain, 1 + kick);
                launch_pulse(s, in, kick, 0.35f, 0.7f);
            }
            /* Every ring is pumped by the kick, the inner one hardest. */
            float push = kick * (0.35f + 0.65f * m->bass) * (0.4f + 0.6f * I) * (1 - 0.6f * s->hush);
            static const float weight[NRINGS] = {1.0f, 0.7f, 0.5f};
            for (int r = 0; r < NRINGS; ++r) {
                struct ring_state *st = &s->rings[r];
                if (st->stopped) continue;
                st->pump = fmaxf(st->pump, push * weight[r]);
                st->pump_delay = 0.04f * r;
            }
        }
        /* Every kick pulses the core, heart and ring lights. */
        s->audio_bass = fmaxf(s->audio_bass, kick * (0.45f + 0.55f * m->energy) * (0.4f + 0.6f * I));
        /* Calm songs strike only now and then, and softly. */
        bool groove = !music || (m->drive > 0.5f && m->energy > 0.5f && RAND() < 2 * I * I);
        if (kick >= STRONG_KICK && groove && s->time - s->last_kick_strike >= 0.3) {
            float q = (kick - STRONG_KICK) / (1 - STRONG_KICK);
            spawn_strike(s, (0.55f + 0.45f * q) * (music ? (0.7f + 0.3f * m->energy) * (0.4f + 0.6f * I) : 1));
            s->last_kick_strike = (float)s->time;
        } else if (kick > 0.2f) {
            s->charge = (float)fmin(1, s->charge + 0.05 * kick);
            spawn_arc(s);
            s->flash = fmaxf(s->flash, (0.08f + 0.14f * kick) * I);
        } else {
            spawn_crackle(s);
        }
    }
    s->npending = 0;
    /* Middle ring: hi-hats and snares, quick short pulses. */
    for (int k = 0; k < s->npending_hats; ++k) {
        float hat = s->pending_hats[k];
        struct ring_state *mid = &s->rings[1];
        if (mid->stopped) continue;
        launch_pulse(s, mid, 0.6f * hat, 0.6f, 0.35f);
        mid->impulse += 0.25f * hat;
        mid->light_gain = fmaxf(mid->light_gain, 1 + 0.5f * hat);
    }
    s->npending_hats = 0;
    /* Melody: each sung note brightens the glowing motes and sparkles the
     * gem a little. */
    for (int k = 0; k < s->npending_notes; ++k) {
        const float *n = s->pending_notes[k];
        s->mel_flash = fmaxf(s->mel_flash, 0.3f + 0.7f * n[1]);
        s->note_spark = fmaxf(s->note_spark, 0.25f + 0.35f * n[1]);
    }
    s->npending_notes = 0;
    s->note_spark *= (float)exp(-dt * 6);
    update_melody(s, dt);
    update_rings(s, dt);
    if (music) {
        /* Gem: squeezed by the build-up, an underdamped spring after the drop. */
        float rest = 1 - 0.14f * pull;
        s->gem_scale_v += (float)((60 * (rest - s->gem_scale) - 7 * s->gem_scale_v) * dt);
        s->gem_scale += (float)(s->gem_scale_v * dt);
        rest = 1 - 0.5f * pull;
        s->shard_scale_v += (float)((40 * (rest - s->shard_scale) - 7 * s->shard_scale_v) * dt);
        s->shard_scale += (float)(s->shard_scale_v * dt);
        s->shard_glow = fmaxf(0.7f * pull, s->shard_glow * (float)exp(-dt * 1.5));
        update_dust(s, dt);
        if (s->hyper && s->nova > 0.01f) {
            /* The charge: the small gems drive golden lightning into the gem,
             * each bolt shifting it further toward gold. */
            s->hyper_t += (float)dt;
            double p = 1 - exp(-s->hyper_t / 1.1);
            if (RAND() < dt * (5 + 12 * p) * s->nova) {
                struct bolt *b = spawn_shard_arc(s);
                if (b) {
                    b->gold = true;
                    b->life = (float)(0.18 + RAND() * 0.14);
                    b->light = 0.95f;
                    s->gold += (1 - s->gold) * 0.06f;
                    s->flash = fmaxf(s->flash, 0.12f);
                }
            }
            s->gold = fmaxf(s->gold, (float)(0.85 * p * s->nova));
            s->shard_glow = fmaxf(s->shard_glow, (float)(0.5 + 0.5 * p));
            s->charge = fmaxf(s->charge, (float)p);
        } else {
            if (pull > 0.25f && !s->hushed && RAND() < dt * pull * 6) spawn_shard_arc(s);
            /* gold fades back to the accent after the hypernova */
            s->gold *= (float)exp(-dt / (s->shock_gold && s->shock_age >= 0 && s->shock_age < 0.8 ? 6 : 1.6));
        }
    } else {
        s->gem_scale = s->shard_scale = 1;
        s->gem_scale_v = s->shard_scale_v = 0;
        s->shard_glow = 0;
    }
    if (s->shock_age >= 0 && (s->shock_age += (float)dt) > (s->shock_gold ? 3.2f : 2.5f)) {
        s->shock_age = -1;
        s->shock_gold = false;
    }
    if (!music) { s->gold = 0; s->hyper = false; }

    s->crackle_t -= (float)dt;
    if (s->crackle_t <= 0) {
        if (lock < 0.08 && !s->lock_target && !desktop) spawn_crackle(s);
        s->crackle_t = (float)((0.45 + RAND() * 1.5) / (music ? 0.6 + 3 * s->glimmer + 2 * m->tension : 1));
    }
    s->arc_t -= (float)dt;
    if (s->arc_t <= 0) {
        if (lock < 0.08 && !s->lock_target && !desktop) spawn_arc(s);
        s->arc_t = (float)((2.0 + RAND() * 3.6 * (1.15 - s->charge)) *
                           (st > 0 ? clampd(1.5 - st * 0.1, 0.5, 1.5) : 1.8) /
                           (music ? 0.5 + 1.5 * m->energy : 1));
    }

    int kept = 0;
    for (int k = 0; k < s->nbolts; ++k) {
        struct bolt *b = &s->bolts[k];
        b->age += (float)dt;
        if (b->age >= b->life) continue;
        while (b->stroke_hit < b->nstrokes && b->age >= b->strokes[b->stroke_hit]) {
            s->flash = fmaxf(s->flash, 0.55f * b->power);
            b->stroke_hit++;
        }
        b->regen -= (float)dt;
        if (b->regen <= 0) { b->regen = b->every; regenerate(s, b); }
        if (kept != k) memcpy(&s->bolts[kept], b, sizeof(*b));
        kept++;
    }
    s->nbolts = kept;
    if (desktop) step_departures(s, dt);
}

/* ---------------------------------------------------------------- layout */

void frame_free(struct frame *f)
{
    free(f->falloff);
    *f = (struct frame){0};
}

bool frame_layout(struct frame *f, int W, int H, const struct settings *cfg)
{
    int target = cfg->density == 1 ? 88 : cfg->density == 3 ? 50 : 68;
    int cell_w = (int)fmax(4, jsround(fmin(W, H) / (double)target / 1.85));
    int cell_h = (int)jsround(cell_w * 1.85);
    int cols = W / cell_w, rows = H / cell_h;
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (f->falloff && f->width == W && f->height == H) return true;
    if ((long)cols * rows > (1L << 21)) return false;
    frame_free(f);
    int n = cols * rows;
    size_t floats = (size_t)n * 10, bytes = (size_t)n * 5, doubles = (size_t)cols + rows;
    char *mem = calloc(1, doubles * sizeof(double) + floats * sizeof(float) + (size_t)n * sizeof(uint16_t) + bytes);
    if (!mem) return false;
    f->falloff = (double *)mem;
    float *fl = (float *)(f->falloff + doubles);
    f->zb = fl; f->va = fl + n; f->vb = fl + 2*n; f->line_i = fl + 3*n;
    f->emis = fl + 4*n; f->glow = fl + 5*n; f->tmp = fl + 6*n;
    f->hue = fl + 7*n; f->emis_g = fl + 8*n; f->glow_g = fl + 9*n;
    f->fid = (uint16_t *)(fl + 10*n);
    uint8_t *by = (uint8_t *)(f->fid + n);
    f->mat = by; f->line_g = by + n; f->line_k = by + 2*n; f->out_g = by + 3*n; f->out_t = by + 4*n;
    f->width = W; f->height = H; f->cols = cols; f->rows = rows; f->n = n;
    f->cw = cell_w; f->ch = cell_h;
    f->ox = (W - cols * cell_w) / 2; f->oy = (H - rows * cell_h) / 2;
    f->focal = (float)(1.26 * fmin(W, H) * (H > W * 1.45 ? 1.1 : 1));
    f->blur_x = (int)fmax(1, jsround(cols / 55.0));
    f->blur_y = (int)fmax(1, jsround(f->blur_x * (double)cell_w / cell_h));
    return true;
}

/* -------------------------------------------------------------- rendering */

#define MAXV 1024
struct ctx {
    struct sim *s;
    struct frame *f;
    double D, cx, cy, fx, fy, zoom;
    float VX[MAXV], VY[MAXV], VZ[MAXV], SX[MAXV], SY[MAXV], LV[MAXV];
    float CVZ[16], CSX[16], CSY[16];
    uint8_t face_vis[32];
    float lights[12];
    int nlights;
    double core_i, core_x, core_y, core_z;
    double heart_x, heart_y, heart_amp, heart_inv;
};

static const double KX = -0.45, KY = 0.66, KZ = -0.6, FX = 0.5, FY = -0.55, FZ = -0.67;

static void transform_verts(struct ctx *c, const float *P, int n, const double *M, double sc,
                            double tx, double ty, double tz)
{
    double Fx = c->fx, Fy = c->fy, hx = c->cx, hy = c->cy;
    for (int k = 0; k < n; ++k) {
        double x = P[k*3] * sc, y = P[k*3+1] * sc, z = P[k*3+2] * sc;
        double vx = M[0]*x + M[1]*y + M[2]*z + tx;
        double vy = M[3]*x + M[4]*y + M[5]*z + ty;
        double vz = M[6]*x + M[7]*y + M[8]*z + tz;
        c->VX[k] = (float)vx; c->VY[k] = (float)vy; c->VZ[k] = (float)vz;
        double iz = 1 / (vz > 0.05 ? vz : 0.05);
        c->SX[k] = (float)(hx + vx * iz * Fx);
        c->SY[k] = (float)(hy - vy * iz * Fy);
    }
}

static double shade(const struct ctx *c, double nx, double ny, double nz,
                    double px, double py, double pz, double core_w, double spec_w)
{
    double il = 1 / sqrt(px*px + py*py + pz*pz);
    double vx = -px * il, vy = -py * il, vz = -pz * il;
    double ndv = nx*vx + ny*vy + nz*vz, v = 0.05;
    double nk = nx*KX + ny*KY + nz*KZ;
    if (nk > 0) v += nk * 0.36;
    double nf = nx*FX + ny*FY + nz*FZ;
    if (nf > 0) v += nf * 0.1;
    double hx = KX + vx, hy = KY + vy, hz = KZ + vz;
    double nh = (nx*hx + ny*hy + nz*hz) / sqrt(hx*hx + hy*hy + hz*hz);
    if (nh > 0) { double n2 = nh*nh, n4 = n2*n2, n8 = n4*n4; v += n8 * n8 * n8 * spec_w; }
    double rr = 1 - fabs(ndv);
    v += rr * rr * rr * 0.4;
    if (core_w > 0) {
        double lx = c->core_x - px, ly = c->core_y - py, lz = c->core_z - pz;
        double d2 = lx*lx + ly*ly + lz*lz;
        double nl = (nx*lx + ny*ly + nz*lz) / sqrt(d2);
        if (nl > 0) v += nl * core_w * c->core_i / (1 + d2 * 0.3);
    }
    for (int k = 0; k < c->nlights; ++k) {
        const float *L = &c->lights[k * 4];
        double lx = L[0] - px, ly = L[1] - py, lz = L[2] - pz;
        double d2 = lx*lx + ly*ly + lz*lz;
        double nl = (nx*lx + ny*ly + nz*lz) / sqrt(d2);
        if (nl > 0) v += nl * L[3] / (1 + d2 * 0.45);
    }
    return v;
}

static void raster_tri(struct ctx *c, double x0, double y0, double z0, double x1, double y1, double z1,
                       double x2, double y2, double z2, double a0, double a1, double a2,
                       double b0, double b1, double b2, uint8_t m, uint16_t fidv, double fat)
{
    struct frame *f = c->f;
    double area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
    /* Also skips non-finite triangles, whose bounds fmin/fmax would widen to the whole grid. */
    if (!(fabs(area) >= 1e-9) || !isfinite(area)) return;
    double minX = fmin(x0, fmin(x1, x2)) - fat, maxX = fmax(x0, fmax(x1, x2)) + fat;
    double minY = fmin(y0, fmin(y1, y2)) - fat, maxY = fmax(y0, fmax(y1, y2)) + fat;
    int ix0 = (int)fmax(0, ceil(minX - 0.5)), ix1 = (int)fmin(f->cols - 1, floor(maxX - 0.5));
    int iy0 = (int)fmax(0, ceil(minY - 0.5)), iy1 = (int)fmin(f->rows - 1, floor(maxY - 0.5));
    if (ix0 > ix1 || iy0 > iy1) return;
    double inv = 1 / area, t0 = -1e-6, t1 = -1e-6, t2 = -1e-6;
    if (fat > 0) {
        double aa = fabs(area);
        t0 = -fat * sqrt((x2 - x1) * (x2 - x1) + (y2 - y1) * (y2 - y1)) / aa;
        t1 = -fat * sqrt((x0 - x2) * (x0 - x2) + (y0 - y2) * (y0 - y2)) / aa;
        t2 = -fat * sqrt((x1 - x0) * (x1 - x0) + (y1 - y0) * (y1 - y0)) / aa;
    }
    for (int cy = iy0; cy <= iy1; ++cy) {
        double py = cy + 0.5;
        int row = cy * f->cols;
        for (int cx = ix0; cx <= ix1; ++cx) {
            double px = cx + 0.5;
            double w0 = ((x1 - px) * (y2 - py) - (x2 - px) * (y1 - py)) * inv;
            if (w0 < t0) continue;
            double w1 = ((x2 - px) * (y0 - py) - (x0 - px) * (y2 - py)) * inv;
            if (w1 < t1) continue;
            double w2 = 1 - w0 - w1;
            if (w2 < t2) continue;
            if (fat > 0) {
                if (w0 < 0) w0 = 0;
                if (w1 < 0) w1 = 0;
                if (w2 < 0) w2 = 0;
                double sm = w0 + w1 + w2;
                w0 /= sm; w1 /= sm; w2 /= sm;
            }
            double z = w0 * z0 + w1 * z1 + w2 * z2;
            int i = row + cx;
            if (z < f->zb[i]) {
                f->zb[i] = (float)z; f->mat[i] = m; f->fid[i] = fidv;
                f->va[i] = (float)(w0 * a0 + w1 * a1 + w2 * a2);
                f->vb[i] = (float)(w0 * b0 + w1 * b1 + w2 * b2);
            }
        }
    }
}

static void plot_halo(struct ctx *c, int cx, int cy, double I, double z)
{
    struct frame *f = c->f;
    if (cx < 0 || cy < 0 || cx >= f->cols || cy >= f->rows) return;
    int i = cy * f->cols + cx;
    if (z > f->zb[i] + 0.06) return;
    if (I > f->line_i[i]) { f->line_i[i] = (float)I; f->line_g[i] = I > 0.32 ? G_COLON : G_DOT; f->line_k[i] = K_HALO; }
    f->emis[i] += (float)(I * 0.3);
}

static void draw_line(struct ctx *c, double x0, double y0, double z0, double x1, double y1, double z1,
                      double I, int kind, double bias, bool thick)
{
    struct frame *f = c->f;
    int cols = f->cols, rows = f->rows;
    if (z0 < NEAR || z1 < NEAR) return;
    if ((x0 < 0 && x1 < 0) || (x0 >= cols && x1 >= cols) || (y0 < 0 && y1 < 0) || (y0 >= rows && y1 >= rows)) return;
    double dx = x1 - x0, dy = y1 - y0, adx = fabs(dx), ady = fabs(dy);
    int n = (int)fmax(1, ceil(fmax(adx, ady)));
    double px = adx * f->cw, py = ady * f->ch;
    uint8_t g;
    bool horiz = false, vert = false;
    if (py < px * 0.42) { g = G_DASH; horiz = true; }
    else if (px < py * 0.42) { g = G_PIPE; vert = true; }
    else g = ((dx > 0) == (dy > 0)) ? G_BS : G_SL;
    double em = kind == K_BOLT || kind == K_GOLD ? 1.45 : kind == K_DUST ? 0.15 : 0.5;
    for (int st = 0; st <= n; ++st) {
        double t = (double)st / n, fx = x0 + dx * t, fy = y0 + dy * t;
        int cx = (int)floor(fx), cy = (int)floor(fy);
        if (cx < 0 || cy < 0 || cx >= cols || cy >= rows) continue;
        int i = cy * cols + cx;
        double z = z0 + (z1 - z0) * t;
        if (z > f->zb[i] + bias) continue;
        uint8_t gg = g;
        if (horiz && fy - cy > 0.68) gg = G_US;
        if (I > f->line_i[i]) { f->line_i[i] = (float)I; f->line_g[i] = gg; f->line_k[i] = (uint8_t)kind; }
        f->emis[i] += (float)(I * em);
        if (thick) {
            double hi = I * 0.36;
            if (!horiz) { plot_halo(c, cx - 1, cy, hi, z); plot_halo(c, cx + 1, cy, hi, z); }
            if (!vert) { plot_halo(c, cx, cy - 1, hi, z); plot_halo(c, cx, cy + 1, hi, z); }
        }
    }
}

static void project_frame(const struct ctx *c, double x, double y, double z, float *out)
{
    const struct frame *f = c->f;
    struct projection p = {f->cols, f->rows, f->cw, f->ch, f->focal};
    project(c->s, &p, x, y, z, out);
    if (c->s->lock_mix > 0) {
        out[0] = (float)(c->cx + (out[0] - f->cols * 0.5) * c->zoom);
        double bob_offset = c->s->bob * c->s->lock_mix / fmax(out[2], 0.05) * c->fy;
        out[1] = (float)(c->cy + (out[1] - f->rows * 0.5) * c->zoom + bob_offset);
    }
}

static void box_h(const struct frame *f, const float *src, float *dst, int r)
{
    int cols = f->cols, last = cols - 1;
    float norm = 1.0f / (2 * r + 1);
    for (int y = 0; y < f->rows; ++y) {
        const float *row = src + y * cols;
        float *out = dst + y * cols, acc = 0;
        for (int k = -r; k <= r; ++k) acc += row[k < 0 ? 0 : k > last ? last : k];
        for (int x = 0; x < cols; ++x) {
            out[x] = acc * norm;
            int add = x + r + 1, sub = x - r;
            acc += row[add > last ? last : add] - row[sub < 0 ? 0 : sub];
        }
    }
}

static void box_v(const struct frame *f, const float *src, float *dst, int r)
{
    int cols = f->cols, last = f->rows - 1;
    float norm = 1.0f / (2 * r + 1);
    for (int x = 0; x < cols; ++x) {
        float acc = 0;
        for (int k = -r; k <= r; ++k) acc += src[(k < 0 ? 0 : k > last ? last : k) * cols + x];
        for (int y = 0; y <= last; ++y) {
            dst[y * cols + x] = acc * norm;
            int add = y + r + 1, sub = y - r;
            acc += src[(add > last ? last : add) * cols + x] - src[(sub < 0 ? 0 : sub) * cols + x];
        }
    }
}

static void compose(struct ctx *c)
{
    struct sim *s = c->s;
    struct frame *f = c->f;
    const double lock = s->lock_mix;
    const double time = s->phase, flash = s->flash * (1 - lock), charge = s->charge;
    const float gold = s->gold;
    int cols = f->cols, rows = f->rows, cw = f->cw, ch = f->ch;
    int spark_tick = (int)floor(time * 14);
    double spark_p = (0.005 + charge * 0.012) * (1 + 3 * s->glimmer + 5 * s->note_spark) * (1 - lock);
    double tb = time * (2.4 + charge * 2.6);
    for (int cy = 0; cy < rows; ++cy) {
        int row = cy * cols, bay_row = (cy & 3) * 4;
        double dyh = (cy + 0.5 - c->heart_y) * ch;
        for (int cx = 0; cx < cols; ++cx) {
            int i = row + cx;
            double li = f->line_i[i];
            if (li > 0) {
                int k = f->line_k[i], t;
                if (k == K_BOLT || k == K_GOLD) t = li > 0.78 ? 11 : 7 + (int)jsround(li * 4);
                else if (k == K_EDGE) t = 7 + (int)jsround(li * 4);
                else if (k == K_DUST) t = 2 + (int)jsround(li * 9);
                else t = 3 + (int)jsround(li * 8);
                f->out_g[i] = f->line_g[i];
                f->out_t[i] = (uint8_t)(t > 11 ? 11 : t);
                f->hue[i] = k == K_GOLD ? 1.0f : k == K_EDGE ? gold : 0;
                if (k == K_GOLD) f->emis[i] += (float)(li * 0.6);
                if (k == K_EDGE) f->emis[i] += (float)(li * 0.6);
                if (k == K_DUST) f->emis[i] += (float)(li * 0.25);
                continue;
            }
            int m = f->mat[i];
            if (m == M_NONE) { f->out_g[i] = 0; continue; }
            double bay = BAYER[bay_row + (cx & 3)], lum, e, tb2 = 0;
            if (m == M_CRYSTAL) {
                f->hue[i] = gold;
                double y = f->vb[i];
                double band = 0.5 + 0.5 * sin(y * 5.0 - tb);
                band = band * band; band = band * band * band;
                double fine = 0.5 + 0.5 * sin(y * 17 + time * 7 + f->fid[i] * 2.1);
                double dxh = (cx + 0.5 - c->heart_x) * cw;
                double heart = exp(-(dxh * dxh + dyh * dyh) * c->heart_inv) * c->heart_amp;
                double structure = 0.15 + f->va[i] * 0.55 + band * 0.36 + fine * 0.05 + flash * 0.05;
                double heat = structure + heart * 0.95 + flash * 0.1 + charge * 0.07;
                e = 0.18 + band * 0.4 + heart * 0.7 + charge * 0.1;
                f->emis[i] += (float)e;
                if (hash2(i, spark_tick) < spark_p) {
                    f->out_g[i] = hash2(spark_tick, i) < 0.5 ? G_STAR : G_PLUS;
                    f->out_t[i] = 11;
                    f->emis[i] += 0.4f;
                    continue;
                }
                int qc = (int)jsround(structure * 12 + bay * 0.9);
                f->out_g[i] = (uint8_t)(qc < 1 ? 1 : qc > 11 ? 11 : qc);
                int tc = (int)jsround(heat * 11 + 0.6);
                f->out_t[i] = (uint8_t)(tc < 2 ? 2 : tc > 11 ? 11 : tc);
                continue;
            } else if (m == M_RING) {
                const struct ring_def *d = &ring_defs[f->fid[i]];
                const struct ring_state *rs = &s->rings[f->fid[i]];
                double u = f->vb[i], pulse = 0;
                for (int k = 0; k < d->pulses; ++k) {
                    double cc = fmod((double)k / d->pulses + rs->light * d->pspeed, 1.0);
                    if (cc < 0) cc += 1;
                    double dd = fabs(u - cc);
                    if (dd > 0.5) dd = 1 - dd;
                    pulse += rs->light_gain * exp(-dd * dd * 2500);
                }
                for (int k = 0; k < rs->npulses; ++k) {
                    const struct ring_pulse *p = &rs->pulses[k];
                    double cc = fmod(p->u + p->speed * p->age, 1.0);
                    if (cc < 0) cc += 1;
                    double dd = fabs(u - cc);
                    if (dd > 0.5) dd = 1 - dd;
                    double fade;
                    if (p->speed == 0) fade = fmin(1, (p->life - p->age) / 0.3);
                    else { fade = 1 - p->age / p->life; fade *= fade; }
                    pulse += p->intensity * fade * exp(-dd * dd * 900);
                }
                if (rs->glimmer > 0 && hash2(i, spark_tick * 7 + 977 * f->fid[i]) < 0.07 * rs->glimmer) {
                    f->out_g[i] = hash2(spark_tick, i) < 0.5 ? G_STAR : G_PLUS;
                    f->out_t[i] = 11;
                    f->emis[i] += 0.35f;
                    continue;
                }
                pulse *= 1 - 0.65 * lock;
                lum = f->va[i] + pulse * (0.55 + s->audio_bass * 0.5) + flash * 0.08;
                e = pulse * 0.65 + f->va[i] * 0.07;
                tb2 = -0.6;
                if (pulse < 0.5 && lum > 0.84) lum = 0.84;
            } else if (m == M_SHARD) {
                f->hue[i] = gold * 0.8f;
                lum = f->va[i] * 0.85 + 0.12 + flash * 0.1 + s->shard_glow * 0.45;
                e = 0.06 + lum * 0.14 + s->shard_glow * 0.6;
            } else {
                double v = f->va[i];
                bool bright = f->vb[i] > 0.5;
                f->out_g[i] = bright ? (v > 0.75 ? G_STAR : v > 0.46 ? G_PLUS : G_MID) : (v > 0.22 ? G_MID : G_DOT);
                int t = (int)jsround(v * 11) + (bright ? 2 : 0);
                f->out_t[i] = (uint8_t)(t < 1 ? 1 : t > 10 ? 10 : t);
                f->emis[i] += (float)(v * 0.2);
                continue;
            }
            int q = (int)jsround(lum * 12 + bay * 0.9);
            f->out_g[i] = (uint8_t)(q < 1 ? 1 : q > 12 ? 12 : q);
            int t = (int)jsround(lum * 11 + tb2);
            f->out_t[i] = (uint8_t)(t < 0 ? 0 : t > 11 ? 11 : t);
            f->emis[i] += (float)e;
        }
    }

    for (int i = 0; i < f->n; ++i) f->emis_g[i] = f->emis[i] * f->hue[i];

    /* supernova: a shockwave ring racing out from the core, and a bloom; a
     * hypernova's are golden */
    if (s->shock_age >= 0) {
        double age = s->shock_age, pw = s->shock_power;
        double span = fmax(cols * cw, rows * ch);
        double R = span * 0.95 * (1 - exp(-age * 2.0));
        double thick = span * (0.012 + 0.035 * age);
        double amp = pw * exp(-age * 1.5);
        double bloom = pw * 1.1 * exp(-age * 1.3), sigma = span * (0.06 + 0.22 * age);
        double cxp = c->heart_x * cw, cyp = c->heart_y * ch;
        for (int cy = 0; cy < rows; ++cy) {
            double dy = (cy + 0.5) * ch - cyp;
            for (int cx = 0; cx < cols; ++cx) {
                int i = cy * cols + cx;
                double dx = (cx + 0.5) * cw - cxp, d = sqrt(dx * dx + dy * dy);
                double q = (d - R) / thick, ring = amp * exp(-q * q);
                double bl = bloom * exp(-d * d / (2 * sigma * sigma));
                f->emis[i] += (float)(ring * 1.4 + bl);
                float hue = 0;
                if (s->shock_gold) {
                    f->emis_g[i] += (float)(ring * 1.4 + bl * 0.8);
                    hue = 1;
                }
                if (ring < 0.06) continue;
                /* jagged: hash breaks the ring into sparks */
                if (hash2(i, (int)(age * 30)) > 0.35 + 0.6 * ring) continue;
                int g = ring > 0.7 ? G_HASH : ring > 0.45 ? G_STAR : ring > 0.2 ? G_PLUS : G_MID;
                int t = 5 + (int)jsround(ring * 6);
                if (!f->out_g[i] || f->out_t[i] < t) {
                    f->out_g[i] = (uint8_t)g; f->out_t[i] = (uint8_t)(t > 11 ? 11 : t);
                    f->hue[i] = hue;
                }
            }
        }
    }

    /* glow: separable box blur, two passes, plus the core halo */
    box_h(f, f->emis, f->tmp, f->blur_x); box_v(f, f->tmp, f->glow, f->blur_y);
    box_h(f, f->glow, f->tmp, f->blur_x); box_v(f, f->tmp, f->glow, f->blur_y);
    bool any_gold = gold > 0.002f || s->shock_gold;
    if (any_gold) {
        box_h(f, f->emis_g, f->tmp, f->blur_x); box_v(f, f->tmp, f->glow_g, f->blur_y);
        box_h(f, f->glow_g, f->tmp, f->blur_x); box_v(f, f->tmp, f->glow_g, f->blur_y);
    } else {
        memset(f->glow_g, 0, (size_t)f->n * sizeof(float));
    }
    double hs = 1.15 * f->focal / s->cam_d, h_inv = 1 / (2 * hs * hs);
    double hA = (0.2 + c->heart_amp * 0.55) * (1 - 0.40 * lock), fl = flash * 0.05;
    int halo_tick = (int)floor(time * 11);
    /* exp(-(dx^2 + dy^2) k) == exp(-dx^2 k) * exp(-dy^2 k) */
    double *ex = f->falloff, *ey = f->falloff + cols;
    for (int cx = 0; cx < cols; ++cx) { double d = (cx + 0.5 - c->heart_x) * cw; ex[cx] = hA * exp(-d * d * h_inv); }
    for (int cy = 0; cy < rows; ++cy) { double d = (cy + 0.5 - c->heart_y) * ch; ey[cy] = exp(-d * d * h_inv); }
    for (int cy = 0; cy < rows; ++cy) {
        int row = cy * cols;
        for (int cx = 0; cx < cols; ++cx) {
            int i = row + cx;
            double hh = ex[cx] * ey[cy];
            double g = f->glow[i] + hh + fl;
            f->glow[i] = (float)g;
            if (any_gold) f->glow_g[i] += (float)(hh * gold);
            if (f->out_g[i] == 0 && g > 0.2) {
                double h = hash2(i, halo_tick), p = (g - 0.2) * 1.5;
                if (h < p) {
                    f->out_g[i] = g > 0.75 ? G_COLON : (h < p * 0.45 ? G_MID : G_DOT);
                    int t = 1 + (int)jsround(g * 5);
                    f->out_t[i] = (uint8_t)(t > 7 ? 7 : t);
                    if (any_gold) f->hue[i] = fminf(1, f->glow_g[i] / (float)g);
                }
            }
        }
    }
}

void scene_render(struct sim *s, struct frame *f)
{
    static struct ctx context;
    struct ctx *c = &context;
    c->s = s; c->f = f;
    s->ref = (struct projection){f->cols, f->rows, f->cw, f->ch, f->focal};
    int n = f->n, cols = f->cols, rows = f->rows;
    for (int i = 0; i < n; ++i) f->zb[i] = 1e9f;
    memset(f->mat, 0, n);
    memset(f->line_i, 0, n * sizeof(float));
    memset(f->emis, 0, n * sizeof(float));
    memset(f->hue, 0, n * sizeof(float));
    const double lock = s->lock_mix, quiet = 1 - lock;
    const double *O = s->view, time = s->phase, flash = s->flash * quiet, charge = s->charge, bob = s->bob * quiet;
    const double D = s->cam_d;
    c->D = D;
    /* Shift the projection center, not the camera orientation. At the
     * corner the scaling is relative to the short edge of each output. */
    double focal = f->focal * quiet + D * fmin(f->width, f->height) * 0.45 * lock;
    c->cx = cols * (0.5 + 0.35 * lock);
    c->cy = rows * (0.5 + 0.27 * lock);
    c->fx = focal / f->cw;
    c->fy = focal / f->ch;
    c->zoom = focal / f->focal;
    f->tick++;
    c->core_x = 0; c->core_y = bob; c->core_z = D;
    c->core_i = 0.72 + 0.18 * sin(time * 2.2) + charge * 0.3 + flash * 0.3 + s->audio_bass * 0.5 * quiet;
    c->heart_x = c->cx;
    c->heart_y = c->cy - (bob / D) * c->fy;
    double hs = 0.42 * focal / D;
    c->heart_inv = 1 / (2 * hs * hs);
    c->heart_amp = (0.34 + 0.1 * sin(time * (2.2 + charge * 3)) + charge * 0.2 + flash * 0.1 + s->audio_bass * 0.32 * quiet) * (1 - 0.38 * lock);

    /* bolt lights */
    c->nlights = 0;
    for (int k = 0; k < s->nbolts; ++k) {
        const struct bolt *b = &s->bolts[k];
        if (b->light == 0 || c->nlights >= 3 || !b->nlines) continue;
        const struct line *ln = &b->lines[0];
        int idx = (ln->n * 3 / 9) * 3;
        double x = ln->p[idx], y = ln->p[idx+1], z = ln->p[idx+2];
        float *L = &c->lights[c->nlights * 4];
        L[0] = (float)(O[0]*x + O[1]*y + O[2]*z);
        L[1] = (float)(O[3]*x + O[4]*y + O[5]*z + bob);
        L[2] = (float)(O[6]*x + O[7]*y + O[8]*z + D);
        L[3] = (float)(b->light * bolt_env(b) * quiet);
        c->nlights++;
    }

    double MV[9];
    /* crystal */
    mul3(O, s->crystal_m, MV);
    if (lock > 0) {
        double tilt[9];
        rot_axis(0, 0, 1, -0.39 * lock, tilt);
        mul3(tilt, MV, MV);
    }
    transform_verts(c, crystal.pos, crystal.nv, MV, s->gem_scale, 0, bob, D);
    for (int k = 0; k < crystal.nv; ++k) { c->CVZ[k] = c->VZ[k]; c->CSX[k] = c->SX[k]; c->CSY[k] = c->SY[k]; }
    for (int fc = 0; fc < crystal.nf; ++fc) {
        int a = crystal.tri[fc*3], b = crystal.tri[fc*3+1], d = crystal.tri[fc*3+2];
        const float *n0 = &crystal.fn[fc*3];
        double nx = MV[0]*n0[0] + MV[1]*n0[1] + MV[2]*n0[2];
        double ny = MV[3]*n0[0] + MV[4]*n0[1] + MV[5]*n0[2];
        double nz = MV[6]*n0[0] + MV[7]*n0[1] + MV[8]*n0[2];
        double px = ((double)c->VX[a] + c->VX[b] + c->VX[d]) / 3;
        double py = ((double)c->VY[a] + c->VY[b] + c->VY[d]) / 3;
        double pz = ((double)c->VZ[a] + c->VZ[b] + c->VZ[d]) / 3;
        bool vis = nx*px + ny*py + nz*pz < 0;
        c->face_vis[fc] = vis;
        if (!vis || c->VZ[a] < NEAR || c->VZ[b] < NEAR || c->VZ[d] < NEAR) continue;
        double L = shade(c, nx, ny, nz, px, py, pz, 0, 0.75);
        const float *P = crystal.pos;
        raster_tri(c, c->SX[a], c->SY[a], c->VZ[a], c->SX[b], c->SY[b], c->VZ[b], c->SX[d], c->SY[d], c->VZ[d],
                   L, L, L, P[a*3+1], P[b*3+1], P[d*3+1], M_CRYSTAL, (uint16_t)fc, 0);
    }

    /* rings */
    for (int r = 0; r < NRINGS; ++r) {
        const struct ring_mesh *rm = &rings[r];
        mul3(O, s->ring_m[r], MV);
        double scale = s->rings[r].scale;
        if (lock > 0) {
            double flat[9], spin[9], side = s->lock_ring_side[r];
            double nx = MV[1] * side, ny = MV[4] * side, nz = MV[7] * side;
            double slope = hypot(nx, ny);
            /* Rotate the whole ring, not the projected ellipse's axes. Its
             * model-space Y normal ends up on view-space Z. */
            if (slope > 1e-8) {
                rot_axis(ny, -nx, 0, atan2(slope, nz) * lock, flat);
                mul3(flat, MV, MV);
            }
            rot_axis(0, 0, 1, s->lock_ring_spin[r] * lock, spin);
            mul3(spin, MV, MV);
            static const double lock_scale[NRINGS] = {0.67, 0.91, 1.08};
            scale = scale * quiet + lock_scale[r] * lock;
        }
        const float *pos = lock == 1 ? rm->slim : rm->pos;
        float morph[RING_VERTS * 3];
        if (lock > 0 && lock < 1) {
            for (int i = 0; i < 3 * rm->nvert; ++i)
                morph[i] = (float)(rm->pos[i] * quiet + rm->slim[i] * lock);
            pos = morph;
        }
        transform_verts(c, pos, rm->nvert, MV, scale, 0, bob, D);
        const float *N = rm->nrm;
        for (int k = 0; k < rm->nvert; ++k) {
            double n0 = N[k*3], n1 = N[k*3+1], n2 = N[k*3+2];
            c->LV[k] = (float)shade(c, MV[0]*n0 + MV[1]*n1 + MV[2]*n2, MV[3]*n0 + MV[4]*n1 + MV[5]*n2,
                                    MV[6]*n0 + MV[7]*n1 + MV[8]*n2, c->VX[k], c->VY[k], c->VZ[k], 1, 0.38);
        }
        for (int t = 0; t < rm->ntri; t += 3) {
            int a = rm->tri[t], b = rm->tri[t+1], d = rm->tri[t+2];
            if (c->VZ[a] < NEAR || c->VZ[b] < NEAR || c->VZ[d] < NEAR) continue;
            double e1x = c->VX[b]-c->VX[a], e1y = c->VY[b]-c->VY[a], e1z = c->VZ[b]-c->VZ[a];
            double e2x = c->VX[d]-c->VX[a], e2y = c->VY[d]-c->VY[a], e2z = c->VZ[d]-c->VZ[a];
            double nx = e1y*e2z - e1z*e2y, ny = e1z*e2x - e1x*e2z, nz = e1x*e2y - e1y*e2x;
            if (nx*c->VX[a] + ny*c->VY[a] + nz*c->VZ[a] >= 0) continue;
            raster_tri(c, c->SX[a], c->SY[a], c->VZ[a], c->SX[b], c->SY[b], c->VZ[b], c->SX[d], c->SY[d], c->VZ[d],
                       c->LV[a], c->LV[b], c->LV[d], rm->uu[a], rm->uu[b], rm->uu[d], M_RING, (uint16_t)r, 0.36);
        }
    }

    /* Shards follow the gem into the corner without fading out. */
    bool desktop = s->desktop.enabled && !s->music;
    size_t base = desktop ? BASE_DESKTOP_SHARDS : 7;
    size_t live = base + (desktop ? s->desktop.count : 0);
    size_t count = live + (desktop ? s->desktop.ndepartures : 0);
    for (size_t si = 0; si < count; ++si) {
        const struct shard_state *sh;
        double phase, sp[3], growth = 1;
        if (si < base) {
            sh = &s->shards[si];
            phase = desktop ? si * TAU / BASE_DESKTOP_SHARDS : sh->phase;
            orbit_pos(s, sh, phase, sp);
        } else if (si < live) {
            const struct window_shard *w = &s->desktop.windows[si - base];
            if (w->pending) continue;
            sh = &w->shard;
            phase = sh->phase;
            growth = window_shard_pos(s, w, sp);
        } else {
            const struct departure *out = &s->desktop.departures[si - live];
            sh = &out->shard;
            phase = sh->phase;
            growth = out->scale;
            memcpy(sp, out->impact, sizeof(sp));
        }
        double px0 = sp[0], py0 = sp[1], pz0 = sp[2];
        double spin[9];
        rot_axis(sh->ax[0], sh->ax[1], sh->ax[2], s->shard_spin * sh->spin + phase, spin);
        mul3(O, spin, MV);
        double tx = O[0]*px0 + O[1]*py0 + O[2]*pz0;
        double ty = O[3]*px0 + O[4]*py0 + O[5]*pz0 + bob;
        double tz = O[6]*px0 + O[7]*py0 + O[8]*pz0 + D;
        transform_verts(c, shard.pos, 6, MV, growth * sh->size * (1 + 0.35 * s->shard_glow), tx, ty, tz);
        for (int fc = 0; fc < 8; ++fc) {
            int a = shard.tri[fc*3], b = shard.tri[fc*3+1], d = shard.tri[fc*3+2];
            if (c->VZ[a] < NEAR || c->VZ[b] < NEAR || c->VZ[d] < NEAR) continue;
            const float *n0 = &shard.fn[fc*3];
            double nx = MV[0]*n0[0] + MV[1]*n0[1] + MV[2]*n0[2];
            double ny = MV[3]*n0[0] + MV[4]*n0[1] + MV[5]*n0[2];
            double nz = MV[6]*n0[0] + MV[7]*n0[1] + MV[8]*n0[2];
            double px = ((double)c->VX[a] + c->VX[b] + c->VX[d]) / 3;
            double py = ((double)c->VY[a] + c->VY[b] + c->VY[d]) / 3;
            double pz = ((double)c->VZ[a] + c->VZ[b] + c->VZ[d]) / 3;
            if (nx*px + ny*py + nz*pz >= 0) continue;
            double L = shade(c, nx, ny, nz, px, py, pz, 1, 0.6);
            raster_tri(c, c->SX[a], c->SY[a], c->VZ[a], c->SX[b], c->SY[b], c->VZ[b], c->SX[d], c->SY[d], c->VZ[d],
                       L, L, L, 0, 0, 0, M_SHARD, (uint16_t)fc, 0.3);
        }
    }

    /* crystal edges as line art */
    for (int k = 0; k < crystal.ne; ++k) {
        const int *E = crystal.edges[k];
        int a = E[0], b = E[1];
        int v1 = c->face_vis[E[2]], v2 = E[3] >= 0 ? c->face_vis[E[3]] : 0;
        if (!v1 && !v2) continue;
        double I = v1 != v2 ? 0.92 : 0.64;
        I *= 0.86 + 0.14 * sin(time * 2.6 + a * 1.3 + b * 0.7);
        I = fmin(1, I + flash * 0.12);
        draw_line(c, c->CSX[a], c->CSY[a], c->CVZ[a], c->CSX[b], c->CSY[b], c->CVZ[b], I, K_EDGE, 0.09, false);
    }

    /* stars */
    double Fx = f->focal / f->cw, Fy = f->focal / f->ch, hx = cols * 0.5, hy = rows * 0.5;
    for (int k = 0; k < 260; ++k) {
        const float *st = &s->stars[k * 4];
        double vz = O[6]*st[0] + O[7]*st[1] + O[8]*st[2] + D;
        if (vz < 2) continue;
        double vx = O[0]*st[0] + O[1]*st[1] + O[2]*st[2], vy = O[3]*st[0] + O[4]*st[1] + O[5]*st[2] + bob;
        int cx = (int)floor(hx + vx / vz * Fx), cy = (int)floor(hy - vy / vz * Fy);
        if (cx < 0 || cy < 0 || cx >= cols || cy >= rows) continue;
        int i = cy * cols + cx;
        if (f->mat[i]) continue;
        double tw = 0.5 + 0.5 * sin(time * 1.3 + st[3] * 3);
        f->mat[i] = M_POINT; f->va[i] = (float)(0.06 + tw * 0.14 + flash * 0.08); f->vb[i] = 0;
    }

    /* Inclined orbits stay legible through camera yaw. Only motes with
     * clearance beyond the rings pick up the melody glow. */
    float PJ[5], PJ2[5];
    const double glow_on = s->pitch_orbits ? s->mel_on * (0.55 + 0.45 * s->m.intensity) : 0;
    const double glow_y = 5.2 * (s->mel_h - 0.5), glow_gain = 0.75 + 0.6 * s->mel_flash;
    double rest_rim = 0, rim = 0;
    for (int r = 0; r < NRINGS; ++r) {
        double edge = ring_defs[r].R + ring_defs[r].r;
        rest_rim = fmax(rest_rim, edge);
        rim = fmax(rim, edge * fmax(1, s->rings[r].scale));
    }
    size_t nmotes = sizeof(s->motes) / sizeof(s->motes[0]);
    size_t nfragments = desktop ? s->desktop.nfragments : 0;
    for (size_t k = 0; k < nmotes + nfragments; ++k) {
        const struct fragment *piece = k < nmotes ? NULL : &s->desktop.fragments[k - nmotes];
        const struct mote *m = piece ? &piece->orbit : &s->motes[k];
        double radius = m->rho + 0.65, flare = 0;
        double outer = clampd((radius - rest_rim - 0.4) / 0.35, 0, 1);
        if (s->pitch_orbits) {
            /* Widen the vocal orbits without moving the inner motes or
             * letting a kick or a change of pitch move their paths. */
            radius += 0.65 * outer;
            double ph = m->phi + time * m->w * 4.5;
            double roll = 0.34 * m->y, cr = cos(roll), sr = sin(roll);
            double x = radius * cos(ph), u = radius * sin(ph);
            double incline = 0.42 + 0.24 * cos(m->tw);
            double y = u * cos(incline);
            double z = D + u * sin(incline) * (m->tw < TAU / 2 ? 1 : -1);
            if (z < NEAR) continue;
            PJ[0] = (float)(hx + Fx * (cr * x - sr * y) / z);
            PJ[1] = (float)(hy - Fy * (sr * x + cr * y + bob) / z);
            PJ[2] = (float)z;
        } else {
            double ph = m->phi + time * m->w;
            double y = m->y + sin(time * 0.5 + m->tw) * 0.12;
            double pos[3] = {cos(ph) * m->rho, y, sin(ph) * m->rho};
            if (piece && s->time - piece->born < FRAGMENT_FLIGHT) {
                double age = s->time - piece->born;
                double outward = -expm1(-age * 3.5) / 3.5;
                double catch_orbit = smooth01((age - 0.10) / (FRAGMENT_FLIGHT - 0.10));
                for (int j = 0; j < 3; ++j) {
                    double scatter = piece->impact[j] + piece->velocity[j] * outward;
                    pos[j] = scatter + catch_orbit * (pos[j] - scatter);
                }
                flare = 0.95 * exp(-age * 5.2) * (1 - catch_orbit) * quiet;
            }
            project_frame(c, pos[0], pos[1], pos[2], PJ);
            if (PJ[2] < NEAR) continue;
        }
        int cx = (int)floor(PJ[0]), cy = (int)floor(PJ[1]);
        if (cx < 0 || cy < 0 || cx >= cols || cy >= rows) continue;
        int i = cy * cols + cx;
        if (f->mat[i] && f->mat[i] != M_POINT) continue;
        double tw = 0.5 + 0.5 * sin(time * m->ts + m->tw);
        double depth = clampd((D + 2.6 - PJ[2]) / 5.2, 0, 1);
        double va = 0.12 + depth * 0.36 * (0.35 + 0.65 * tw) + flash * 0.1;
        double vocal = glow_on * fmin(outer, clampd((radius - rim - 0.4) / 0.35, 0, 1));
        if (vocal > 0.01) {
            double altitude = (hy - PJ[1]) * D / Fy;
            double q = (altitude - glow_y) / 0.85, g = vocal * glow_gain * exp(-q * q);
            va = fmin(1, va * (1 - 0.5 * vocal) + g * (0.6 + 0.3 * depth));
            if (g > 0.06) {
                f->emis[i] += (float)(g * 2.4);
                if (g > 0.2) {
                    double hi = g * 0.5;
                    plot_halo(c, cx - 1, cy, hi, PJ[2]); plot_halo(c, cx + 1, cy, hi, PJ[2]);
                    plot_halo(c, cx, cy - 1, hi * 0.8, PJ[2]); plot_halo(c, cx, cy + 1, hi * 0.8, PJ[2]);
                }
            }
        }
        if (piece && f->mat[i] == M_POINT) va = fmax(va, f->va[i]);
        f->mat[i] = M_POINT;
        f->va[i] = (float)fmin(1, va + flare);
        f->vb[i] = 1;
        if (flare > 0) f->emis[i] += (float)(flare * 0.9);
    }

    /* dust: points when slow, streaks along their motion when fast */
    if (s->music && quiet > 0.05) {
        for (int k = 0; k < NDUST; ++k) {
            const struct dust *d = &s->dust[k];
            double r = sqrt(d->p[0]*d->p[0] + d->p[1]*d->p[1] + d->p[2]*d->p[2]);
            double v = sqrt(d->v[0]*d->v[0] + d->v[1]*d->v[1] + d->v[2]*d->v[2]);
            double I = d->alpha * fmin(1, 0.16 + 0.07 * v + s->pull * 0.6 / (r + 0.6));
            /* fade out inside the rings so the gem stays the focus */
            double near = clampd((r - 0.6) / 1.4, 0, 1);
            I *= near * near * (3 - 2 * near);
            if (I < 0.04) continue;
            project_frame(c, d->p[0], d->p[1], d->p[2], PJ);
            if (PJ[2] < NEAR) continue;
            /* streak length: proportional to speed, at most 0.5 units */
            double trail = fmin(0.045 + 0.008 * v, 0.5 / (v + 1e-6));
            project_frame(c, d->p[0] - d->v[0] * trail, d->p[1] - d->v[1] * trail, d->p[2] - d->v[2] * trail, PJ2);
            double len = hypot(PJ[0] - PJ2[0], PJ[1] - PJ2[1]);
            if (len > 0.9) {
                draw_line(c, PJ2[0], PJ2[1], PJ2[2], PJ[0], PJ[1], PJ[2], I, K_DUST, 0.05, false);
                continue;
            }
            int cx = (int)floor(PJ[0]), cy = (int)floor(PJ[1]);
            if (cx < 0 || cy < 0 || cx >= cols || cy >= rows) continue;
            int i = cy * cols + cx;
            if (PJ[2] > f->zb[i] + 0.05 || I <= f->line_i[i]) continue;
            f->line_i[i] = (float)I;
            f->line_g[i] = I > 0.6 ? G_STAR : I > 0.3 ? G_MID : G_DOT;
            f->line_k[i] = K_DUST;
            f->emis[i] += (float)(I * 0.2);
        }
    }

    /* lightning */
    for (int k = 0; k < s->nbolts; ++k) {
        const struct bolt *b = &s->bolts[k];
        double env = bolt_env(b) * quiet;
        if (env < 0.02) continue;
        int kind = b->gold ? K_GOLD : K_BOLT;
        double travel = b->type == B_DISCHARGE ? fmin(1, b->age / SHATTER_TIME) : 1;
        for (int l = 0; l < b->nlines; ++l) {
            const struct line *ln = &b->lines[l];
            double I = fmin(1, ln->intensity * env), tip = (ln->n - 1) * travel;
            if (I < 0.03) continue;
            project_frame(c, ln->p[0], ln->p[1], ln->p[2], PJ);
            for (int q = 1; q < ln->n && q - 1 < tip; ++q) {
                project_frame(c, ln->p[q*3], ln->p[q*3+1], ln->p[q*3+2], PJ2);
                if (q > tip) {
                    double t = tip - (q - 1);
                    for (int j = 0; j < 3; ++j) PJ2[j] = (float)(PJ[j] + t * (PJ2[j] - PJ[j]));
                }
                draw_line(c, PJ[0], PJ[1], PJ[2], PJ2[0], PJ2[1], PJ2[2], I, kind, 0.05, ln->thick);
                memcpy(PJ, PJ2, 3 * sizeof(float));
            }
        }
        if (b->has_end && travel >= 1) {
            project_frame(c, b->end[0], b->end[1], b->end[2], PJ);
            int cx = (int)floor(PJ[0]), cy = (int)floor(PJ[1]);
            if (PJ[2] > NEAR && cx >= 0 && cy >= 0 && cx < cols && cy < rows) {
                int i = cy * cols + cx;
                double I = fmin(1, env * 1.1);
                if (PJ[2] < f->zb[i] + 0.2) {
                    f->line_i[i] = fmaxf(f->line_i[i], (float)I);
                    f->line_g[i] = hash2((int32_t)f->tick, i) < 0.5 ? G_STAR : G_X;
                    f->line_k[i] = b->gold ? K_GOLD : K_BOLT;
                    f->emis[i] += (float)(I * 2.2);
                    plot_halo(c, cx - 1, cy, I * 0.45, PJ[2] - 0.1); plot_halo(c, cx + 1, cy, I * 0.45, PJ[2] - 0.1);
                    plot_halo(c, cx, cy - 1, I * 0.4, PJ[2] - 0.1); plot_halo(c, cx, cy + 1, I * 0.4, PJ[2] - 0.1);
                }
            }
        }
    }

    compose(c);
}

void scene_shake(struct sim *s, const struct frame *f, int *sx, int *sy, int8_t *rows)
{
    *sx = *sy = 0;
    if (s->shake > 0.02f) {
        *sx = (int)jsround((RAND() - 0.5) * s->shake * f->cw * 1.3);
        *sy = (int)jsround((RAND() - 0.5) * s->shake * f->ch * 0.5);
    }
    memset(rows, 0, f->rows);
    if (s->shake > 0.35f) {
        int n = 2 + (int)(RAND() * 4);
        for (int k = 0; k < n; ++k) {
            int r = (int)(RAND() * f->rows);
            rows[r] = RAND() < 0.5 ? -1 : 1;
        }
    }
}
