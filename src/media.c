#include "media.h"
#include "util.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define FRAME_QUEUE_CAP 6
#define MAX_VIDEO_WIDTH 1920
#define MAX_IMAGE_SIDE 4096
#define AUDIO_RATE 48000
#define AUDIO_CHANNELS 2
#define AUDIO_MAX_QUEUED_SECONDS 1.0

struct MediaDecoder {
    SDL_Thread *thread;
    SDL_Mutex *mu;
    bool quit;

    /* Shared request state, guarded by mu. */
    uint64_t seek_gen;
    double seek_target;
    double clock;
    bool playing;
    SDL_AudioStream *astream;

    /* Shared frame pool / ready queue, guarded by mu. */
    AVFrame *ready[FRAME_QUEUE_CAP];
    int n_ready;
    AVFrame *pool[FRAME_QUEUE_CAP];
    int n_pool;

    /* Worker-only decode state. */
    AVFormatContext *fmt;
    AVCodecContext *vctx;
    AVCodecContext *actx;
    int vidx;
    int aidx;
    AVStream *vstream;
    AVStream *astream_info;
    SwsContext *sws;
    SwrContext *swr;
    AVFrame *vframe;
    AVFrame *aframe;
    AVPacket *pkt;
    int out_w;
    int out_h;
    int out_fmt; /* AVPixelFormat */
    double fps;
    double drop_until;
    double last_vpts;
    double audio_next;
    bool eof;
    bool flushing;
    bool failed;
    char err[192];
    bool audio_ok;
    bool use_nv12;
    uint64_t handled_gen;
};

static bool g_nv12_checked = false;
static bool g_nv12_ok = false;
static SDL_Renderer *g_nv12_renderer = NULL;

bool media_nv12_supported(SDL_Renderer *renderer)
{
    if (!renderer) {
        return false;
    }
    if (g_nv12_checked && g_nv12_renderer == renderer) {
        return g_nv12_ok;
    }
    SDL_Texture *probe = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_NV12,
                                           SDL_TEXTUREACCESS_STREAMING, 16, 16);
    g_nv12_ok = probe != NULL;
    if (probe) {
        SDL_DestroyTexture(probe);
    }
    g_nv12_renderer = renderer;
    g_nv12_checked = true;
    return g_nv12_ok;
}

static void set_error(MediaDecoder *d, const char *what, int averr)
{
    char avbuf[160] = {0};
    if (averr != 0) {
        av_strerror(averr, avbuf, sizeof(avbuf));
        snprintf(d->err, sizeof(d->err), "%s: %s", what, avbuf);
    } else {
        snprintf(d->err, sizeof(d->err), "%s", what);
    }
    d->err[sizeof(d->err) - 1] = '\0';
}

static void fail_decoder(MediaDecoder *d, const char *what, int averr)
{
    SDL_LockMutex(d->mu);
    if (!d->failed) {
        d->failed = true;
        set_error(d, what, averr);
    }
    SDL_UnlockMutex(d->mu);
}

static double pts_to_seconds(int64_t pts, AVRational tb)
{
    if (pts == AV_NOPTS_VALUE) {
        return -1.0;
    }
    return (double)pts * av_q2d(tb);
}

/* ------------------------------------------------------------------------- */
/* Frame pool helpers                                                         */
/* ------------------------------------------------------------------------- */

static AVFrame *pool_acquire(MediaDecoder *d)
{
    SDL_LockMutex(d->mu);
    AVFrame *f = NULL;
    if (d->n_pool > 0) {
        f = d->pool[--d->n_pool];
    }
    SDL_UnlockMutex(d->mu);
    return f;
}

static void pool_release(MediaDecoder *d, AVFrame *f)
{
    if (!f) {
        return;
    }
    SDL_LockMutex(d->mu);
    if (d->n_pool < FRAME_QUEUE_CAP) {
        d->pool[d->n_pool++] = f;
        f = NULL;
    }
    SDL_UnlockMutex(d->mu);
    if (f) {
        av_frame_free(&f);
    }
}

static void queue_flush_locked(MediaDecoder *d)
{
    for (int i = 0; i < d->n_ready; i++) {
        if (d->n_pool < FRAME_QUEUE_CAP) {
            d->pool[d->n_pool++] = d->ready[i];
        } else {
            av_frame_free(&d->ready[i]);
        }
        d->ready[i] = NULL;
    }
    d->n_ready = 0;
}

static int queue_count(MediaDecoder *d)
{
    SDL_LockMutex(d->mu);
    int n = d->n_ready;
    SDL_UnlockMutex(d->mu);
    return n;
}

