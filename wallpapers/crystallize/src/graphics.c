#include "graphics.h"

#include <EGL/eglext.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H
#include <math.h>
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const unsigned char font_regular[], font_bold[];
extern const size_t font_regular_size, font_bold_size;

static const unsigned long glyph_codes[NGLYPHS] = {
    ' ', '.', ',', ':', ';', '-', '=', '+', '*', 'x', '%', '#', '@', '|', '/', '\\', '_', '\'', 0xb7,
};

#define VIGNETTE \
    "uniform vec2 size;\n" \
    "float vignette(vec2 p) {\n" \
    "  float t = length((p - 0.5 * size) / (size * vec2(1.25, 0.95)));\n" \
    "  return 1.0 - 0.62 * clamp((t - 0.48) / 0.52, 0.0, 1.0);\n" \
    "}\n"

static const char fullscreen_vs[] =
    "#version 300 es\n"
    "void main() {\n"
    "  vec2 c = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  gl_Position = vec4(2.0 * c - 1.0, 0.0, 1.0);\n"
    "}\n";

/* Canvas fillRect(radial gradient), then drawImage(glowSmall -> glowMid (3x)
 * -> screen) with bilinear smoothing and additive "lighter" compositing, then
 * the page's CSS vignette. */
static const char background_fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    VIGNETTE
    "uniform sampler2D glow;\n"
    "uniform vec4 rect;\n"
    "uniform vec2 grid;\n"
    "uniform vec3 field, vacuum;\n"
    "uniform float glow_on;\n"
    "out vec4 color;\n"
    "vec3 mid(vec2 m) {\n"
    "  m = clamp(m, vec2(0.0), grid * 3.0 - 1.0);\n"
    "  return texture(glow, (m + 0.5) / 3.0 / grid).rgb;\n"
    "}\n"
    "void main() {\n"
    "  vec2 p = vec2(gl_FragCoord.x, size.y - gl_FragCoord.y);\n"
    "  float r = length(p - 0.5 * size) / (max(size.x, size.y) * 0.62);\n"
    "  vec3 c = mix(field, vacuum, clamp(r, 0.0, 1.0));\n"
    "  vec2 q = (p - rect.xy) / rect.zw;\n"
    "  if (glow_on > 0.5 && q.x >= 0.0 && q.y >= 0.0 && q.x < 1.0 && q.y < 1.0) {\n"
    "    vec2 m = q * grid * 3.0 - 0.5, m0 = floor(m), t = m - m0;\n"
    "    vec3 a = mix(mid(m0), mid(m0 + vec2(1.0, 0.0)), t.x);\n"
    "    vec3 b = mix(mid(m0 + vec2(0.0, 1.0)), mid(m0 + vec2(1.0, 1.0)), t.x);\n"
    "    c += mix(a, b, t.y);\n"
    "  }\n"
    "  color = vec4(min(c, vec3(1.0)) * vignette(p), 1.0);\n"
    "}\n";

static const char glyph_vs[] =
    "#version 300 es\n"
    "layout(location = 0) in vec4 cell;\n"
    "uniform vec2 size, cellsz;\n"
    "out vec2 local;\n"
    "flat out int glyph, tint;\n"
    "void main() {\n"
    "  vec2 corner = vec2(gl_VertexID & 1, gl_VertexID >> 1);\n"
    "  vec2 p = cell.xy + corner * cellsz;\n"
    "  local = corner * cellsz;\n"
    "  glyph = int(cell.z);\n"
    "  tint = int(cell.w);\n"
    "  gl_Position = vec4(p.x / size.x * 2.0 - 1.0, 1.0 - p.y / size.y * 2.0, 0.0, 1.0);\n"
    "}\n";

/* Atlas channels: R regular, G bold, B blurred bold (canvas shadowBlur).
 * Tints 8+ are bold; 9+ also carry a shadow tinted four steps darker. The
 * tint's high bits mix toward the gold ramp (0..15). */
