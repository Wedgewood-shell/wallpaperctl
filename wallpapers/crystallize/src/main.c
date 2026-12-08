#include "audio.h"
#include "graphics.h"
#include "wallpaper_control.h"
#ifdef CRYSTALLIZE_WITH_MUSIC
#include "video.h"
#endif

#include <EGL/eglext.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/signalfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-egl.h>

#include "fractional-scale-v1-client.h"
#include "viewporter-client.h"
#include "wlr-layer-shell-unstable-v1-client.h"

struct app;
struct output {
    struct wl_list link;
    struct app *app;
    struct wl_output *proxy;
    uint32_t global_id;
    char *name;
    int scale, width, height, buffer_w, buffer_h;
    uint32_t fractional;
    bool redraw, resize_pending, closed;
    struct wl_surface *surface;
    struct wl_callback *frame;
    struct zwlr_layer_surface_v1 *layer;
    struct wp_fractional_scale_v1 *scale_object;
    struct wp_viewport *viewport;
    struct wl_egl_window *window;
    EGLSurface egl;
    struct target target;
};

struct app {
    const char *selected;
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct zwlr_layer_shell_v1 *shell;
    struct wp_fractional_scale_manager_v1 *fractional;
    struct wp_viewporter *viewporter;
    struct wl_list outputs;
    struct graphics gfx;
    struct sim *sim;
    struct audio *audio;
    struct wallpaper_control control;
    double start, sim_clock;
    bool gfx_ready, failed;
    /* Whether any output animates; otherwise the simulation and audio capture stop. */
    bool active;
};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static void drop_surface(struct output *o)
{
    EGLDisplay d = o->app->gfx.display;
    if (o->frame) wl_callback_destroy(o->frame);
    if (o->egl != EGL_NO_SURFACE) {
        if (eglGetCurrentContext() == o->app->gfx.context ||
            eglMakeCurrent(d, o->egl, o->egl, o->app->gfx.context))
            graphics_release(&o->target);
        else
            frame_free(&o->target.frame);
        o->target = (struct target){0};
        if (eglGetCurrentSurface(EGL_DRAW) == o->egl)
            eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroySurface(d, o->egl);
    }
    if (o->window) wl_egl_window_destroy(o->window);
    if (o->scale_object) wp_fractional_scale_v1_destroy(o->scale_object);
    if (o->viewport) wp_viewport_destroy(o->viewport);
    if (o->layer) zwlr_layer_surface_v1_destroy(o->layer);
    if (o->surface) wl_surface_destroy(o->surface);
    o->frame = NULL;
    o->egl = EGL_NO_SURFACE;
    o->window = NULL;
    o->scale_object = NULL;
    o->viewport = NULL;
    o->layer = NULL;
    o->surface = NULL;
}

static void drop_output(struct output *o)
{
    drop_surface(o);
    if (wl_output_get_version(o->proxy) >= WL_OUTPUT_RELEASE_SINCE_VERSION)
        wl_output_release(o->proxy);
    else
        wl_output_destroy(o->proxy);
    wl_list_remove(&o->link);
    free(o->name);
    free(o);
}

static void configure(void *data, struct zwlr_layer_surface_v1 *layer,
                      uint32_t serial, uint32_t width, uint32_t height)
{
    struct output *o = data;
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    if (width && height && width <= INT32_MAX && height <= INT32_MAX) {
        o->width = (int)width;
        o->height = (int)height;
        o->resize_pending = o->redraw = true;
    }
}

