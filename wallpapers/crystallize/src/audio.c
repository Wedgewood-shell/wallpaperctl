#include "audio.h"
#include "kick.h"

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define RING 64 /* power of two */
#define ACTIVE_NS 1000000000LL

struct audio {
    struct pw_thread_loop *loop;
    struct pw_stream *stream;
    struct spa_hook listener;
    struct kick_detector detector; /* touched only on the PipeWire loop thread */
    int channels;
    /* single producer (PipeWire loop) / single consumer (renderer) */
    _Atomic unsigned head, tail;
    float ring[RING];
    _Atomic float bass;
    _Atomic long long audible_ns;
};

static long long monotonic_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static void push_kick(void *user, float strength)
{
    struct audio *a = user;
    unsigned head = atomic_load_explicit(&a->head, memory_order_relaxed);
    if (head - atomic_load_explicit(&a->tail, memory_order_acquire) >= RING) return; /* consumer stalled */
    a->ring[head % RING] = strength;
    atomic_store_explicit(&a->head, head + 1, memory_order_release);
}

static void on_param_changed(void *data, uint32_t id, const struct spa_pod *param)
{
    struct audio *a = data;
    struct spa_audio_info_raw info;
    if (!param || id != SPA_PARAM_Format || spa_format_audio_raw_parse(param, &info) < 0) return;
    if (!info.rate || !info.channels) return;
    a->channels = (int)info.channels;
    kick_init(&a->detector, info.rate);
}

static void on_process(void *data)
{
    struct audio *a = data;
    struct pw_buffer *b = pw_stream_dequeue_buffer(a->stream);
    if (!b) return;
    struct spa_buffer *buf = b->buffer;
    const struct spa_data *d = &buf->datas[0];
    if (d->data && d->chunk && a->channels > 0) {
        uint32_t offset = d->chunk->offset % (d->maxsize ? d->maxsize : 1);
        uint32_t size = d->chunk->size;
        if (offset + size > d->maxsize) size = d->maxsize - offset;
        size_t frames = size / (sizeof(float) * a->channels);
        kick_feed(&a->detector, (const float *)((const char *)d->data + offset), frames, a->channels, push_kick, a);
        atomic_store_explicit(&a->bass, a->detector.level, memory_order_relaxed);
        if (a->detector.audible) atomic_store_explicit(&a->audible_ns, monotonic_ns(), memory_order_relaxed);
    }
    pw_stream_queue_buffer(a->stream, b);
}

static const struct pw_stream_events stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .param_changed = on_param_changed,
    .process = on_process,
};

struct audio *audio_start(void)
{
    pw_init(NULL, NULL);
    struct audio *a = calloc(1, sizeof(*a));
    if (!a) return NULL;
    atomic_init(&a->audible_ns, -ACTIVE_NS * 10);
    a->loop = pw_thread_loop_new("crystal-audio", NULL);
    if (!a->loop) goto fail;
    /* Capture the default sink's monitor and follow default-device changes.
     * Passive: the wallpaper never keeps an idle output device awake. */
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio", PW_KEY_MEDIA_CATEGORY, "Capture", PW_KEY_MEDIA_ROLE, "Music",
        PW_KEY_STREAM_CAPTURE_SINK, "true", PW_KEY_NODE_PASSIVE, "true",
        PW_KEY_APP_NAME, "niri-wallpaper-renderer", PW_KEY_NODE_NAME, "niri-wallpaper-renderer",
        PW_KEY_NODE_DESCRIPTION, "Wallpaper bass-kick listener", NULL);
    if (!props) goto fail;
    a->stream = pw_stream_new_simple(pw_thread_loop_get_loop(a->loop), "bass kicks", props, &stream_events, a);
    if (!a->stream) goto fail;
    uint8_t storage[512];
    struct spa_pod_builder builder = SPA_POD_BUILDER_INIT(storage, sizeof(storage));
    struct spa_audio_info_raw want = {.format = SPA_AUDIO_FORMAT_F32, .rate = 48000, .channels = 2};
    const struct spa_pod *params[1] = {spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat, &want)};
    if (pw_stream_connect(a->stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS, params, 1) < 0 ||
        pw_thread_loop_start(a->loop) < 0)
        goto fail;
    return a;

fail:
    fprintf(stderr, "PipeWire unavailable: lightning follows its timer only\n");
    audio_stop(a);
    return NULL;
}

void audio_poll(struct audio *a, struct audio_state *out)
{
    *out = (struct audio_state){0};
    if (!a) return;
    out->active = monotonic_ns() - atomic_load_explicit(&a->audible_ns, memory_order_relaxed) < ACTIVE_NS;
    out->bass = out->active ? atomic_load_explicit(&a->bass, memory_order_relaxed) : 0;
    unsigned tail = atomic_load_explicit(&a->tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&a->head, memory_order_acquire);
    for (; tail != head; ++tail)
        if (out->kicks < AUDIO_MAX_KICKS) out->strength[out->kicks++] = a->ring[tail % RING];
    atomic_store_explicit(&a->tail, tail, memory_order_release);
}

void audio_set_active(struct audio *a, bool active)
{
    if (!a) return;
    pw_thread_loop_lock(a->loop);
    pw_stream_set_active(a->stream, active);
    pw_thread_loop_unlock(a->loop);
}

void audio_stop(struct audio *a)
{
    if (!a) return;
    if (a->loop) pw_thread_loop_stop(a->loop);
    if (a->stream) pw_stream_destroy(a->stream);
    if (a->loop) pw_thread_loop_destroy(a->loop);
    free(a);
    pw_deinit();
}
