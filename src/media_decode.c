#include "media_internal.h"

#include <libavutil/pixdesc.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

double media_pts_to_seconds(int64_t pts, AVRational tb)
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

void media_pool_release(MediaDecoder *d, AVFrame *f)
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
void media_recycle_frame_locked(MediaDecoder *d, AVFrame *f)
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
        media_recycle_frame_locked(d, d->ready[i]);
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

void media_cache_clear(MediaDecoder *d)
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
/* Video                                                                      */
/* ------------------------------------------------------------------------- */

static void handle_video_frame(MediaDecoder *d, AVFrame *frame)
{
    double pts = media_pts_to_seconds(frame->pts, d->vstream->time_base);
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
        media_pool_release(d, out);
        return;
    }

    if (d->linear) {
        sws_scale(d->sws, (const uint8_t *const *)frame->data, frame->linesize, 0,
                  frame->height, d->linear_frame->data, d->linear_frame->linesize);
        media_srgb_from_rgba64(d->linear_frame->data[0], d->linear_frame->linesize[0],
                               out->data[0], out->linesize[0], d->out_w, d->out_h,
                               d->premultiplied);
    } else {
        sws_scale(d->sws, (const uint8_t *const *)frame->data, frame->linesize, 0,
                  frame->height, out->data, out->linesize);
    }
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
        media_pool_release(d, out);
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
    d->linear = d->vstream->codecpar->codec_id == AV_CODEC_ID_EXR;
    if (d->linear) {
        d->use_nv12 = false;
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

    enum AVPixelFormat sws_fmt = d->linear ? AV_PIX_FMT_RGBA64 : d->out_fmt;
    d->sws = sws_getContext(d->vctx->width, d->vctx->height, d->vctx->pix_fmt,
                            d->out_w, d->out_h, sws_fmt,
                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!d->sws) {
        fail_decoder(d, "could not create video scaler", 0);
        return false;
    }
    if (d->linear) {
        const AVPixFmtDescriptor *desc = av_pix_fmt_desc_get(d->vctx->pix_fmt);
        d->premultiplied = desc && (desc->flags & AV_PIX_FMT_FLAG_ALPHA);
        d->linear_frame = av_frame_alloc();
        if (!d->linear_frame) {
            fail_decoder(d, "out of memory", 0);
            return false;
        }
        d->linear_frame->format = AV_PIX_FMT_RGBA64;
        d->linear_frame->width = d->out_w;
        d->linear_frame->height = d->out_h;
        if (av_frame_get_buffer(d->linear_frame, 32) < 0) {
            fail_decoder(d, "out of memory for linear image frame", 0);
            return false;
        }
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

static void do_seek(MediaDecoder *d, double target, bool preview, bool skip_before)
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
    /* A normal preview wants the frames along the way to the target: they are
       the feedback the scrub bar shows while the decoder catches up. A frame
       scrub (or an exact seek) skips those pre-target frames so the picture
       does not jump backwards first. */
    d->drop_until = (!preview || skip_before) ? target - half_frame : 0.0;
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
    bool skip_before;
    bool playing;

    SDL_LockMutex(d->mu);
    target = d->seek_target;
    preview = d->seek_preview;
    skip_before = d->seek_skip_before;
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
        double hit_pts = 0.0;
        if (enqueue_cached(d, target, half_frame, &hit_pts)) {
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
        d->drop_until = (!preview || skip_before) ? target - half_frame : 0.0;
        if (d->drop_until < 0.0) {
            d->drop_until = 0.0;
        }
        d->handled_gen = gen;
        d->seek_satisfied = false;
        d->preview_deadline_ns =
            preview ? SDL_GetTicksNS() + (uint64_t)PREVIEW_DECODE_MS * SDL_NS_PER_MS : 0;
        return;
    }

    do_seek(d, target, preview, skip_before);
    d->handled_gen = gen;
    d->seek_satisfied = false;
    d->preview_deadline_ns =
        preview ? SDL_GetTicksNS() + (uint64_t)PREVIEW_DECODE_MS * SDL_NS_PER_MS : 0;
}

int media_decoder_thread_main(void *userdata)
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