static void closed(void *data, struct zwlr_layer_surface_v1 *layer)
{
    (void)layer;
    struct output *o = data;
    o->closed = true;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {configure, closed};

static void output_scale(void *data, struct wl_output *proxy, int32_t scale)
{
    (void)proxy;
    struct output *o = data;
    o->scale = scale > 0 ? scale : 1;
    if (!o->fractional) o->resize_pending = o->redraw = true;
}

static void output_name(void *data, struct wl_output *proxy, const char *name)
{
    (void)proxy;
    struct output *o = data;
    free(o->name);
    o->name = strdup(name);
    if (!o->name) o->app->failed = true;
}

static void output_geometry(void *data, struct wl_output *p, int32_t x, int32_t y,
    int32_t pw, int32_t ph, int32_t sub, const char *make, const char *model, int32_t tr)
{
    (void)data; (void)p; (void)x; (void)y; (void)pw; (void)ph;
    (void)sub; (void)make; (void)model; (void)tr;
}

static void output_mode(void *data, struct wl_output *p, uint32_t flags,
                        int32_t w, int32_t h, int32_t hz)
{
    (void)data; (void)p; (void)flags; (void)w; (void)h; (void)hz;
}

static void output_done(void *data, struct wl_output *p) { (void)data; (void)p; }
static void output_description(void *data, struct wl_output *p, const char *description)
{
    (void)data; (void)p; (void)description;
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry, .mode = output_mode, .done = output_done,
    .scale = output_scale, .name = output_name, .description = output_description
};

static void fractional_scale(void *data, struct wp_fractional_scale_v1 *object, uint32_t scale)
{
    (void)object;
    struct output *o = data;
    if (scale && o->fractional != scale) {
        o->fractional = scale;
        o->resize_pending = o->redraw = true;
    }
}

static const struct wp_fractional_scale_v1_listener fractional_listener = {fractional_scale};

static void announce(void *data, struct wl_registry *r, uint32_t id,
                     const char *interface, uint32_t version)
{
    struct app *a = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0 && version >= 3) {
        a->compositor = wl_registry_bind(r, id, &wl_compositor_interface, version < 4 ? version : 4);
    } else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
        a->shell = wl_registry_bind(r, id, &zwlr_layer_shell_v1_interface, version < 3 ? version : 3);
    } else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
        a->viewporter = wl_registry_bind(r, id, &wp_viewporter_interface, 1);
    } else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
        a->fractional = wl_registry_bind(r, id, &wp_fractional_scale_manager_v1_interface, 1);
    } else if (strcmp(interface, wl_output_interface.name) == 0) {
        struct output *o = calloc(1, sizeof(*o));
        if (!o) { a->failed = true; return; }
        o->app = a;
        o->global_id = id;
        o->scale = 1;
        o->proxy = wl_registry_bind(r, id, &wl_output_interface, version < 4 ? version : 4);
        if (!o->proxy) { free(o); a->failed = true; return; }
        wl_output_add_listener(o->proxy, &output_listener, o);
        wl_list_insert(a->outputs.prev, &o->link);
    }
}

static void remove_global(void *data, struct wl_registry *r, uint32_t id)
{
    (void)r;
    struct app *a = data;
    struct output *o;
    wl_list_for_each(o, &a->outputs, link) {
        if (o->global_id == id) { drop_output(o); return; }
    }
}

static const struct wl_registry_listener registry_listener = {announce, remove_global};

