#include "media_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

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

    double frame_start = media_pts_to_seconds(frame->pts, aw->stream->time_base);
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

void media_audio_init(MediaItem *m, MediaDecoder *d,
                      SDL_AudioDeviceID audio_device)
{
    SDL_SetAtomicInt(&d->audio_bound, 0);
    if (!m->has_audio) {
        return;
    }

    SDL_AudioSpec spec = {SDL_AUDIO_F32, AUDIO_CHANNELS, AUDIO_RATE};
    d->astream = SDL_CreateAudioStream(&spec, &spec);
    if (d->astream && audio_device != 0) {
        if (SDL_BindAudioStream(audio_device, d->astream)) {
            SDL_SetAtomicInt(&d->audio_bound, 1);
        } else {
            SDL_Log("fafan: could not bind audio stream: %s", SDL_GetError());
        }
    }
    m->audio_ready = d->astream != NULL && SDL_GetAtomicInt(&d->audio_bound) != 0;
    if (d->astream) {
        SDL_SetAudioStreamGain(d->astream, m->muted ? 0.0f : 1.0f);
    }
}

void media_audio_start(MediaDecoder *d)
{
    if (!d->astream || !d->path) {
        return;
    }
    AudioWorker *aw = (AudioWorker *)SDL_calloc(1, sizeof(*aw));
    if (!aw) {
        SDL_Log("fafan: out of memory for audio worker");
        return;
    }
    aw->d = d;
    d->audio = aw;
    aw->thread = SDL_CreateThread(audio_thread_main, "fafan-audio", aw);
    if (!aw->thread) {
        SDL_Log("fafan: could not start audio thread: %s", SDL_GetError());
        d->audio = NULL;
        SDL_free(aw);
    }
}

void media_audio_destroy(MediaDecoder *d)
{
    AudioWorker *aw = d->audio;
    if (aw) {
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
}