/* Prepares an output frame for the given format/size. */
static bool ensure_frame_buffer(AVFrame *f, int fmt, int w, int h)
{
    if (f->data[0] && f->format == fmt && f->width == w && f->height == h) {
        return true;
    }
    av_frame_unref(f);
    f->format = fmt;
    f->width = w;
    f->height = h;
    return av_frame_get_buffer(f, 32) >= 0;
}

/* ------------------------------------------------------------------------- */
/* Audio                                                                      */
/* ------------------------------------------------------------------------- */

static bool setup_audio(MediaDecoder *d)
{
    if (d->aidx < 0) {
        return false;
    }
    const AVCodec *codec = avcodec_find_decoder(d->astream_info->codecpar->codec_id);
    if (!codec) {
        SDL_Log("fafan: no audio decoder for stream in %s", d->fmt->url);
        return false;
    }
    d->actx = avcodec_alloc_context3(codec);
    if (!d->actx) {
        return false;
    }
    if (avcodec_parameters_to_context(d->actx, d->astream_info->codecpar) < 0 ||
        avcodec_open2(d->actx, codec, NULL) < 0) {
        SDL_Log("fafan: could not open audio decoder in %s", d->fmt->url);
        avcodec_free_context(&d->actx);
        return false;
    }

    AVChannelLayout in_layout;
    if (d->actx->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&in_layout, &d->actx->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, 2);
    }
    AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;

    int ret = swr_alloc_set_opts2(&d->swr,
                                  &out_layout, AV_SAMPLE_FMT_FLT, AUDIO_RATE,
                                  &in_layout, d->actx->sample_fmt, d->actx->sample_rate,
                                  0, NULL);
    av_channel_layout_uninit(&in_layout);
    if (ret < 0 || !d->swr || swr_init(d->swr) < 0) {
        SDL_Log("fafan: could not set up audio resampler in %s", d->fmt->url);
        swr_free(&d->swr);
        avcodec_free_context(&d->actx);
        return false;
    }
    return true;
}

static void handle_audio_frame(MediaDecoder *d, AVFrame *frame)
{
    if (!d->swr || !d->astream || !d->playing) {
        return;
    }

    double frame_start = pts_to_seconds(frame->pts, d->astream_info->time_base);
    if (frame_start < 0.0) {
        frame_start = d->audio_next;
    }
    int out_cap = swr_get_out_samples(d->swr, frame->nb_samples);
    if (out_cap <= 0) {
        return;
    }
    float *out = (float *)av_malloc_array((size_t)out_cap * AUDIO_CHANNELS, sizeof(float));
    if (!out) {
        return;
    }
    uint8_t *out_planes[1] = {(uint8_t *)out};
    int got = swr_convert(d->swr, out_planes, out_cap,
                          (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (got > 0) {
        double frame_dur = (double)got / AUDIO_RATE;
        /* Skip audio entirely before the current playback position. */
        if (frame_start + frame_dur >= d->clock - 0.05) {
            int queued = SDL_GetAudioStreamQueued(d->astream);
            int bytes = got * AUDIO_CHANNELS * (int)sizeof(float);
            if (queued < (int)(AUDIO_MAX_QUEUED_SECONDS * AUDIO_RATE * AUDIO_CHANNELS * sizeof(float))) {
                SDL_PutAudioStreamData(d->astream, out, bytes);
            }
        }
        d->audio_next = frame_start + frame_dur;
    }
    av_free(out);
}

static void flush_audio_decoder(MediaDecoder *d)
{
    if (!d->actx) {
        return;
    }
    avcodec_send_packet(d->actx, NULL);
    for (;;) {
        int ret = avcodec_receive_frame(d->actx, d->aframe);
        if (ret < 0) {
            break;
        }
        handle_audio_frame(d, d->aframe);
        av_frame_unref(d->aframe);
    }
}

/* ------------------------------------------------------------------------- */
/* Video                                                                      */
/* ------------------------------------------------------------------------- */

static void handle_video_frame(MediaDecoder *d, AVFrame *frame)
{
    double pts = pts_to_seconds(frame->pts, d->vstream->time_base);
    if (pts < 0.0) {
        pts = d->last_vpts + 1.0 / (d->fps > 0.0 ? d->fps : 30.0);
    }
    d->last_vpts = pts;

    /* After a seek, skip the frames between the keyframe and the target. */
    if (pts + 0.0005 < d->drop_until) {
        return;
    }

    AVFrame *out = pool_acquire(d);
    if (!out) {
        return;
    }
    if (!ensure_frame_buffer(out, d->out_fmt, d->out_w, d->out_h)) {
        pool_release(d, out);
        return;
    }

    sws_scale(d->sws, (const uint8_t *const *)frame->data, frame->linesize, 0,
              frame->height, out->data, out->linesize);
    out->pts = (int64_t)llround(pts * (double)AV_TIME_BASE);
    out->duration = 1;

    SDL_LockMutex(d->mu);
    if (!d->quit && d->n_ready < FRAME_QUEUE_CAP) {
        d->ready[d->n_ready++] = out;
        out = NULL;
    }
    SDL_UnlockMutex(d->mu);

    if (out) {
        pool_release(d, out);
    }
}

static void decode_video_packet(MediaDecoder *d, AVPacket *pkt)
{
    int ret = avcodec_send_packet(d->vctx, pkt);
    if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
        return;
    }
    for (;;) {
        ret = avcodec_receive_frame(d->vctx, d->vframe);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            break;
        }
        handle_video_frame(d, d->vframe);
        av_frame_unref(d->vframe);
    }
}

