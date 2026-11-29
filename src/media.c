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
#include <stdlib.h>
#include <string.h>

#define FRAME_QUEUE_CAP 6
#define MAX_VIDEO_WIDTH 1920
#define MAX_IMAGE_SIDE 4096
#define AUDIO_RATE 48000
#define AUDIO_CHANNELS 2
#define AUDIO_MAX_QUEUED_SECONDS 1.0

/* Decoded-frame cache used for scrubbing. Frames are converted at display
   resolution and kept as AVFrame references, so a cache hit costs no decode
   and no scaling. The byte budget is per clip; FAFAN_FRAME_CACHE_MB=0 turns
   it off. */
#define CACHE_MAX_FRAMES 120
#define CACHE_DEFAULT_MB 96
#define CACHE_MAX_MB 4096

/* While dragging the scrub bar we decode at most this long per request so the
   worker stays responsive to newer cursor positions. */
#define PREVIEW_DECODE_MS 24

/* A cached preview may be shown when it is within this many seconds of the
   requested time. Exact seeks use a much tighter (half-frame) tolerance. */
#define PREVIEW_CACHE_TOLERANCE 0.75

/* If the requested time is just ahead of the decoder, keep decoding forward
   instead of seeking back to a keyframe. */
#define SEEK_CONTINUE_WINDOW 2.0

typedef struct AudioWorker AudioWorker;

struct MediaDecoder {
    SDL_Thread *thread;
    SDL_Mutex *mu;
    bool quit;

    /* Shared request state, guarded by mu. */
    uint64_t seek_gen;
    double seek_target;
    bool seek_preview;
    double clock;
    bool playing;
    SDL_AudioStream *astream;
    SDL_AtomicInt audio_bound;

    /* Shared frame pool / ready queue, guarded by mu. */
    AVFrame *ready[FRAME_QUEUE_CAP];
    int n_ready;
    AVFrame *pool[FRAME_QUEUE_CAP];
    int n_pool;

    /* Video worker-only decode state. */
    AVFormatContext *fmt;
    AVCodecContext *vctx;
    int vidx;
    AVStream *vstream;
    struct SwsContext *sws;
    AVFrame *vframe;
    AVPacket *pkt;
    int out_w;
    int out_h;
    int out_fmt; /* AVPixelFormat */
    double fps;
    double drop_until;
    double last_vpts;
    bool eof;
    bool flushing;
    bool failed;
    char err[192];
    bool use_nv12;
    uint64_t handled_gen;

    /* Decoded-frame cache. Worker thread only. */
    AVFrame *cache[CACHE_MAX_FRAMES];
    double cache_pts[CACHE_MAX_FRAMES];
    size_t cache_size[CACHE_MAX_FRAMES];
    uint64_t cache_stamp[CACHE_MAX_FRAMES];
    int n_cache;
    size_t cache_bytes;
    size_t cache_limit_bytes;
    uint64_t cache_clock;

    /* Scrub request pacing. Worker thread only. */
    bool seek_satisfied;
    uint64_t preview_deadline_ns;

    /* Separate audio demuxer/decoder. Audio files are often stored in chunks
       rather than interleaved with video; decoding it in its own thread keeps
       the SDL queue filled no matter how the video worker is doing. */
    AudioWorker *audio;
    char *path;
};