static const char glyph_fs[] =
    "#version 300 es\n"
    "precision highp float;\n"
    "precision highp int;\n"
    VIGNETTE
    "uniform sampler2D atlas;\n"
    "uniform vec2 cellsz;\n"
    "uniform vec3 tints[12], golds[12];\n"
    "in vec2 local;\n"
    "flat in int glyph, tint;\n"
    "out vec4 color;\n"
    "void main() {\n"
    "  ivec2 c = clamp(ivec2(floor(local)), ivec2(0), ivec2(cellsz) - 1);\n"
    "  vec3 a = texelFetch(atlas, ivec2(c.x + glyph * int(cellsz.x), c.y), 0).rgb;\n"
    "  int t = tint & 15;\n"
    "  float w = float(tint >> 4) / 15.0;\n"
    "  float cov = t >= 8 ? a.g : a.r;\n"
    "  vec3 v = mix(tints[t], golds[t], w) * cov;\n"
    "  if (t >= 9) v += mix(tints[t - 4], golds[t - 4], w) * a.b * (1.0 - cov);\n"
    "  color = vec4(v * vignette(vec2(gl_FragCoord.x, size.y - gl_FragCoord.y)), 0.0);\n"
    "}\n";

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (ok) return shader;
    char log[1024] = {0};
    glGetShaderInfoLog(shader, sizeof(log), NULL, log);
    fprintf(stderr, "shader compile failed: %s\n", log);
    glDeleteShader(shader);
    return 0;
}

static GLuint program(const char *vertex, const char *fragment)
{
    GLuint v = compile(GL_VERTEX_SHADER, vertex), f = compile(GL_FRAGMENT_SHADER, fragment);
    GLuint p = 0;
    if (v && f) {
        p = glCreateProgram();
        glAttachShader(p, v);
        glAttachShader(p, f);
        glLinkProgram(p);
        GLint ok = GL_FALSE;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) {
            char log[1024] = {0};
            glGetProgramInfoLog(p, sizeof(log), NULL, log);
            fprintf(stderr, "shader link failed: %s\n", log);
            glDeleteProgram(p);
            p = 0;
        }
    }
    glDeleteShader(v);
    glDeleteShader(f);
    return p;
}

static void texture(GLuint *id, GLint filter)
{
    glGenTextures(1, id);
    glBindTexture(GL_TEXTURE_2D, *id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
}

/* Draw one glyph like canvas fillText(textAlign center, textBaseline middle)
 * into a coverage tile. */
static bool rasterize(FT_Face face, unsigned long code, int fs, double cx, double cy,
                      float *tile, int tw, int th)
{
    if (FT_Set_Pixel_Sizes(face, 0, (FT_UInt)fs) ||
        FT_Load_Char(face, code, FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) ||
        face->glyph->format != FT_GLYPH_FORMAT_OUTLINE) return false;
    double advance = face->glyph->linearHoriAdvance / 65536.0;
    /* Blink: "middle" is the middle of the normalized OS/2 typo em box. */
    double asc = face->ascender, desc = -face->descender;
    TT_OS2 *os2 = FT_Get_Sfnt_Table(face, FT_SFNT_OS2);
    if (os2 && os2->sTypoAscender - os2->sTypoDescender > 0) {
        asc = os2->sTypoAscender;
        desc = -os2->sTypoDescender;
    }
    double em_asc = fs * asc / (asc + desc), em_desc = fs - em_asc;
    double x = cx - advance / 2, baseline = floor(cy + (em_asc - em_desc) / 2 + 0.5);
    double ix = floor(x);
    FT_Outline_Translate(&face->glyph->outline, (FT_Pos)lround((x - ix) * 64), 0);
    if (FT_Render_Glyph(face->glyph, FT_RENDER_MODE_NORMAL)) return false;
    const FT_Bitmap *b = &face->glyph->bitmap;
    int left = (int)ix + face->glyph->bitmap_left, top = (int)baseline - face->glyph->bitmap_top;
    for (int y = 0; y < (int)b->rows; ++y) {
        if (top + y < 0 || top + y >= th) continue;
        const uint8_t *row = b->buffer + y * b->pitch;
        for (int px = 0; px < (int)b->width; ++px)
            if (left + px >= 0 && left + px < tw)
                tile[(top + y) * tw + left + px] = row[px] / 255.0f;
    }
    return true;
}

static void gaussian(float *v, float *tmp, int w, int h, double sigma)
{
    int r = (int)ceil(sigma * 3);
    double k[64], sum = 0;
    if (r > 31) r = 31;
    for (int i = -r; i <= r; ++i) sum += k[i + r] = exp(-i * i / (2 * sigma * sigma));
    for (int i = 0; i <= 2 * r; ++i) k[i] /= sum;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double a = 0;
            for (int i = -r; i <= r; ++i) if (x + i >= 0 && x + i < w) a += k[i + r] * v[y * w + x + i];
            tmp[y * w + x] = (float)a;
        }
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            double a = 0;
            for (int i = -r; i <= r; ++i) if (y + i >= 0 && y + i < h) a += k[i + r] * tmp[(y + i) * w + x];
            v[y * w + x] = (float)a;
        }
}