static void decode_audio_packet(MediaDecoder *d, AVPacket *pkt)
{
    if (!d->actx) {
        return;
    }
    int ret = avcodec_send_packet(d->actx, pkt);
    if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
        return;
    }
    for (;;) {
        ret = avcodec_receive_frame(d->actx, d->aframe);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            break;
        }
        handle_audio_frame(d, d->aframe);
        av_frame_unref(d->aframe);
    }
}

static void flush_video_decoder(MediaDecoder *d)
{
    avcodec_send_packet(d->vctx, NULL);
    for (;;) {
        int ret = avcodec_receive_frame(d->vctx, d->vframe);
        if (ret < 0) {
            break;
        }
        handle_video_frame(d, d->vframe);
        av_frame_unref(d->vframe);
    }
}

/* ------------------------------------------------------------------------- */
/* Worker                                                                     */
/* ------------------------------------------------------------------------- */

static bool open_video_decoder(MediaDecoder *d)
{
    const AVCodec *codec = avcodec_find_decoder(d->vstream->codecpar->codec_id);
    if (!codec) {
        fail_decoder(d, "no video decoder available", 0);
        return false;
    }
    d->vctx = avcodec_alloc_context3(codec);
    if (!d->vctx) {
        fail_decoder(d, "out of memory", 0);
        return false;
    }
    int ret = avcodec_parameters_to_context(d->vctx, d->vstream->codecpar);
    if (ret < 0) {
        fail_decoder(d, "could not copy video codec parameters", ret);
        return false;
    }
    d->vctx->pkt_timebase = d->vstream->time_base;
    /* Cap decoder threads so a board full of videos does not oversubscribe
       every CPU core. Two is plenty for reference-resolution playback. */
    d->vctx->thread_count = 2;
    ret = avcodec_open2(d->vctx, codec, NULL);
    if (ret < 0) {
        fail_decoder(d, "could not open video decoder", ret);
        return false;
    }

    if (d->vctx->width <= 0 || d->vctx->height <= 0) {
        fail_decoder(d, "video has invalid dimensions", 0);
        return false;
    }

    d->out_w = d->vctx->width;
    d->out_h = d->vctx->height;
    if (d->out_w > MAX_VIDEO_WIDTH) {
        d->out_h = (int)lround((double)d->out_h * (double)MAX_VIDEO_WIDTH / (double)d->out_w);
        d->out_w = MAX_VIDEO_WIDTH;
    }
    if (d->out_w < 2) {
        d->out_w = 2;
    }
    if (d->out_h < 2) {
        d->out_h = 2;
    }
    if (d->use_nv12) {
        d->out_w &= ~1;
        d->out_h &= ~1;
    }
    if (d->out_w <= 0 || d->out_h <= 0) {
        fail_decoder(d, "video has invalid display size", 0);
        return false;
    }
    d->out_fmt = d->use_nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_RGBA;

    d->sws = sws_getContext(d->vctx->width, d->vctx->height, d->vctx->pix_fmt,
                            d->out_w, d->out_h, d->out_fmt,
                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!d->sws) {
        fail_decoder(d, "could not create video scaler", 0);
        return false;
    }
    d->vframe = av_frame_alloc();
    if (!d->vframe) {
        fail_decoder(d, "out of memory", 0);
        return false;
    }
    d->fps = 30.0;
    AVRational rate = av_guess_frame_rate(d->fmt, d->vstream, NULL);
    if (rate.num > 0 && rate.den > 0) {
        double f = av_q2d(rate);
        if (f > 0.01 && f < 1000.0) {
            d->fps = f;
        }
    }
    d->drop_until = 0.0;
    d->last_vpts = -1.0;
    return true;
}

static bool setup_decoders(MediaDecoder *d)
{
    if (!open_video_decoder(d)) {
        return false;
    }
    d->audio_ok = setup_audio(d);
    d->pkt = av_packet_alloc();
    if (!d->pkt) {
        fail_decoder(d, "out of memory", 0);
        return false;
    }
    if (d->audio_ok) {
        d->aframe = av_frame_alloc();
        if (!d->aframe) {
            d->audio_ok = false;
        }
    }
    return true;
}

