#include "audio_io.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/log.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool grow(struct pcm *p, size_t *cap, size_t need)
{
    if (need <= *cap) return true;
    size_t c = *cap ? *cap : 1 << 20;
    while (c < need) c *= 2;
    for (int ch = 0; ch < p->channels; ++ch) {
        float *d = realloc(p->data[ch], sizeof(float) * c);
        if (!d) return false;
        p->data[ch] = d;
    }
    *cap = c;
    return true;
}

static SwrContext *make_swr(const AVChannelLayout *in_layout, enum AVSampleFormat in_fmt, int in_rate,
                            const AVChannelLayout *out_layout, int out_rate)
{
    SwrContext *swr = NULL;
    if (swr_alloc_set_opts2(&swr, out_layout, AV_SAMPLE_FMT_FLTP, out_rate, in_layout, in_fmt, in_rate, 0, NULL) < 0)
        return NULL;
    av_opt_set(swr, "resampler", "soxr", 0);
    av_opt_set_int(swr, "precision", 20, 0); /* soxr "HQ" */
    if (swr_init(swr) < 0) swr_free(&swr);
    return swr;
}

bool pcm_load(const char *path, int rate, struct pcm *out)
{
    *out = (struct pcm){.rate = rate};
    AVFormatContext *fmt = NULL;
    AVCodecContext *dec = NULL;
    SwrContext *swr = NULL;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    bool ok = false;
    size_t cap = 0;
    av_log_set_level(AV_LOG_ERROR);
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0 || avformat_find_stream_info(fmt, NULL) < 0) {
        fprintf(stderr, "%s: cannot open\n", path);
        goto done;
    }
    int si = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (si < 0) { fprintf(stderr, "%s: no audio stream\n", path); goto done; }
    const AVCodec *codec = avcodec_find_decoder(fmt->streams[si]->codecpar->codec_id);
    dec = avcodec_alloc_context3(codec);
    if (!codec || !dec || avcodec_parameters_to_context(dec, fmt->streams[si]->codecpar) < 0 ||
        avcodec_open2(dec, codec, NULL) < 0) {
        fprintf(stderr, "%s: cannot decode\n", path);
        goto done;
    }
    out->channels = dec->ch_layout.nb_channels >= 2 ? 2 : 1;
    AVChannelLayout layout;
    av_channel_layout_default(&layout, out->channels);
    swr = make_swr(&dec->ch_layout, dec->sample_fmt, dec->sample_rate, &layout, rate);
    if (!swr) goto done;
    for (int eof = 0; !eof;) {
        int r = av_read_frame(fmt, pkt);
        if (r < 0) { eof = 1; avcodec_send_packet(dec, NULL); }
        else if (pkt->stream_index != si) { av_packet_unref(pkt); continue; }
        else { avcodec_send_packet(dec, pkt); av_packet_unref(pkt); }
        while (avcodec_receive_frame(dec, frame) == 0) {
            int max = swr_get_out_samples(swr, frame->nb_samples);
            if (!grow(out, &cap, out->frames + max)) goto done;
            uint8_t *dst[2] = {(uint8_t *)(out->data[0] + out->frames),
                               out->channels > 1 ? (uint8_t *)(out->data[1] + out->frames) : NULL};
            int n = swr_convert(swr, dst, max, (const uint8_t **)frame->extended_data, frame->nb_samples);
            if (n < 0) goto done;
            out->frames += n;
        }
    }
    for (;;) { /* flush the resampler */
        if (!grow(out, &cap, out->frames + 8192)) goto done;
        uint8_t *dst[2] = {(uint8_t *)(out->data[0] + out->frames),
                           out->channels > 1 ? (uint8_t *)(out->data[1] + out->frames) : NULL};
        int n = swr_convert(swr, dst, 8192, NULL, 0);
        if (n <= 0) break;
        out->frames += n;
    }
    ok = out->frames > 0;
done:
    swr_free(&swr);
    avcodec_free_context(&dec);
    avformat_close_input(&fmt);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    if (!ok) pcm_free(out);
    return ok;
}

float *resample_mono(const float *x, size_t n, int from, int to, size_t *out_n)
{
    AVChannelLayout mono = AV_CHANNEL_LAYOUT_MONO;
    SwrContext *swr = make_swr(&mono, AV_SAMPLE_FMT_FLTP, from, &mono, to);
    if (!swr) return NULL;
    size_t cap = (size_t)((double)n * to / from) + 16384;
    float *y = malloc(sizeof(float) * cap);
    const uint8_t *src[1] = {(const uint8_t *)x};
    uint8_t *dst[1] = {(uint8_t *)y};
    int got = swr_convert(swr, dst, (int)cap, src, (int)n);
    size_t total = got > 0 ? (size_t)got : 0;
    for (;;) {
        dst[0] = (uint8_t *)(y + total);
        int k = swr_convert(swr, dst, (int)(cap - total), NULL, 0);
        if (k <= 0) break;
        total += k;
    }
    swr_free(&swr);
    *out_n = total;
    return y;
}

void pcm_free(struct pcm *p)
{
    free(p->data[0]);
    free(p->data[1]);
    *p = (struct pcm){0};
}