/* buildAtlas(): tiles of cw x ch cropped from padded cells, as drawImage does. */
static bool build_atlas(struct graphics *g, struct target *t, int cw, int ch)
{
    int pad = (int)ceil(cw * 0.6), tw = cw + 2 * pad, th = ch + 2 * pad;
    int fs = (int)fmax(5, floor(cw / 0.6 + 0.5));
    size_t tile_n = (size_t)tw * th;
    float *tile = malloc(tile_n * 4 * sizeof(float)); /* regular, bold, shadow, scratch */
    uint8_t *pixels = calloc((size_t)NGLYPHS * cw * ch, 4);
    bool ok = tile && pixels;
    for (int i = 1; ok && i < NGLYPHS; ++i) {
        for (int weight = 0; ok && weight < 2; ++weight) {
            float *cover = tile + weight * tile_n;
            memset(cover, 0, tile_n * sizeof(float));
            ok = rasterize(weight ? g->bold : g->regular, glyph_codes[i], fs,
                           pad + cw / 2.0, pad + ch / 2.0 + fs * 0.03, cover, tw, th);
        }
        if (!ok) break;
        /* shadowBlur = cw * 0.55 is a Gaussian with sigma = shadowBlur / 2. */
        float *shadow = tile + 2 * tile_n;
        memcpy(shadow, tile + tile_n, tile_n * sizeof(float));
        gaussian(shadow, tile + 3 * tile_n, tw, th, cw * 0.55 / 2);
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x) {
                size_t src = (size_t)(y + pad) * tw + x + pad;
                uint8_t *p = &pixels[((size_t)y * NGLYPHS * cw + (size_t)i * cw + x) * 4];
                for (int c = 0; c < 3; ++c)
                    p[c] = (uint8_t)lrintf(fminf(1, fmaxf(0, tile[c * tile_n + src])) * 255);
                p[3] = 255;
            }
    }
    if (ok) {
        if (!t->atlas) texture(&t->atlas, GL_NEAREST);
        glBindTexture(GL_TEXTURE_2D, t->atlas);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, NGLYPHS * cw, ch, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
        t->atlas_cw = cw;
        t->atlas_ch = ch;
    } else {
        fprintf(stderr, "could not rasterize the JetBrains Mono glyph atlas\n");
    }
    free(tile);
    free(pixels);
    return ok;
}

bool graphics_egl(struct graphics *g, EGLenum platform, void *native, EGLint surfaces)
{
    const EGLint attrs[] = {EGL_SURFACE_TYPE, surfaces,
        EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8,
        EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 0, EGL_STENCIL_SIZE, 0, EGL_NONE};
    const EGLint context[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    EGLint count;
    g->display = eglGetPlatformDisplay(platform, native, NULL);
    if (g->display == EGL_NO_DISPLAY || !eglInitialize(g->display, NULL, NULL) ||
        !eglBindAPI(EGL_OPENGL_ES_API) || !eglChooseConfig(g->display, attrs, &g->config, 1, &count) ||
        count != 1 || (g->context = eglCreateContext(g->display, g->config, EGL_NO_CONTEXT, context)) == EGL_NO_CONTEXT) {
        fprintf(stderr, "could not initialize EGL / GLES 3 (error 0x%x)\n", eglGetError());
        return false;
    }
    return true;
}

bool graphics_setup(struct graphics *g)
{
    FT_Library lib;
    FT_Face regular, bold;
    if (FT_Init_FreeType(&lib)) return false;
    g->ft = lib;
    if (FT_New_Memory_Face(lib, font_regular, (FT_Long)font_regular_size, 0, &regular)) return false;
    g->regular = regular;
    if (FT_New_Memory_Face(lib, font_bold, (FT_Long)font_bold_size, 0, &bold)) return false;
    g->bold = bold;
    g->background = program(fullscreen_vs, background_fs);
    g->glyphs = program(glyph_vs, glyph_fs);
    if (!g->background || !g->glyphs) return false;
    g->bg_size = glGetUniformLocation(g->background, "size");
    g->bg_rect = glGetUniformLocation(g->background, "rect");
    g->bg_grid = glGetUniformLocation(g->background, "grid");
    g->bg_field = glGetUniformLocation(g->background, "field");
    g->bg_vacuum = glGetUniformLocation(g->background, "vacuum");
    g->bg_glow_on = glGetUniformLocation(g->background, "glow_on");
    g->gl_size = glGetUniformLocation(g->glyphs, "size");
    g->gl_cell = glGetUniformLocation(g->glyphs, "cellsz");
    g->gl_tints = glGetUniformLocation(g->glyphs, "tints");
    g->gl_golds = glGetUniformLocation(g->glyphs, "golds");
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glGenVertexArrays(1, &g->vao);
    glBindVertexArray(g->vao);
    glGenBuffers(1, &g->instances);
    glBindBuffer(GL_ARRAY_BUFFER, g->instances);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 4 * sizeof(float), 0);
    glEnableVertexAttribArray(0);
    glVertexAttribDivisor(0, 1);
    glUseProgram(g->background);
    glUniform1i(glGetUniformLocation(g->background, "glow"), 0);
    glUseProgram(g->glyphs);
    glUniform1i(glGetUniformLocation(g->glyphs, "atlas"), 0);
    glBlendFunc(GL_ONE, GL_ONE);
    return glGetError() == GL_NO_ERROR;
}