static void do_seek(MediaDecoder *d, double target)
{
    if (target < 0.0) {
        target = 0.0;
    }
    int64_t ts = (int64_t)llround(target * (double)AV_TIME_BASE);
    int ret = av_seek_frame(d->fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        avformat_seek_file(d->fmt, -1, INT64_MIN, ts, INT64_MAX, 0);
    }
    if (d->vctx) {
        avcodec_flush_buffers(d->vctx);
    }
    if (d->actx) {
        avcodec_flush_buffers(d->actx);
    }
    SDL_LockMutex(d->mu);
    queue_flush_locked(d);
    d->seek_target = target;
    SDL_UnlockMutex(d->mu);
    if (d->astream) {
        SDL_ClearAudioStream(d->astream);
    }
    d->drop_until = target - 0.5 / (d->fps > 0.0 ? d->fps : 30.0);
    if (d->drop_until < 0.0) {
        d->drop_until = 0.0;
    }
    d->last_vpts = target - 1.0 / (d->fps > 0.0 ? d->fps : 30.0);
    d->audio_next = target;
    d->eof = false;
    d->flushing = false;
}

static int decoder_thread_main(void *userdata)
{
    MediaDecoder *d = (MediaDecoder *)userdata;

    if (!setup_decoders(d)) {
        return 1;
    }

    d->handled_gen = 0;
    bool first = true;

    for (;;) {
        double clock;
        bool playing;
        uint64_t gen;
        bool quit;

        SDL_LockMutex(d->mu);
        quit = d->quit;
        gen = d->seek_gen;
        clock = d->clock;
        playing = d->playing;
        SDL_UnlockMutex(d->mu);

        if (quit) {
            break;
        }

        if (first || gen != d->handled_gen) {
            double target;
            SDL_LockMutex(d->mu);
            target = d->seek_target;
            SDL_UnlockMutex(d->mu);
            do_seek(d, target);
            d->handled_gen = gen;
            first = false;
            continue;
        }

        int ready = queue_count(d);
        if (d->eof) {
            SDL_DelayNS(15 * SDL_NS_PER_MS);
            continue;
        }
        if (ready >= FRAME_QUEUE_CAP - 1) {
            SDL_DelayNS((playing ? 4 : 15) * SDL_NS_PER_MS);
            continue;
        }

        double lead = playing ? 0.65 : 0.04;
        if (d->last_vpts >= clock + lead) {
            SDL_DelayNS((playing ? 4 : 15) * SDL_NS_PER_MS);
            continue;
        }

        int ret = av_read_frame(d->fmt, d->pkt);
        if (ret < 0) {
            if (ready >= 2) {
                SDL_DelayNS(6 * SDL_NS_PER_MS);
                continue;
            }
            flush_video_decoder(d);
            flush_audio_decoder(d);
            d->eof = true;
            continue;
        }

        if (d->pkt->stream_index == d->vidx) {
            decode_video_packet(d, d->pkt);
        } else if (d->audio_ok && d->pkt->stream_index == d->aidx && playing) {
            decode_audio_packet(d, d->pkt);
        }
        av_packet_unref(d->pkt);
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Public API                                                                 */
/* ------------------------------------------------------------------------- */

static void choose_display_size(MediaItem *m)
{
    float max_side = 560.0f;
    double aspect = m->aspect > 0.01 ? m->aspect : 16.0 / 9.0;

    if (aspect >= 1.0) {
        m->base_w = (float)fmin((double)m->src_w, (double)max_side);
        if (m->base_w < 80.0f) {
            m->base_w = 80.0f;
        }
        m->base_h = (float)(m->base_w / aspect);
    } else {
        m->base_h = (float)fmin((double)m->src_h, (double)max_side);
        if (m->base_h < 80.0f) {
            m->base_h = 80.0f;
        }
        m->base_w = (float)(m->base_h * aspect);
    }
    if (m->base_h > max_side) {
        m->base_h = max_side;
        m->base_w = (float)(m->base_h * aspect);
    }
    m->scale = 1.0f;
    m->w = m->base_w;
    m->h = m->base_h;
}

static bool probe_streams(MediaItem *m, AVFormatContext *fmt, int *out_vidx, int *out_aidx)
{
    int vidx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (vidx < 0) {
        return false;
    }
    int aidx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    AVStream *vst = fmt->streams[vidx];

    m->src_w = vst->codecpar->width;
    m->src_h = vst->codecpar->height;
    if (m->src_w <= 0 || m->src_h <= 0) {
        return false;
    }

    AVRational sar = av_guess_sample_aspect_ratio(fmt, vst, NULL);
    double display_w = (double)m->src_w;
    if (sar.num > 0 && sar.den > 0) {
        display_w *= (double)sar.num / (double)sar.den;
    }
    m->aspect = display_w / (double)m->src_h;
    if (!fafan_isfinite(m->aspect) || m->aspect <= 0.0) {
        m->aspect = (double)m->src_w / (double)m->src_h;
    }

    AVRational tb = vst->time_base;
    double duration = -1.0;
    if (vst->duration != AV_NOPTS_VALUE && vst->duration > 0) {
        duration = (double)vst->duration * av_q2d(tb);
    }
    if (duration <= 0.0 && fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
        duration = (double)fmt->duration / (double)AV_TIME_BASE;
    }
    m->duration = duration > 0.0 ? duration : 0.0;

    AVRational rate = av_guess_frame_rate(fmt, vst, NULL);
    double fps = (rate.num > 0 && rate.den > 0) ? av_q2d(rate) : 0.0;
    if (!(fps > 0.01) || fps > 1000.0) {
        rate = vst->avg_frame_rate;
        fps = (rate.num > 0 && rate.den > 0) ? av_q2d(rate) : 30.0;
    }
    if (!(fps > 0.01) || fps > 1000.0) {
        fps = 30.0;
    }
    m->fps = fps;
    m->has_audio = aidx >= 0;

    const char *fmt_name = fmt->iformat && fmt->iformat->name ? fmt->iformat->name : "";
    bool pipe_demuxer = strstr(fmt_name, "image2") != NULL ||
                        (strlen(fmt_name) > 5 &&
                         strcmp(fmt_name + strlen(fmt_name) - 5, "_pipe") == 0);
    bool single_frame = vst->nb_frames == 1 && m->duration < 0.2;
    m->is_video = !(pipe_demuxer || (single_frame && aidx < 0));

    /* Animated gifs look nicer looping by default. */
    if (m->is_video && strstr(fmt_name, "gif")) {
        m->loop = true;
    }

    *out_vidx = vidx;
    *out_aidx = aidx;
    return true;
}

static bool decode_still_image(MediaItem *m, AVFormatContext *fmt, int vidx,
                               char *err, int errlen)
{
    AVStream *st = fmt->streams[vidx];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) {
        snprintf(err, errlen, "no decoder for image");
        return false;
    }
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    SDL_Texture *texture = NULL;
    uint8_t *rgba = NULL;
    uint8_t *planes[4] = {0};
    int linesize[4] = {0};
    SwsContext *sws = NULL;
    bool ok = false;

    if (!ctx || !pkt || !frame) {
        snprintf(err, errlen, "out of memory");
        goto done;
    }
    if (avcodec_parameters_to_context(ctx, st->codecpar) < 0 ||
        avcodec_open2(ctx, codec, NULL) < 0) {
        snprintf(err, errlen, "could not open image decoder");
        goto done;
    }
    ctx->pkt_timebase = st->time_base;

    bool got_frame = false;
    while (!got_frame && av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index == vidx) {
            if (avcodec_send_packet(ctx, pkt) >= 0) {
                int r = avcodec_receive_frame(ctx, frame);
                if (r >= 0) {
                    got_frame = true;
                }
            }
        }
        av_packet_unref(pkt);
    }
    if (!got_frame) {
        avcodec_send_packet(ctx, NULL);
        if (avcodec_receive_frame(ctx, frame) >= 0) {
            got_frame = true;
        }
    }
    if (!got_frame) {
        snprintf(err, errlen, "could not decode image");
        goto done;
    }

    int src_w = frame->width;
    int src_h = frame->height;
    if (src_w <= 0 || src_h <= 0) {
        snprintf(err, errlen, "image has invalid dimensions");
        goto done;
    }
    int max_side = MAX_IMAGE_SIDE;
    Sint64 renderer_max = SDL_GetNumberProperty(SDL_GetRendererProperties(m->renderer),
                                                SDL_PROP_RENDERER_MAX_TEXTURE_SIZE_NUMBER,
                                                MAX_IMAGE_SIDE);
    if (renderer_max > 0 && renderer_max < max_side) {
        max_side = (int)renderer_max;
    }
    int out_w = src_w;
    int out_h = src_h;
    if (out_w > max_side || out_h > max_side) {
        double scale = fmin((double)max_side / (double)out_w, (double)max_side / (double)out_h);
        out_w = (int)lround((double)out_w * scale);
        out_h = (int)lround((double)out_h * scale);
    }

    int buf_size = av_image_alloc(planes, linesize, out_w, out_h, AV_PIX_FMT_RGBA, 32);
    if (buf_size < 0) {
        snprintf(err, errlen, "out of memory for image");
        goto done;
    }
    rgba = planes[0];
    sws = sws_getContext(src_w, src_h, ctx->pix_fmt, out_w, out_h, AV_PIX_FMT_RGBA,
                         SWS_BILINEAR, NULL, NULL, NULL);
    if (!sws) {
        snprintf(err, errlen, "could not scale image");
        goto done;
    }
    sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, src_h,
              planes, linesize);

    texture = SDL_CreateTexture(m->renderer, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING, out_w, out_h);
    if (!texture) {
        snprintf(err, errlen, "could not create texture: %s", SDL_GetError());
        goto done;
    }
    if (!SDL_UpdateTexture(texture, NULL, rgba, linesize[0])) {
        snprintf(err, errlen, "could not upload image: %s", SDL_GetError());
        SDL_DestroyTexture(texture);
        texture = NULL;
        goto done;
    }
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);

    m->src_w = src_w;
    m->src_h = src_h;
    m->texture = texture;
    m->tex_w = out_w;
    m->tex_h = out_h;
    m->tex_ready = true;
    m->shown_time = 0.0;
    texture = NULL;
    ok = true;