static bool make_surface(struct output *o)
{
    struct app *a = o->app;
    o->surface = wl_compositor_create_surface(a->compositor);
    if (!o->surface) return false;
    o->layer = zwlr_layer_shell_v1_get_layer_surface(a->shell, o->surface, o->proxy,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND, "niri-wallpaper-renderer");
    if (!o->layer) return false;
    zwlr_layer_surface_v1_add_listener(o->layer, &layer_listener, o);
    zwlr_layer_surface_v1_set_anchor(o->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
        ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(o->layer, 0, 0);
    zwlr_layer_surface_v1_set_exclusive_zone(o->layer, -1);
    // Ignore all input so the background doesn't intercept desktop gestures.
    struct wl_region *input = wl_compositor_create_region(a->compositor);
    if (!input) return false;
    wl_surface_set_input_region(o->surface, input);
    wl_region_destroy(input);
    if (a->viewporter && a->fractional) {
        o->viewport = wp_viewporter_get_viewport(a->viewporter, o->surface);
        o->scale_object = wp_fractional_scale_manager_v1_get_fractional_scale(a->fractional, o->surface);
        if (!o->viewport || !o->scale_object) return false;
        wp_fractional_scale_v1_add_listener(o->scale_object, &fractional_listener, o);
    }
    wl_surface_commit(o->surface);
    return true;
}

static void frame_done(void *data, struct wl_callback *callback, uint32_t timestamp)
{
    (void)timestamp;
    struct output *o = data;
    wl_callback_destroy(callback);
    o->frame = NULL;
    o->redraw = true;
}

static const struct wl_callback_listener frame_listener = {frame_done};

static bool resize(struct output *o)
{
    struct app *a = o->app;
    uint64_t scale = o->viewport && o->fractional ? o->fractional : 120ULL * o->scale;
    uint64_t w = ((uint64_t)o->width * scale + 60) / 120;
    uint64_t h = ((uint64_t)o->height * scale + 60) / 120;
    if (!w || !h || w > INT32_MAX || h > INT32_MAX) return false;
    int width = (int)w, height = (int)h;
    if (o->viewport)
        wp_viewport_set_destination(o->viewport, o->width, o->height);
    else
        wl_surface_set_buffer_scale(o->surface, o->scale);
    struct wl_region *opaque = wl_compositor_create_region(a->compositor);
    if (!opaque) return false;
    wl_region_add(opaque, 0, 0, o->width, o->height);
    wl_surface_set_opaque_region(o->surface, opaque);
    wl_region_destroy(opaque);
    if (!o->window) {
        o->window = wl_egl_window_create(o->surface, width, height);
        if (!o->window) return false;
        o->egl = eglCreatePlatformWindowSurface(a->gfx.display, a->gfx.config, o->window, NULL);
        if (o->egl == EGL_NO_SURFACE) return false;
    } else if (width != o->buffer_w || height != o->buffer_h) {
        wl_egl_window_resize(o->window, width, height, 0, 0);
    }
    o->buffer_w = width;
    o->buffer_h = height;
    return true;
}

/* Paused by the user or automatically, or this output is held. */
static bool output_active(const struct app *a, const struct output *o)
{
    return !a->control.paused && !a->control.auto_paused &&
           !wallpaper_control_output_held(&a->control, o->name);
}

static bool render(struct output *o, double elapsed)
{
    struct app *a = o->app;
    bool first = !o->window;
    if ((first || o->resize_pending) && !resize(o)) return false;
    o->resize_pending = false;
    if (!eglMakeCurrent(a->gfx.display, o->egl, o->egl, a->gfx.context)) return false;
    // The layer surface's pending callback, not a periodic timer, paces this output.
    if (first) eglSwapInterval(a->gfx.display, 0);
    if (!a->gfx_ready) {
        if (!graphics_setup(&a->gfx)) return false;
        a->gfx_ready = true;
    }
    /* One simulation shared by all outputs, advanced to the newest frame time.
     * Like the original, a single step never exceeds 0.1 s. */
    double dt = elapsed - a->sim_clock;
    if (dt > 0) {
        struct audio_state music;
        audio_poll(a->audio, &music);
        if (a->sim->lock_target || a->sim->lock_mix > 0.08)
            sim_audio(a->sim, false, 0, NULL, 0);
        else
            sim_audio(a->sim, music.active, music.bass, music.strength, music.kicks);
        sim_step(a->sim, dt > 0.1 ? 0.1 : dt);
        a->sim_clock = elapsed;
    }
    if (!graphics_frame(&a->gfx, a->sim, &o->target, o->buffer_w, o->buffer_h)) return false;
    if (!o->frame && output_active(a, o)) {
        o->frame = wl_surface_frame(o->surface);
        if (!o->frame) return false;
        wl_callback_add_listener(o->frame, &frame_listener, o);
    }
    o->redraw = false;
    return eglSwapBuffers(a->gfx.display, o->egl);
}

static bool selected(const struct app *a, const struct output *o)
{
    return !a->selected || (o->name && strcmp(o->name, a->selected) == 0);
}

static void set_active(struct app *a, bool active)
{
    if (active == a->active) return;
    if (active) {
        /* Do not simulate the time or replay kicks collected while inactive. */
        struct audio_state discard;
        audio_poll(a->audio, &discard);
        a->start = now() - a->sim_clock;
        struct output *o;
        wl_list_for_each(o, &a->outputs, link) o->redraw = true;
    }
    audio_set_active(a->audio, active);
    a->active = active;
}

static bool service_outputs(struct app *a)
{
    struct output *o;
    bool any = false;
    wl_list_for_each(o, &a->outputs, link)
        if (!o->closed && selected(a, o) && output_active(a, o)) any = true;
    set_active(a, any);
    double elapsed = a->active ? now() - a->start : a->sim_clock;
    wl_list_for_each(o, &a->outputs, link) {
        if (o->closed) { drop_surface(o); continue; }
        if (!selected(a, o)) continue;
        if (!o->surface && !make_surface(o)) return false;
        bool draw = output_active(a, o) ? o->redraw : !o->window || o->resize_pending;
        if (draw && !o->frame && o->width && o->height && !render(o, elapsed)) {
            fprintf(stderr, "%s: failed to render (EGL error 0x%x)\n",
                    o->name ? o->name : "output", eglGetError());
            return false;
        }
    }
    return true;
}

static bool loop(struct app *a, int sigfd)
{
    struct wl_display *d = a->display;
    struct pollfd p[] = {{.fd = wl_display_get_fd(d)}, {.fd = sigfd, .events = POLLIN},
                         {.fd = a->control.fd, .events = POLLIN}};
    for (;;) {
        if (wl_display_dispatch_pending(d) < 0 || a->failed || !service_outputs(a)) return false;
        if (wl_display_prepare_read(d) < 0) continue;
        p[0].events = POLLIN;
        if (wl_display_flush(d) < 0) {
            if (errno != EAGAIN) { wl_display_cancel_read(d); return false; }
            p[0].events |= POLLOUT;
        }
        int n = poll(p, sizeof(p) / sizeof(p[0]), -1);
        if (n < 0) {
            wl_display_cancel_read(d);
            if (errno == EINTR) continue;
            return false;
        }
        if (p[1].revents) { wl_display_cancel_read(d); return (p[1].revents & POLLIN) != 0; }
        if (p[0].revents & POLLIN) {
            if (wl_display_read_events(d) < 0) return false;
        } else {
            wl_display_cancel_read(d);
            if (p[0].revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        }
        if (p[2].revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        if (p[2].revents & POLLIN) {
            bool locked = a->control.locked;
            wallpaper_control_dispatch(&a->control);
            if (a->control.stopping) return true;
            if (locked != a->control.locked) sim_set_lock(a->sim, a->control.locked);
            if (a->control.lock_snap) {
                a->control.lock_snap = false;
                sim_snap_lock(a->sim);
                struct output *o;
                wl_list_for_each(o, &a->outputs, link) o->redraw = true;
            }
            /* An output may have been released from a hold: draw it again. */
            struct output *o;
            wl_list_for_each(o, &a->outputs, link) o->redraw = true;
        }
    }
}

static bool wallpaper(const char *screen, const struct settings *cfg, bool listen, int control_fd)
{
    struct app *a = calloc(1, sizeof(*a));
    if (!a) return false;
    if (!wallpaper_control_init(&a->control, control_fd)) {
        fputs("invalid wallpaperctl control descriptor\n", stderr);
        free(a);
        return false;
    }
    a->control.lock_supported = true;
    a->control.locked = cfg->lock_mode;
    a->sim = malloc(sizeof(*a->sim));
    if (!a->sim) { free(a); return false; }
    struct timespec seed;
    clock_gettime(CLOCK_REALTIME, &seed);
    sim_init(a->sim, cfg, (uint64_t)seed.tv_sec * 1000000007ULL ^ (uint64_t)seed.tv_nsec);
    a->selected = screen;
    wl_list_init(&a->outputs);
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    int sigfd = -1;
    bool ok = false;
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0 || (sigfd = signalfd(-1, &mask, SFD_CLOEXEC)) < 0) {
        perror("signal setup");
        goto done;
    }
    a->display = wl_display_connect(NULL);
    if (!a->display) { fprintf(stderr, "could not connect to Wayland\n"); goto done; }
    a->registry = wl_display_get_registry(a->display);
    if (!a->registry) goto done;
    wl_registry_add_listener(a->registry, &registry_listener, a);
    if (wl_display_roundtrip(a->display) < 0 || wl_display_roundtrip(a->display) < 0 || a->failed) goto done;
    if (!a->shell || !a->compositor) {
        fprintf(stderr, "the compositor must support wlr-layer-shell and wl_compositor v3\n");
        goto done;
    }
    if (screen) {
        bool found = false;
        struct output *o;
        wl_list_for_each(o, &a->outputs, link) if (selected(a, o)) found = true;
        if (!found) { fprintf(stderr, "no Wayland output named %s\n", screen); goto done; }
    }
    if (!graphics_egl(&a->gfx, EGL_PLATFORM_WAYLAND_KHR, a->display, EGL_WINDOW_BIT)) goto done;
    if (listen) a->audio = audio_start();
    a->start = now();
    a->active = true;
    ok = loop(a, sigfd);
    if (!ok && wl_display_get_error(a->display)) perror("Wayland connection");

done:;
    struct output *o, *tmp;
    wl_list_for_each_safe(o, tmp, &a->outputs, link) drop_output(o);
    graphics_close(&a->gfx);
    if (a->viewporter) wp_viewporter_destroy(a->viewporter);
    if (a->fractional) wp_fractional_scale_manager_v1_destroy(a->fractional);
    if (a->shell) {
        if (zwlr_layer_shell_v1_get_version(a->shell) >= ZWLR_LAYER_SHELL_V1_DESTROY_SINCE_VERSION)
            zwlr_layer_shell_v1_destroy(a->shell);
        else
            wl_proxy_destroy((struct wl_proxy *)a->shell);
    }
    if (a->compositor) wl_compositor_destroy(a->compositor);
    if (a->registry) wl_registry_destroy(a->registry);
    if (a->display) wl_display_disconnect(a->display);
    if (sigfd >= 0) close(sigfd);
    audio_stop(a->audio);
    free(a->sim);
    free(a);
    return ok;
}

static void usage(FILE *stream, const char *name)
{
    fprintf(stream,
            "Usage: %s [--output NAME] [--accent RRGGBB] [--no-audio] [--lock-mode]\n"
            "       %s --preview FILE WIDTH HEIGHT SECONDS [--accent RRGGBB] [--lock-mode]\n"
            "       %s --kicks    print bass kicks detected in the playing audio\n",
            name, name, name);
#ifdef CRYSTALLIZE_WITH_MUSIC
    fprintf(stream, "       %s --render-video MUSIC.txt WIDTH HEIGHT FPS [--accent RRGGBB] | ffmpeg ...\n", name);
#endif
    fputs("The default accent is Wedgewood blue (8698df); the original wallpaper uses 2e8cf5.\n"
          "While audio plays, strikes follow strong bass kicks instead of the timer.\n", stream);
}

static bool accent(const char *text, float *rgb)
{
    if (*text == '#') ++text;
    char *end;
    unsigned long v = strtoul(text, &end, 16);
    if (strlen(text) != 6 || *end) return false;
    rgb[0] = ((v >> 16) & 255) / 255.0f;
    rgb[1] = ((v >> 8) & 255) / 255.0f;
    rgb[2] = (v & 255) / 255.0f;
    return true;
}

static int dimension(const char *text)
{
    char *end;
    long value = strtol(text, &end, 10);
    return (*text && !*end && value >= 1 && value <= 8192) ? (int)value : 0;
}

static int print_kicks(void)
{
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    struct timespec poll_every = {0, 10000000}, start;
    struct audio *audio = audio_start();
    if (!audio || sigprocmask(SIG_BLOCK, &mask, NULL) < 0) { audio_stop(audio); return 1; }
    clock_gettime(CLOCK_MONOTONIC, &start);
    bool was_active = false;
    printf("Listening to the default output; Ctrl+C to stop.\n");
    while (sigtimedwait(&mask, NULL, &poll_every) < 0) {
        struct audio_state st;
        audio_poll(audio, &st);
        double t = now() - (start.tv_sec + start.tv_nsec * 1e-9);
        if (st.active != was_active) printf("%8.3f  %s\n", t, st.active ? "audio playing" : "silence: timed strikes");
        was_active = st.active;
        for (int i = 0; i < st.kicks; ++i)
            printf("%8.3f  kick %.2f -> %s\n", t, st.strength[i], st.strength[i] >= STRONG_KICK ? "strike" : "arc");
        fflush(stdout);
    }
    audio_stop(audio);
    return 0;
}

int main(int argc, char **argv)
{
    struct settings cfg;
    settings_default(&cfg);
    const char *screen = NULL, *preview = NULL;
#ifdef CRYSTALLIZE_WITH_MUSIC
    const char *music = NULL;
    int fps = 0;
#endif
    bool listen = true;
    int w = 0, h = 0, control_fd = -1;
    double t = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") == 0) { usage(stdout, argv[0]); return 0; }
        if (strcmp(argv[i], "--kicks") == 0 && argc == 2) return print_kicks();
        if (strcmp(argv[i], "--no-audio") == 0) { listen = false; continue; }
        if (strcmp(argv[i], "--lock-mode") == 0) { cfg.lock_mode = true; continue; }
        if (strcmp(argv[i], "--control-fd") == 0 && i + 1 < argc && control_fd < 0) {
            control_fd = dimension(argv[++i]);
            if (control_fd < 3) return 2;
        } else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc && !screen) {
            screen = argv[++i];
        } else if (strcmp(argv[i], "--accent") == 0 && i + 1 < argc && accent(argv[i + 1], cfg.accent)) {
            ++i;
#ifdef CRYSTALLIZE_WITH_MUSIC
        } else if (strcmp(argv[i], "--render-video") == 0 && i + 4 < argc && !music) {
            music = argv[i + 1];
            w = dimension(argv[i + 2]);
            h = dimension(argv[i + 3]);
            fps = dimension(argv[i + 4]);
            if (!w || !h || !fps || fps > 240) { usage(stderr, argv[0]); return 2; }
            i += 4;
#else
        } else if (strcmp(argv[i], "--render-video") == 0) {
            fputs("Offline video requires the music module: run 'make music' and use build/crystallize-music.\n", stderr);
            return 2;
#endif
        } else if (strcmp(argv[i], "--preview") == 0 && i + 4 < argc && !preview) {
            char *end;
            preview = argv[i + 1];
            w = dimension(argv[i + 2]);
            h = dimension(argv[i + 3]);
            t = strtod(argv[i + 4], &end);
            if (!w || !h || argv[i + 4] == end || *end || !isfinite(t) || t < 0 || t > 3600) {
                usage(stderr, argv[0]);
                return 2;
            }
            i += 4;
        } else {
            usage(stderr, argv[0]);
            return 2;
        }
    }
    if (preview && screen) { usage(stderr, argv[0]); return 2; }
#ifdef CRYSTALLIZE_WITH_MUSIC
    if (music) {
        if (preview || screen || cfg.lock_mode) { usage(stderr, argv[0]); return 2; }
        return render_video(music, w, h, fps, &cfg) ? 0 : 1;
    }
#endif
    if (preview) return graphics_preview(preview, w, h, t, &cfg) ? 0 : 1;
    return wallpaper(screen, &cfg, listen, control_fd) ? 0 : 1;
}