struct AudioWorker {
    MediaDecoder *d;
    SDL_Thread *thread;
    AVFormatContext *fmt;
    AVCodecContext *ctx;
    SwrContext *swr;
    AVFrame *frame;
    AVPacket *pkt;
    AVStream *stream;
    int aidx;
    double next_pts;
    double drop_until;
    bool eof;
    bool failed;
    bool was_bound;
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

/* d->mu must be held. */
static void recycle_frame_locked(MediaDecoder *d, AVFrame *f)
{
    if (!f) {
        return;
    }
    if (d->n_pool < FRAME_QUEUE_CAP) {
        d->pool[d->n_pool++] = f;
    } else {
        av_frame_free(&f);
    }
}

static void queue_flush_locked(MediaDecoder *d)
{
    for (int i = 0; i < d->n_ready; i++) {
        recycle_frame_locked(d, d->ready[i]);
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

/* ------------------------------------------------------------------------- */
/* Decoded-frame cache                                                        */
/* ------------------------------------------------------------------------- */

static size_t frame_storage_bytes(const MediaDecoder *d)
{
    size_t pixels = (size_t)d->out_w * (size_t)d->out_h;
    if (pixels == 0) {
        return 0;
    }
    return d->out_fmt == AV_PIX_FMT_NV12 ? pixels + pixels / 2 : pixels * 4;
}

static void cache_clear(MediaDecoder *d)
{
    for (int i = 0; i < d->n_cache; i++) {
        av_frame_free(&d->cache[i]);
    }
    d->n_cache = 0;
    d->cache_bytes = 0;
    d->cache_clock = 0;
}

static void cache_evict_lru(MediaDecoder *d)
{
    int lru = -1;
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < d->n_cache; i++) {
        if (d->cache_stamp[i] < oldest) {
            oldest = d->cache_stamp[i];
            lru = i;
        }
    }
    if (lru < 0) {
        return;
    }
    d->cache_bytes -= d->cache_size[lru];
    av_frame_free(&d->cache[lru]);
    d->n_cache--;
    if (lru != d->n_cache) {
        d->cache[lru] = d->cache[d->n_cache];
        d->cache_pts[lru] = d->cache_pts[d->n_cache];
        d->cache_size[lru] = d->cache_size[d->n_cache];
        d->cache_stamp[lru] = d->cache_stamp[d->n_cache];
    }
    d->cache[d->n_cache] = NULL;
}

static AVFrame *cache_lookup(MediaDecoder *d, double t, double tolerance,
                             double *pts_out)
{
    int best = -1;
    double best_diff = tolerance;
    for (int i = 0; i < d->n_cache; i++) {
        double diff = fabs(d->cache_pts[i] - t);
        if (diff <= best_diff) {
            best_diff = diff;
            best = i;
        }
    }
    if (best < 0) {
        return NULL;
    }
    d->cache_stamp[best] = ++d->cache_clock;
    if (pts_out) {
        *pts_out = d->cache_pts[best];
    }
    return d->cache[best];
}

static void cache_store(MediaDecoder *d, const AVFrame *f)
{
    if (d->cache_limit_bytes == 0 || !f || d->out_w <= 0 || d->out_h <= 0) {
        return;
    }
    double pts = (double)f->pts / (double)AV_TIME_BASE;
    for (int i = 0; i < d->n_cache; i++) {
        if (fabs(d->cache_pts[i] - pts) < 1e-6) {
            d->cache_stamp[i] = ++d->cache_clock;
            return;
        }
    }

    size_t bytes = frame_storage_bytes(d);
    if (bytes == 0 || bytes > d->cache_limit_bytes) {
        return;
    }
    while (d->n_cache >= CACHE_MAX_FRAMES ||
           d->cache_bytes + bytes > d->cache_limit_bytes) {
        if (d->n_cache == 0) {
            return;
        }
        cache_evict_lru(d);
    }

    AVFrame *copy = av_frame_alloc();
    if (!copy) {
        return;
    }
    if (av_frame_ref(copy, (AVFrame *)f) < 0) {
        av_frame_free(&copy);
        return;
    }
    int i = d->n_cache++;
    d->cache[i] = copy;
    d->cache_pts[i] = pts;
    d->cache_size[i] = bytes;
    d->cache_stamp[i] = ++d->cache_clock;
    d->cache_bytes += bytes;
}

/* Clears the ready queue and makes the closest cached frame available to
   media_pump(). Returns false when nothing is cached near the target. */
static bool enqueue_cached(MediaDecoder *d, double target, double tolerance,
                           double *pts_out)
{
    double pts = 0.0;
    AVFrame *cached = cache_lookup(d, target, tolerance, &pts);
    if (!cached) {
        return false;
    }
    AVFrame *ref = av_frame_alloc();
    if (!ref) {
        return false;
    }
    if (av_frame_ref(ref, cached) < 0) {
        av_frame_free(&ref);
        return false;
    }

    SDL_LockMutex(d->mu);
    queue_flush_locked(d);
    if (!d->quit && d->n_ready < FRAME_QUEUE_CAP) {
        d->ready[d->n_ready++] = ref;
        ref = NULL;
    }
    SDL_UnlockMutex(d->mu);
    if (ref) {
        av_frame_free(&ref);
    }
    if (pts_out) {
        *pts_out = pts;
    }
    return true;
}

/* Prepares an output frame for the given format/size. A frame that is still
   referenced by the scrub cache must not be written again, so only reuse a
   buffer that is exclusively owned by the pool. */
static bool ensure_frame_buffer(AVFrame *f, int fmt, int w, int h)
{
    if (f->data[0] && f->format == fmt && f->width == w && f->height == h &&
        av_frame_is_writable(f)) {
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

static bool aw_setup(AudioWorker *aw)
{
    MediaDecoder *d = aw->d;
    int ret = avformat_open_input(&aw->fmt, d->path, NULL, NULL);
    if (ret < 0) {
        SDL_Log("fafan: could not reopen audio in %s", d->path ? d->path : "?");
        return false;
    }
    if (avformat_find_stream_info(aw->fmt, NULL) < 0) {
        SDL_Log("fafan: could not read audio stream info in %s",
                d->path ? d->path : "?");
        return false;
    }
    int aidx = av_find_best_stream(aw->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (aidx < 0) {
        return false;
    }
    aw->aidx = aidx;
    aw->stream = aw->fmt->streams[aidx];
    const AVCodec *codec = avcodec_find_decoder(aw->stream->codecpar->codec_id);
    if (!codec) {
        SDL_Log("fafan: no audio decoder in %s", d->path ? d->path : "?");
        return false;
    }
    aw->ctx = avcodec_alloc_context3(codec);
    if (!aw->ctx) {
        return false;
    }
    if (avcodec_parameters_to_context(aw->ctx, aw->stream->codecpar) < 0 ||
        avcodec_open2(aw->ctx, codec, NULL) < 0) {
        SDL_Log("fafan: could not open audio decoder in %s", d->path ? d->path : "?");
        return false;
    }
    aw->ctx->pkt_timebase = aw->stream->time_base;

    AVChannelLayout in_layout;
    if (aw->ctx->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&in_layout, &aw->ctx->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, 2);
    }
    AVChannelLayout out_layout = AV_CHANNEL_LAYOUT_STEREO;

    ret = swr_alloc_set_opts2(&aw->swr, &out_layout, AV_SAMPLE_FMT_FLT, AUDIO_RATE,
                              &in_layout, aw->ctx->sample_fmt, aw->ctx->sample_rate, 0,
                              NULL);
    av_channel_layout_uninit(&in_layout);
    if (ret < 0 || !aw->swr || swr_init(aw->swr) < 0) {
        SDL_Log("fafan: could not set up audio resampler in %s",
                d->path ? d->path : "?");
        return false;
    }
    aw->frame = av_frame_alloc();
    aw->pkt = av_packet_alloc();
    if (!aw->frame || !aw->pkt) {
        return false;
    }
    return true;
}

static void aw_handle_frame(AudioWorker *aw, AVFrame *frame)
{
    MediaDecoder *d = aw->d;
    if (!aw->swr || !d->astream || !SDL_GetAtomicInt(&d->audio_bound)) {
        return;
    }

    SDL_LockMutex(d->mu);
    bool playing = d->playing;
    double clock = d->clock;
    SDL_UnlockMutex(d->mu);
    if (!playing) {
        return;
    }

    double frame_start = pts_to_seconds(frame->pts, aw->stream->time_base);
    if (frame_start < 0.0) {
        frame_start = aw->next_pts;
    }
    int out_cap = swr_get_out_samples(aw->swr, frame->nb_samples);
    if (out_cap <= 0) {
        return;
    }
    float *out = (float *)av_malloc_array((size_t)out_cap * AUDIO_CHANNELS, sizeof(float));
    if (!out) {
        return;
    }
    uint8_t *out_planes[1] = {(uint8_t *)out};
    int got = swr_convert(aw->swr, out_planes, out_cap,
                          (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (got > 0) {
        double frame_dur = (double)got / AUDIO_RATE;
        double frame_end = frame_start + frame_dur;
        /* Drop the pre-roll after a seek, and catch up if this worker fell
           behind the clock. Being ahead is fine; the queue absorbs it. */
        if (frame_end >= aw->drop_until && frame_end >= clock - 0.25) {
            int bytes = got * AUDIO_CHANNELS * (int)sizeof(float);
            SDL_PutAudioStreamData(d->astream, out, bytes);
        }
        aw->next_pts = frame_end;
    }
    av_free(out);
}

static void aw_decode_packet(AudioWorker *aw, AVPacket *pkt)
{
    int ret = avcodec_send_packet(aw->ctx, pkt);
    if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_EOF) {
        return;
    }
    for (;;) {
        ret = avcodec_receive_frame(aw->ctx, aw->frame);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            break;
        }
        aw_handle_frame(aw, aw->frame);
        av_frame_unref(aw->frame);
    }
}

static void aw_flush_decoder(AudioWorker *aw)
{
    if (!aw->ctx) {
        return;
    }
    avcodec_send_packet(aw->ctx, NULL);
    for (;;) {
        int ret = avcodec_receive_frame(aw->ctx, aw->frame);
        if (ret < 0) {
            break;
        }
        aw_handle_frame(aw, aw->frame);
        av_frame_unref(aw->frame);
    }
}

static void aw_seek(AudioWorker *aw, double target)
{
    if (target < 0.0) {
        target = 0.0;
    }
    int64_t ts = (int64_t)llround(target * (double)AV_TIME_BASE);
    int ret = av_seek_frame(aw->fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        avformat_seek_file(aw->fmt, -1, INT64_MIN, ts, INT64_MAX, 0);
    }
    if (aw->ctx) {
        avcodec_flush_buffers(aw->ctx);
    }
    aw->next_pts = target;
    aw->drop_until = target - 0.05;
    aw->eof = false;
    if (aw->d->astream) {
        SDL_ClearAudioStream(aw->d->astream);
    }
}

static int audio_thread_main(void *userdata)
{
    AudioWorker *aw = (AudioWorker *)userdata;
    MediaDecoder *d = aw->d;
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);

    if (!aw_setup(aw)) {
        aw->failed = true;
        return 1;
    }

    bool first = true;
    aw->was_bound = SDL_GetAtomicInt(&d->audio_bound) != 0;

    for (;;) {
        SDL_LockMutex(d->mu);
        bool quit = d->quit;
        uint64_t gen = d->seek_gen;
        double target = d->seek_target;
        double clock = d->clock;
        bool playing = d->playing;
        SDL_UnlockMutex(d->mu);

        if (quit) {
            break;
        }

        bool bound = SDL_GetAtomicInt(&d->audio_bound) != 0;
        if (bound && !aw->was_bound) {
            aw->was_bound = true;
            if (playing) {
                aw_seek(aw, clock);
                aw->handled_gen = gen;
            }
        } else if (!bound) {
            aw->was_bound = false;
        }

        if (first || gen != aw->handled_gen) {
            if (!playing) {
                /* Remember the new position, but do not do audio I/O while
                   paused. Starting playback issues another seek. */
                aw->handled_gen = gen;
                first = false;
                SDL_DelayNS(8 * SDL_NS_PER_MS);
                continue;
            }
            aw_seek(aw, target);
            aw->handled_gen = gen;
            first = false;
            continue;
        }

        if (!playing || !bound) {
            SDL_DelayNS(8 * SDL_NS_PER_MS);
            continue;
        }
        if (aw->next_pts >= clock + AUDIO_MAX_QUEUED_SECONDS) {
            SDL_DelayNS(4 * SDL_NS_PER_MS);
            continue;
        }
        if (aw->eof) {
            SDL_DelayNS(10 * SDL_NS_PER_MS);
            continue;
        }

        int ret = av_read_frame(aw->fmt, aw->pkt);
        if (ret < 0) {
            aw_flush_decoder(aw);
            aw->eof = true;
            continue;
        }
        if (aw->pkt->stream_index == aw->aidx) {
            aw_decode_packet(aw, aw->pkt);
        }
        av_packet_unref(aw->pkt);
    }

    return 0;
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

    /* Keep a reference for scrubbing. The queue below takes another one. */
    cache_store(d, out);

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
    d->pkt = av_packet_alloc();
    if (!d->pkt) {
        fail_decoder(d, "out of memory", 0);
        return false;
    }
    return true;
}

static void do_seek(MediaDecoder *d, double target, bool preview)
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
    SDL_LockMutex(d->mu);
    queue_flush_locked(d);
    d->seek_target = target;
    SDL_UnlockMutex(d->mu);
    double half_frame = 0.5 / (d->fps > 0.0 ? d->fps : 30.0);
    /* A preview wants the frames along the way to the target: they are the
       feedback the scrub bar shows while the decoder catches up. An exact
       seek only needs the target frame, so it can skip scaling the frames
       before it. */
    d->drop_until = preview ? 0.0 : target - half_frame;
    if (d->drop_until < 0.0) {
        d->drop_until = 0.0;
    }
    d->last_vpts = target - 1.0 / (d->fps > 0.0 ? d->fps : 30.0);
    d->eof = false;
    d->flushing = false;
}

static void handle_seek_request(MediaDecoder *d, uint64_t gen)
{
    double target;
    bool preview;
    bool playing;

    SDL_LockMutex(d->mu);
    target = d->seek_target;
    preview = d->seek_preview;
    playing = d->playing;
    SDL_UnlockMutex(d->mu);

    if (!fafan_isfinite(target) || target < 0.0) {
        target = 0.0;
    }
    if (playing) {
        preview = false;
    }
    double half_frame = 0.5 / (d->fps > 0.0 ? d->fps : 30.0);
    if (half_frame < 0.0005) {
        half_frame = 0.0005;
    }

    /* A paused seek is usually a scrub: prefer the decoded cache over any
       demuxing. Playback needs the decoder positioned at the seek point, so
       it always does a real seek. */
    if (!playing) {
        double tolerance = preview ? PREVIEW_CACHE_TOLERANCE : half_frame;
        double hit_pts = 0.0;
        if (enqueue_cached(d, target, tolerance, &hit_pts)) {
            d->handled_gen = gen;
            d->seek_satisfied = true;
            d->preview_deadline_ns = 0;
            return;
        }
    }

    /* Scrub forward from the current decoder position when the target is
       close. This avoids re-decoding the same GOP for every mouse event. */
    if (!d->eof && d->last_vpts >= 0.0 && target > d->last_vpts + 0.0005 &&
        target - d->last_vpts <= SEEK_CONTINUE_WINDOW) {
        d->drop_until = preview ? 0.0 : target - half_frame;
        if (d->drop_until < 0.0) {
            d->drop_until = 0.0;
        }
        d->handled_gen = gen;
        d->seek_satisfied = false;
        d->preview_deadline_ns =
            preview ? SDL_GetTicksNS() + (uint64_t)PREVIEW_DECODE_MS * SDL_NS_PER_MS : 0;
        return;
    }

    do_seek(d, target, preview);
    d->handled_gen = gen;
    d->seek_satisfied = false;
    d->preview_deadline_ns =
        preview ? SDL_GetTicksNS() + (uint64_t)PREVIEW_DECODE_MS * SDL_NS_PER_MS : 0;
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
            handle_seek_request(d, gen);
            first = false;
            continue;
        }

        if (d->seek_satisfied) {
            SDL_DelayNS(8 * SDL_NS_PER_MS);
            continue;
        }
        if (d->preview_deadline_ns && SDL_GetTicksNS() >= d->preview_deadline_ns) {
            d->preview_deadline_ns = 0;
            d->seek_satisfied = true;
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
            d->eof = true;
            continue;
        }

        if (d->pkt->stream_index == d->vidx) {
            decode_video_packet(d, d->pkt);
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
    m->nb_frames = vst->nb_frames > 0 ? (int64_t)vst->nb_frames : 0;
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
    struct SwsContext *sws = NULL;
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
    d->vstream = fmt->streams[vidx];
    d->path = SDL_strdup(path);
    d->fps = m->fps;
    d->use_nv12 = media_nv12_supported(renderer) && !SDL_getenv("FAFAN_NO_NV12");
    d->n_ready = 0;

    int cache_mb = CACHE_DEFAULT_MB;
    const char *cache_env = SDL_getenv("FAFAN_FRAME_CACHE_MB");
    if (cache_env && cache_env[0]) {
        int v = atoi(cache_env);
        if (v >= 0 && v <= CACHE_MAX_MB) {
            cache_mb = v;
        }
    }
    d->cache_limit_bytes = (size_t)cache_mb * 1024u * 1024u;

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

    if (m->has_audio) {
        SDL_AudioSpec spec = {SDL_AUDIO_F32, AUDIO_CHANNELS, AUDIO_RATE};
        d->astream = SDL_CreateAudioStream(&spec, &spec);
        SDL_SetAtomicInt(&d->audio_bound, 0);
        if (d->astream && audio_device != 0) {
            if (SDL_BindAudioStream(audio_device, d->astream)) {
                SDL_SetAtomicInt(&d->audio_bound, 1);
            } else {
                SDL_Log("fafan: could not bind audio stream: %s", SDL_GetError());
            }
        }
    }
    m->audio_ready = d->astream != NULL && SDL_GetAtomicInt(&d->audio_bound) != 0;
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
    if (m->has_audio && d->path) {
        AudioWorker *aw = (AudioWorker *)SDL_calloc(1, sizeof(*aw));
        if (aw) {
            aw->d = d;
            d->audio = aw;
            aw->thread = SDL_CreateThread(audio_thread_main, "fafan-audio", aw);
            if (!aw->thread) {
                SDL_Log("fafan: could not start audio thread: %s", SDL_GetError());
                d->audio = NULL;
                SDL_free(aw);
            }
        } else {
            SDL_Log("fafan: out of memory for audio worker");
        }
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

    /* Pick the frame to show. While playing, only frames due near the clock
       qualify. While paused (scrubbing), prefer the closest frame at or
       before the target: preview frames decoded after a keyframe are still
       useful visual feedback even before the exact frame arrives. */
    double t = m->time;
    bool playing = m->playing;
    double lo = t - 0.35;
    double hi = t + 1.6;
    int chosen = -1;
    double chosen_pts = 0.0;

    if (playing) {
        double best_pts = -1e30;
        for (int i = 0; i < n; i++) {
            double pts = (double)d->ready[i]->pts / (double)AV_TIME_BASE;
            if (pts < lo || pts > hi) {
                continue;
            }
            if (pts <= t + 0.002 && pts > best_pts) {
                best_pts = pts;
                chosen = i;
            }
        }
        if (chosen >= 0) {
            chosen_pts = best_pts;
        }
    } else {
        double before_pts = -1e30;
        double nearest_d = 1e30;
        int nearest = -1;
        for (int i = 0; i < n; i++) {
            double pts = (double)d->ready[i]->pts / (double)AV_TIME_BASE;
            if (pts > t + 1.0) {
                continue;
            }
            if (pts <= t + 0.002 && pts > before_pts) {
                before_pts = pts;
                chosen = i;
            }
            double diff = fabs(pts - t);
            if (diff < nearest_d) {
                nearest_d = diff;
                nearest = i;
            }
        }
        if (chosen >= 0) {
            chosen_pts = before_pts;
        } else if (nearest >= 0) {
            chosen = nearest;
            chosen_pts = (double)d->ready[nearest]->pts / (double)AV_TIME_BASE;
        }
    }

    if (chosen < 0) {
        int w = 0;
        for (int i = 0; i < n; i++) {
            AVFrame *f = d->ready[i];
            if (!f) {
                continue;
            }
            if (playing) {
                double pts = (double)f->pts / (double)AV_TIME_BASE;
                if (pts < lo || pts > hi) {
                    recycle_frame_locked(d, f);
                    continue;
                }
            } else {
                double pts = (double)f->pts / (double)AV_TIME_BASE;
                if (pts > t + 1.0) {
                    recycle_frame_locked(d, f);
                    continue;
                }
            }
            d->ready[w++] = f;
        }
        d->n_ready = w;
        SDL_UnlockMutex(d->mu);
        return;
    }

    AVFrame *chosen_frame = d->ready[chosen];
    d->ready[chosen] = NULL;
    int w = 0;
    for (int i = 0; i < n; i++) {
        AVFrame *f = d->ready[i];
        if (!f) {
            continue;
        }
        if (playing) {
            double pts = (double)f->pts / (double)AV_TIME_BASE;
            if (pts < lo || pts > hi) {
                recycle_frame_locked(d, f);
                continue;
            }
        } else {
            double pts = (double)f->pts / (double)AV_TIME_BASE;
            if (pts > t + 1.0) {
                recycle_frame_locked(d, f);
                continue;
            }
        }
        d->ready[w++] = f;
    }
    d->n_ready = w;
    SDL_UnlockMutex(d->mu);

    bool uploaded = false;
    if (m->texture && (m->tex_w != chosen_frame->width || m->tex_h != chosen_frame->height)) {
        SDL_DestroyTexture(m->texture);
        m->texture = NULL;
    }
    if (!m->texture) {
        SDL_PixelFormat sdlfmt = (d->out_fmt == AV_PIX_FMT_NV12)
                                     ? SDL_PIXELFORMAT_NV12
                                     : SDL_PIXELFORMAT_RGBA32;
        m->texture = SDL_CreateTexture(m->renderer, sdlfmt, SDL_TEXTUREACCESS_STREAMING,
                                       chosen_frame->width, chosen_frame->height);
        if (!m->texture) {
            m->decode_failed = true;
            fafan_strlcpy(m->error, SDL_GetError(), sizeof(m->error));
        } else {
            m->tex_w = chosen_frame->width;
            m->tex_h = chosen_frame->height;
            SDL_SetTextureScaleMode(m->texture, SDL_SCALEMODE_LINEAR);
            SDL_SetTextureBlendMode(m->texture, SDL_BLENDMODE_NONE);
        }
    }
    if (m->texture && m->tex_w == chosen_frame->width && m->tex_h == chosen_frame->height) {
        if (!m->tex_ready || fabs(chosen_pts - m->shown_time) > 1e-9) {
            if (d->out_fmt == AV_PIX_FMT_NV12) {
                uploaded = SDL_UpdateNVTexture(m->texture, NULL,
                                               chosen_frame->data[0], chosen_frame->linesize[0],
                                               chosen_frame->data[1], chosen_frame->linesize[1]);
            } else {
                uploaded = SDL_UpdateTexture(m->texture, NULL, chosen_frame->data[0],
                                             chosen_frame->linesize[0]);
            }
            if (!uploaded) {
                m->decode_failed = true;
                fafan_strlcpy(m->error, SDL_GetError(), sizeof(m->error));
            }
        } else {
            uploaded = true;
        }
    }
    if (uploaded) {
        m->tex_ready = true;
        m->shown_time = chosen_pts;
    }

    pool_release(d, chosen_frame);
}

static void request_seek(MediaItem *m, double seconds, bool preview)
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
    d->seek_preview = preview;
    d->seek_gen++;
    d->clock = seconds;
    SDL_UnlockMutex(d->mu);
    if (d->astream) {
        SDL_ClearAudioStream(d->astream);
    }
}

void media_request_seek(MediaItem *m, double seconds)
{
    request_seek(m, seconds, false);
}

void media_request_seek_preview(MediaItem *m, double seconds)
{
    request_seek(m, seconds, true);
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

bool media_attach_audio(MediaItem *m, SDL_AudioDeviceID audio_device)
{
    if (!m || !m->dec || !m->dec->astream || audio_device == 0) {
        return false;
    }
    MediaDecoder *d = m->dec;
    if (SDL_GetAtomicInt(&d->audio_bound)) {
        m->audio_ready = true;
        return true;
    }
    if (!SDL_BindAudioStream(audio_device, d->astream)) {
        SDL_Log("fafan: could not bind audio stream: %s", SDL_GetError());
        return false;
    }
    SDL_ClearAudioStream(d->astream);
    SDL_SetAudioStreamGain(d->astream, m->muted ? 0.0f : 1.0f);
    SDL_SetAtomicInt(&d->audio_bound, 1);
    m->audio_ready = true;
    return true;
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
        if (d->thread || d->audio) {
            SDL_LockMutex(d->mu);
            d->quit = true;
            SDL_UnlockMutex(d->mu);
        }
        if (d->thread) {
            SDL_WaitThread(d->thread, NULL);
            d->thread = NULL;
        }
        if (d->audio) {
            AudioWorker *aw = d->audio;
            if (aw->thread) {
                SDL_WaitThread(aw->thread, NULL);
                aw->thread = NULL;
            }
            if (aw->frame) {
                av_frame_free(&aw->frame);
            }
            if (aw->pkt) {
                av_packet_free(&aw->pkt);
            }
            if (aw->swr) {
                swr_free(&aw->swr);
            }
            if (aw->ctx) {
                avcodec_free_context(&aw->ctx);
            }
            if (aw->fmt) {
                avformat_close_input(&aw->fmt);
            }
            SDL_free(aw);
            d->audio = NULL;
        }
        if (d->astream) {
            SDL_DestroyAudioStream(d->astream);
            d->astream = NULL;
        }
        if (d->sws) {
            sws_freeContext(d->sws);
            d->sws = NULL;
        }
        if (d->vctx) {
            avcodec_free_context(&d->vctx);
        }
        if (d->vframe) {
            av_frame_free(&d->vframe);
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
        cache_clear(d);
        if (d->fmt) {
            avformat_close_input(&d->fmt);
        }
        SDL_free(d->path);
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