done:
    if (planes[0]) {
        av_freep(&planes[0]);
    }
    if (sws) {
        sws_freeContext(sws);
    }
    if (frame) {
        av_frame_free(&frame);
    }
    if (pkt) {
        av_packet_free(&pkt);
    }
    if (ctx) {
        avcodec_free_context(&ctx);
    }
    if (texture) {
        SDL_DestroyTexture(texture);
    }
    return ok;
}

MediaItem *media_open(const char *path, SDL_Renderer *renderer,
                      SDL_AudioDeviceID audio_device,
                      char *err, int errlen)
{
    static bool log_initialized = false;
    if (!log_initialized) {
        av_log_set_level(AV_LOG_ERROR);
        log_initialized = true;
    }
    if (err && errlen > 0) {
        err[0] = '\0';
    }
    if (!path || !renderer) {
        if (err) {
            snprintf(err, errlen, "invalid arguments");
        }
        return NULL;
    }

    AVFormatContext *fmt = NULL;
    int ret = avformat_open_input(&fmt, path, NULL, NULL);
    if (ret < 0) {
        char avbuf[160] = {0};
        av_strerror(ret, avbuf, sizeof(avbuf));
        if (err) {
            snprintf(err, errlen, "cannot open file: %s", avbuf);
        }
        return NULL;
    }
    ret = avformat_find_stream_info(fmt, NULL);
    if (ret < 0) {
        if (err) {
            snprintf(err, errlen, "cannot read stream information");
        }
        avformat_close_input(&fmt);
        return NULL;
    }

    MediaItem *m = (MediaItem *)SDL_calloc(1, sizeof(MediaItem));
    if (!m) {
        if (err) {
            snprintf(err, errlen, "out of memory");
        }
        avformat_close_input(&fmt);
        return NULL;
    }
    m->path = SDL_strdup(path);
    m->name = SDL_strdup(fafan_basename(path));
    if (!m->path || !m->name) {
        if (err) {
            snprintf(err, errlen, "out of memory");
        }
        SDL_free(m->path);
        SDL_free(m->name);
        SDL_free(m);
        avformat_close_input(&fmt);
        return NULL;
    }
    fafan_ascii_sanitize(m->name);
    m->renderer = renderer;
    m->scale = 1.0f;

    int vidx = -1;
    int aidx = -1;
    if (!probe_streams(m, fmt, &vidx, &aidx)) {
        if (err) {
            snprintf(err, errlen, "no playable video stream found");
        }
        SDL_free(m->path);
        SDL_free(m->name);
        SDL_free(m);
        avformat_close_input(&fmt);
        return NULL;
    }
    choose_display_size(m);

    if (!m->is_video) {
        bool ok = decode_still_image(m, fmt, vidx, err, errlen);
        avformat_close_input(&fmt);
        if (!ok) {
            SDL_DestroyTexture(m->texture);
            SDL_free(m->path);
            SDL_free(m->name);
            SDL_free(m);
            return NULL;
        }
        m->duration = 0.0;
        m->has_audio = false;
        return m;
    }

    MediaDecoder *d = (MediaDecoder *)SDL_calloc(1, sizeof(MediaDecoder));
    if (!d) {
        if (err) {
            snprintf(err, errlen, "out of memory");
        }
        SDL_free(m->path);
        SDL_free(m->name);
        SDL_free(m);
        avformat_close_input(&fmt);
        return NULL;
    }
    d->mu = SDL_CreateMutex();
    if (!d->mu) {
        if (err) {
            snprintf(err, errlen, "could not create mutex");
        }
        SDL_free(d);
        SDL_free(m->path);
        SDL_free(m->name);
        SDL_free(m);
        avformat_close_input(&fmt);
        return NULL;
    }
    d->fmt = fmt;
    d->vidx = vidx;
    d->aidx = aidx;
    d->vstream = fmt->streams[vidx];
    d->astream_info = aidx >= 0 ? fmt->streams[aidx] : NULL;
    d->fps = m->fps;
    d->use_nv12 = media_nv12_supported(renderer) && !SDL_getenv("FAFAN_NO_NV12");
    d->n_ready = 0;

    for (int i = 0; i < FRAME_QUEUE_CAP; i++) {
        AVFrame *f = av_frame_alloc();
        if (!f) {
            break;
        }
        d->pool[d->n_pool++] = f;
    }
    if (d->n_pool == 0) {
        if (err) {
            snprintf(err, errlen, "out of memory for video frames");
        }
        media_close(m);
        return NULL;
    }

    if (audio_device != 0 && m->has_audio) {
        SDL_AudioSpec spec = {SDL_AUDIO_F32, AUDIO_CHANNELS, AUDIO_RATE};
        d->astream = SDL_CreateAudioStream(&spec, &spec);
        if (d->astream) {
            if (!SDL_BindAudioStream(audio_device, d->astream)) {
                SDL_Log("fafan: could not bind audio stream: %s", SDL_GetError());
                SDL_DestroyAudioStream(d->astream);
                d->astream = NULL;
            }
        }
    }
    if (!d->astream) {
        m->has_audio = false;
    }
    if (d->astream) {
        SDL_SetAudioStreamGain(d->astream, m->muted ? 0.0f : 1.0f);
    }

    m->dec = d;
    m->tick_ns = SDL_GetTicksNS();
    d->clock = 0.0;
    d->playing = false;
    d->seek_gen = 0;
    d->seek_target = 0.0;
    d->thread = SDL_CreateThread(decoder_thread_main, "fafan-decode", d);
    if (!d->thread) {
        if (err) {
            snprintf(err, errlen, "could not start decoder thread: %s", SDL_GetError());
        }
        media_close(m);
        return NULL;
    }
    return m;
}

