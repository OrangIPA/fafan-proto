#include "media_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

#define SEQUENCE_DEFAULT_FPS 24.0

static double media_sequence_fps(void)
{
    const char *env = SDL_getenv("FAFAN_SEQUENCE_FPS");
    if (env && env[0]) {
        char *end = NULL;
        double v = strtod(env, &end);
        if (end && end != env && fafan_isfinite(v) && v >= 1.0 && v <= 240.0) {
            return v;
        }
    }
    return SEQUENCE_DEFAULT_FPS;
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

    /* A path may be a literal file that happens to contain '%', so only treat
       it as a sequence pattern when no file with that exact name exists. */
    SDL_PathInfo literal;
    bool sequence = !SDL_GetPathInfo(path, &literal) &&
                    fafan_path_is_sequence_pattern(path);
    AVDictionary *opts = NULL;
    if (sequence) {
        int first = 0;
        if (!fafan_sequence_first_frame(path, &first)) {
            if (err) {
                snprintf(err, errlen, "no frames found in image sequence");
            }
            return NULL;
        }
        char fpsbuf[32];
        SDL_snprintf(fpsbuf, sizeof(fpsbuf), "%.6g", media_sequence_fps());
        av_dict_set(&opts, "framerate", fpsbuf, 0);
        av_dict_set_int(&opts, "start_number", first, 0);
    }

    AVFormatContext *fmt = NULL;
    int ret = avformat_open_input(&fmt, path, NULL, opts ? &opts : NULL);
    av_dict_free(&opts);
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
    m->is_sequence = sequence;
    m->renderer = renderer;
    m->scale = 1.0f;

    int vidx = -1;
    int aidx = -1;
    if (!media_probe_streams(m, fmt, &vidx, &aidx)) {
        if (err) {
            snprintf(err, errlen, "no playable video stream found");
        }
        SDL_free(m->path);
        SDL_free(m->name);
        SDL_free(m);
        avformat_close_input(&fmt);
        return NULL;
    }
    media_choose_display_size(m);

    if (!m->is_video) {
        bool ok = media_decode_still_image(m, fmt, vidx, err, errlen);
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

    media_audio_init(m, d, audio_device);

    m->dec = d;
    m->tick_ns = SDL_GetTicksNS();
    d->clock = 0.0;
    d->playing = false;
    d->seek_gen = 0;
    d->seek_target = 0.0;
    d->thread = SDL_CreateThread(media_decoder_thread_main, "fafan-decode", d);
    if (!d->thread) {
        if (err) {
            snprintf(err, errlen, "could not start decoder thread: %s", SDL_GetError());
        }
        media_close(m);
        return NULL;
    }
    media_audio_start(d);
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
            /* If we already show a frame closer to the playhead than the
               nearest decoded one, keep it. This stops a paused clip from
               drifting onto the next frame after its exact frame was shown. */
            double nearest_pts =
                (double)d->ready[nearest]->pts / (double)AV_TIME_BASE;
            double current_diff = m->tex_ready ? fabs(m->shown_time - t) : 1e30;
            if (fabs(nearest_pts - t) + 1e-9 < current_diff) {
                chosen = nearest;
                chosen_pts = nearest_pts;
            }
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
                    media_recycle_frame_locked(d, f);
                    continue;
                }
            } else {
                double pts = (double)f->pts / (double)AV_TIME_BASE;
                if (pts > t + 1.0) {
                    media_recycle_frame_locked(d, f);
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
                media_recycle_frame_locked(d, f);
                continue;
            }
        } else {
            double pts = (double)f->pts / (double)AV_TIME_BASE;
            if (pts > t + 1.0) {
                media_recycle_frame_locked(d, f);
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

    media_pool_release(d, chosen_frame);
}

static void request_seek(MediaItem *m, double seconds, bool preview,
                         bool skip_before)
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
    d->seek_skip_before = skip_before;
    d->seek_gen++;
    d->clock = seconds;
    SDL_UnlockMutex(d->mu);
    if (d->astream) {
        SDL_ClearAudioStream(d->astream);
    }
}

void media_request_seek(MediaItem *m, double seconds)
{
    request_seek(m, seconds, false, false);
}

void media_request_seek_preview(MediaItem *m, double seconds)
{
    request_seek(m, seconds, true, false);
}

void media_request_seek_frame(MediaItem *m, double seconds)
{
    request_seek(m, seconds, true, true);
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
        media_audio_destroy(d);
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
        if (d->linear_frame) {
            av_frame_free(&d->linear_frame);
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
        media_cache_clear(d);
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
