#ifndef GRAPHICS_H
#define GRAPHICS_H

#include <stdbool.h>
#include <stddef.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>

#include "scene.h"

/* GPU resources and the character grid for one output. */
struct target {
    GLuint glow, atlas;
    int glow_cols, glow_rows, atlas_cw, atlas_ch;
    struct frame frame;
};

struct graphics {
    EGLDisplay display;
    EGLConfig config;
    EGLContext context;
    GLuint background, glyphs, vao, instances;
    GLint bg_size, bg_rect, bg_grid, bg_field, bg_vacuum, bg_glow_on;
    GLint gl_size, gl_cell, gl_tints, gl_golds;
    void *ft, *regular, *bold; /* FreeType library and faces */
    float *batch;
    uint8_t *glow_rgba;
    int8_t *glitch;
    size_t capacity;
};

bool graphics_egl(struct graphics *g, EGLenum platform, void *native, EGLint surfaces);
bool graphics_setup(struct graphics *g);
/* Lays out and renders the scene's current state into the bound surface. */
bool graphics_frame(struct graphics *g, struct sim *s, struct target *t, int width, int height);
/* Requires the graphics context to be current. */
void graphics_release(struct target *t);
void graphics_close(struct graphics *g);
bool graphics_preview(const char *path, int width, int height, double seconds, const struct settings *cfg);

#endif