void media_pump(MediaItem *m)
{
    if (!m || !m->dec) {
        return;
    }
    MediaDecoder *d = m->dec;

    SDL_LockMutex(d->mu);
    d->clock = m->time;
    d->playing = m->playing;
    if (d->failed) {
        m->decode_failed = true;
        fafan_strlcpy(m->error, d->err, sizeof(m->error));
    }
    int n = d->n_ready;
    if (n == 0) {
        SDL_UnlockMutex(d->mu);
        return;
    }

    /* Discard frames that are far away from the current time. */
    double t = m->time;
    double lo = m->playing ? t - 0.35 : t - 1.0;
    double hi = m->playing ? t + 1.6 : t + 1.0;
    int best = -1;
    double best_pts = -1e30;

    for (int i = 0; i < n; i++) {
        AVFrame *f = d->ready[i];
        double pts = (double)f->pts / (double)AV_TIME_BASE;
        if (pts < lo || pts > hi) {
            if (d->n_pool < FRAME_QUEUE_CAP) {
                d->pool[d->n_pool++] = f;
            } else {
                av_frame_free(&f);
            }
            d->ready[i] = NULL;
            continue;
        }
        if (pts <= t + 0.002 && pts > best_pts) {
            best_pts = pts;
            best = i;
        }
    }

    /* Compact the queue. */
    int w = 0;
    for (int i = 0; i < n; i++) {
        if (d->ready[i]) {
            d->ready[w++] = d->ready[i];
        }
    }
    /* Recompute indices after compaction. */
    int picked = -1;
    double picked_pts = 0.0;
    if (best >= 0) {
        /* Find the same frame again (it may have moved). */
        for (int i = 0; i < w; i++) {
            double pts = (double)d->ready[i]->pts / (double)AV_TIME_BASE;
            if (fabs(pts - best_pts) < 1e-9) {
                picked = i;
                picked_pts = pts;
                break;
            }
        }
    } else if (!m->playing && w > 0) {
        picked = 0;
        picked_pts = (double)d->ready[0]->pts / (double)AV_TIME_BASE;
        for (int i = 1; i < w; i++) {
            double pts = (double)d->ready[i]->pts / (double)AV_TIME_BASE;
            if (pts < picked_pts) {
                picked = i;
                picked_pts = pts;
            }
        }
    }
    if (picked < 0) {
        d->n_ready = w;
        SDL_UnlockMutex(d->mu);
        return;
    }

    AVFrame *chosen = d->ready[picked];
    d->ready[picked] = d->ready[w - 1];
    d->n_ready = w - 1;
    SDL_UnlockMutex(d->mu);

    bool uploaded = false;
    if (!m->texture) {
        SDL_PixelFormat sdlfmt = (d->out_fmt == AV_PIX_FMT_NV12)
                                     ? SDL_PIXELFORMAT_NV12
                                     : SDL_PIXELFORMAT_RGBA32;
        m->texture = SDL_CreateTexture(m->renderer, sdlfmt, SDL_TEXTUREACCESS_STREAMING,
                                       chosen->width, chosen->height);
        if (!m->texture) {
            m->decode_failed = true;
            fafan_strlcpy(m->error, SDL_GetError(), sizeof(m->error));
        } else {
            m->tex_w = chosen->width;
            m->tex_h = chosen->height;
            SDL_SetTextureScaleMode(m->texture, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(m->texture, SDL_BLENDMODE_NONE);
        }
    }
    if (m->texture && m->tex_w == chosen->width && m->tex_h == chosen->height) {
        if (d->out_fmt == AV_PIX_FMT_NV12) {
            uploaded = SDL_UpdateNVTexture(m->texture, NULL,
                                           chosen->data[0], chosen->linesize[0],
                                           chosen->data[1], chosen->linesize[1]);
        } else {
            uploaded = SDL_UpdateTexture(m->texture, NULL, chosen->data[0],
                                         chosen->linesize[0]);
        }
        if (!uploaded) {
            m->decode_failed = true;
            fafan_strlcpy(m->error, SDL_GetError(), sizeof(m->error));
        }
    }
    if (uploaded) {
        m->tex_ready = true;
        m->shown_time = picked_pts;
    }

    pool_release(d, chosen);
}

void media_request_seek(MediaItem *m, double seconds)
{
    if (!m || !m->dec) {
        return;
    }
    if (!fafan_isfinite(seconds) || seconds < 0.0) {
        seconds = 0.0;
    }
    MediaDecoder *d = m->dec;
    SDL_LockMutex(d->mu);
    d->seek_target = seconds;
    d->seek_gen++;
    d->clock = seconds;
    queue_flush_locked(d);
    SDL_UnlockMutex(d->mu);
    if (d->astream) {
        SDL_ClearAudioStream(d->astream);
    }
}

void media_playback_changed(MediaItem *m, bool playing)
{
    if (!m || !m->dec) {
        return;
    }
    MediaDecoder *d = m->dec;
    SDL_LockMutex(d->mu);
    d->playing = playing;
    d->clock = m->time;
    SDL_UnlockMutex(d->mu);
    if (playing) {
        media_request_seek(m, m->time);
    } else if (d->astream) {
        SDL_ClearAudioStream(d->astream);
    }
}

void media_apply_mute(MediaItem *m)
{
    if (!m || !m->dec || !m->dec->astream) {
        return;
    }
    SDL_SetAudioStreamGain(m->dec->astream, m->muted ? 0.0f : 1.0f);
}

double media_audio_queued_seconds(const MediaItem *m)
{
    if (!m || !m->dec || !m->dec->astream) {
        return 0.0;
    }
    int bytes = SDL_GetAudioStreamQueued(m->dec->astream);
    if (bytes <= 0) {
        return 0.0;
    }
    return (double)bytes / (double)(AUDIO_RATE * AUDIO_CHANNELS * (int)sizeof(float));
}

void media_close(MediaItem *m)
{
    if (!m) {
        return;
    }
    MediaDecoder *d = m->dec;
    if (d) {
        if (d->thread) {
            SDL_LockMutex(d->mu);
            d->quit = true;
            SDL_UnlockMutex(d->mu);
            SDL_WaitThread(d->thread, NULL);
            d->thread = NULL;
        }
        if (d->astream) {
            SDL_DestroyAudioStream(d->astream);
            d->astream = NULL;
        }
        if (d->sws) {
            sws_freeContext(d->sws);
            d->sws = NULL;
        }
        if (d->swr) {
            swr_free(&d->swr);
        }
        if (d->vctx) {
            avcodec_free_context(&d->vctx);
        }
        if (d->actx) {
            avcodec_free_context(&d->actx);
        }
        if (d->vframe) {
            av_frame_free(&d->vframe);
        }
        if (d->aframe) {
            av_frame_free(&d->aframe);
        }
        if (d->pkt) {
            av_packet_free(&d->pkt);
        }
        for (int i = 0; i < d->n_ready; i++) {
            av_frame_free(&d->ready[i]);
        }
        for (int i = 0; i < d->n_pool; i++) {
            av_frame_free(&d->pool[i]);
        }
        if (d->fmt) {
            avformat_close_input(&d->fmt);
        }
        SDL_DestroyMutex(d->mu);
        SDL_free(d);
        m->dec = NULL;
    }
    if (m->texture) {
        SDL_DestroyTexture(m->texture);
        m->texture = NULL;
    }
    SDL_free(m->path);
    SDL_free(m->name);
    SDL_free(m);
}