static bool reserve(struct graphics *g, size_t cells, int rows)
{
    if (cells <= g->capacity && (size_t)rows <= g->capacity) return true;
    size_t n = cells > (size_t)rows ? cells : (size_t)rows;
    float *batch = realloc(g->batch, n * 4 * sizeof(float));
    if (!batch) return false;
    g->batch = batch;
    uint8_t *rgba = realloc(g->glow_rgba, n * 4);
    if (!rgba) return false;
    g->glow_rgba = rgba;
    int8_t *glitch = realloc(g->glitch, n);
    if (!glitch) return false;
    g->glitch = glitch;
    g->capacity = n;
    return true;
}

bool graphics_frame(struct graphics *g, struct sim *s, struct target *t, int width, int height)
{
    struct frame *f = &t->frame;
    if (!frame_layout(f, width, height, &s->cfg) || !reserve(g, (size_t)f->n, f->rows)) return false;
    scene_render(s, f);
    if ((t->atlas_cw != f->cw || t->atlas_ch != f->ch) && !build_atlas(g, t, f->cw, f->ch)) return false;

    /* draw(): glow image */
    const struct palette *pal = &s->pal, *gp = &s->pal_gold;
    float gain = 0.85f * s->cfg.glow / 60 * s->glow_boost;
    for (int i = 0; i < f->n; ++i) {
        float v = f->glow[i] * gain, c[3];
        float w = f->glow_g[i] > 0 && f->glow[i] > 1e-6f ? fminf(1, f->glow_g[i] / f->glow[i]) : 0;
        for (int k = 0; k < 3; ++k) c[k] = v * (pal->glow[k] + (gp->glow[k] - pal->glow[k]) * w);
        float hot = v - 1.05f;
        if (hot > 0) { c[0] += hot * 170; c[1] += hot * 140; c[2] += hot * 40; }
        uint8_t *p = &g->glow_rgba[i * 4];
        for (int k = 0; k < 3; ++k) p[k] = (uint8_t)nearbyintf(fminf(c[k], 255));
        p[3] = 255;
    }
    int sx, sy;
    scene_shake(s, f, &sx, &sy, g->glitch);

    glViewport(0, 0, width, height);
    glBindVertexArray(g->vao);
    glDisable(GL_BLEND);
    glUseProgram(g->background);
    glUniform2f(g->bg_size, (float)width, (float)height);
    glUniform4f(g->bg_rect, (float)(f->ox + sx), (float)(f->oy + sy), (float)(f->cols * f->cw), (float)(f->rows * f->ch));
    glUniform2f(g->bg_grid, (float)f->cols, (float)f->rows);
    glUniform3f(g->bg_field, pal->field[0] / 255.0f, pal->field[1] / 255.0f, pal->field[2] / 255.0f);
    glUniform3f(g->bg_vacuum, pal->vacuum[0] / 255.0f, pal->vacuum[1] / 255.0f, pal->vacuum[2] / 255.0f);
    glUniform1f(g->bg_glow_on, gain > 0.01f);
    if (!t->glow) texture(&t->glow, GL_LINEAR);
    glBindTexture(GL_TEXTURE_2D, t->glow);
    if (t->glow_cols != f->cols || t->glow_rows != f->rows) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, f->cols, f->rows, 0, GL_RGBA, GL_UNSIGNED_BYTE, g->glow_rgba);
        t->glow_cols = f->cols;
        t->glow_rows = f->rows;
    } else {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, f->cols, f->rows, GL_RGBA, GL_UNSIGNED_BYTE, g->glow_rgba);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    int count = 0;
    for (int cy = 0; cy < f->rows; ++cy) {
        float y = (float)(f->oy + cy * f->ch + sy);
        int xo = f->ox + sx + g->glitch[cy] * f->cw;
        const uint8_t *glyphs = &f->out_g[cy * f->cols], *tints = &f->out_t[cy * f->cols];
        for (int cx = 0; cx < f->cols; ++cx) {
            if (!glyphs[cx]) continue;
            float *v = &g->batch[count++ * 4];
            v[0] = (float)(xo + cx * f->cw);
            v[1] = y;
            v[2] = glyphs[cx];
            float hu = f->hue[cy * f->cols + cx];
            v[3] = tints[cx] + 16 * (hu > 0 ? (int)fminf(15, hu * 15 + 0.5f) : 0);
        }
    }
    GLfloat tints[NTINTS * 3], golds[NTINTS * 3];
    for (int i = 0; i < NTINTS * 3; ++i) tints[i] = pal->tint[i / 3][i % 3] / 255.0f;
    for (int i = 0; i < NTINTS * 3; ++i) golds[i] = gp->tint[i / 3][i % 3] / 255.0f;
    glEnable(GL_BLEND);
    glUseProgram(g->glyphs);
    glUniform2f(g->gl_size, (float)width, (float)height);
    glUniform2f(g->gl_cell, (float)f->cw, (float)f->ch);
    glUniform3fv(g->gl_tints, NTINTS, tints);
    glUniform3fv(g->gl_golds, NTINTS, golds);
    glBindTexture(GL_TEXTURE_2D, t->atlas);
    glBindBuffer(GL_ARRAY_BUFFER, g->instances);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)count * 4 * sizeof(float), g->batch, GL_STREAM_DRAW);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, count);
    return glGetError() == GL_NO_ERROR;
}

void graphics_release(struct target *t)
{
    if (t->glow) glDeleteTextures(1, &t->glow);
    if (t->atlas) glDeleteTextures(1, &t->atlas);
    frame_free(&t->frame);
    *t = (struct target){0};
}

void graphics_close(struct graphics *g)
{
    if (g->bold) FT_Done_Face(g->bold);
    if (g->regular) FT_Done_Face(g->regular);
    if (g->ft) FT_Done_FreeType(g->ft);
    free(g->batch);
    free(g->glow_rgba);
    free(g->glitch);
    if (g->display == EGL_NO_DISPLAY) return;
    eglMakeCurrent(g->display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    if (g->context != EGL_NO_CONTEXT) eglDestroyContext(g->display, g->context);
    eglTerminate(g->display);
    eglReleaseThread();
}

bool graphics_preview(const char *path, int width, int height, double seconds, const struct settings *cfg)
{
    struct graphics *g = calloc(1, sizeof(*g));
    struct sim *s = malloc(sizeof(*s));
    struct target target = {0};
    EGLSurface surface = EGL_NO_SURFACE;
    bool ok = false;
    if (!g || !s) goto done;
    /* Fixed seed and 60 Hz steps: previews are reproducible. */
    sim_init(s, cfg, 1);
    for (int i = 0, n = (int)floor(seconds * 60 + 0.5); i < n; ++i) sim_step(s, 1 / 60.0);
    if (!graphics_egl(g, EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, EGL_PBUFFER_BIT)) goto done;
    const EGLint attrs[] = {EGL_WIDTH, width, EGL_HEIGHT, height, EGL_NONE};
    surface = eglCreatePbufferSurface(g->display, g->config, attrs);
    if (surface == EGL_NO_SURFACE || !eglMakeCurrent(g->display, surface, surface, g->context)) {
        fprintf(stderr, "could not create preview surface (error 0x%x)\n", eglGetError());
        goto done;
    }
    if (!graphics_setup(g) || !graphics_frame(g, s, &target, width, height)) goto done;
    uint8_t *pixels = malloc((size_t)width * height * 4);
    if (!pixels) goto done;
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    if (glGetError() == GL_NO_ERROR) {
        png_image image = {.version = PNG_IMAGE_VERSION, .width = (unsigned)width,
                           .height = (unsigned)height, .format = PNG_FORMAT_RGBA};
        ok = png_image_write_to_file(&image, path, 0, pixels, -4 * width, NULL);
        if (!ok) fprintf(stderr, "%s: %s\n", path, image.message);
        png_image_free(&image);
    }
    free(pixels);

done:
    if (g && g->display != EGL_NO_DISPLAY && g->context != EGL_NO_CONTEXT &&
        eglGetCurrentContext() == g->context) graphics_release(&target);
    else frame_free(&target.frame);
    if (g && surface != EGL_NO_SURFACE) eglDestroySurface(g->display, surface);
    if (g) graphics_close(g);
    free(g);
    free(s);
    return ok;
}
