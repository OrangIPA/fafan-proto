#include "media_internal.h"

#include <libavutil/pixdesc.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

void media_choose_display_size(MediaItem *m)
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

bool media_probe_streams(MediaItem *m, AVFormatContext *fmt,
                         int *out_vidx, int *out_aidx)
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
    bool still_codec = vst->codecpar->codec_id == AV_CODEC_ID_EXR;
    m->is_video = m->is_sequence ||
                  !(pipe_demuxer || still_codec || (single_frame && aidx < 0));

    /* Animated gifs look nicer looping by default. */
    if (m->is_video && strstr(fmt_name, "gif")) {
        m->loop = true;
    }

    *out_vidx = vidx;
    *out_aidx = aidx;
    return true;
}

/* FFmpeg tags EXR and other linear-light stills with AVCOL_TRC_LINEAR.
   swscale converts their float pixels to 8-bit but leaves the linear values
   untouched, which makes them look very dark on an sRGB display. Convert them
   through a 16-bit intermediate with an sRGB lookup table instead. */

static float linear_to_srgb(float v)
{
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v >= 1.0f) {
        return 1.0f;
    }
    if (v <= 0.0031308f) {
        return v * 12.92f;
    }
    return 1.055f * powf(v, 1.0f / 2.4f) - 0.055f;
}

static const uint8_t *linear_srgb_lut(void)
{
    static uint8_t lut[65536];
    static SDL_InitState init;
    if (SDL_ShouldInit(&init)) {
        for (int i = 0; i < 65536; i++) {
            lut[i] = (uint8_t)lroundf(linear_to_srgb((float)i / 65535.0f) * 255.0f);
        }
        SDL_SetInitialized(&init, true);
    }
    return lut;
}

/* OpenEXR alpha is premultiplied by convention. Undo that while converting so
   the straight-alpha texture blends without dark fringes. */
void media_srgb_from_rgba64(const uint8_t *src, int src_stride,
                            uint8_t *dst, int dst_stride, int w, int h,
                            bool premultiplied)
{
    const uint8_t *lut = linear_srgb_lut();
    for (int y = 0; y < h; y++) {
        const uint16_t *s = (const uint16_t *)(src + (size_t)y * (size_t)src_stride);
        uint8_t *d = dst + (size_t)y * (size_t)dst_stride;
        for (int x = 0; x < w; x++, s += 4, d += 4) {
            unsigned r = s[0];
            unsigned g = s[1];
            unsigned b = s[2];
            unsigned a = s[3];
            if (premultiplied && a > 0 && a < 65535) {
                r = (r * 65535u + a / 2u) / a;
                g = (g * 65535u + a / 2u) / a;
                b = (b * 65535u + a / 2u) / a;
                if (r > 65535u) {
                    r = 65535u;
                }
                if (g > 65535u) {
                    g = 65535u;
                }
                if (b > 65535u) {
                    b = 65535u;
                }
            }
            d[0] = lut[r];
            d[1] = lut[g];
            d[2] = lut[b];
            d[3] = (uint8_t)((a + 128u) / 257u);
        }
    }
}

bool media_decode_still_image(MediaItem *m, AVFormatContext *fmt, int vidx,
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
    int rgba_pitch = 0;
    struct SwsContext *sws = NULL;
    bool rgba_allocated = false;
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

    const AVPixFmtDescriptor *src_desc = av_pix_fmt_desc_get(ctx->pix_fmt);
    bool has_alpha = src_desc && (src_desc->flags & AV_PIX_FMT_FLAG_ALPHA);
    bool linear = frame->color_trc == AVCOL_TRC_LINEAR;
    bool premultiplied = linear && has_alpha && codec->id == AV_CODEC_ID_EXR;
    enum AVPixelFormat out_fmt = linear ? AV_PIX_FMT_RGBA64 : AV_PIX_FMT_RGBA;

    int buf_size = av_image_alloc(planes, linesize, out_w, out_h, out_fmt, 32);
    if (buf_size < 0) {
        snprintf(err, errlen, "out of memory for image");
        goto done;
    }
    sws = sws_getContext(src_w, src_h, ctx->pix_fmt, out_w, out_h, out_fmt,
                         SWS_BILINEAR, NULL, NULL, NULL);
    if (!sws) {
        snprintf(err, errlen, "could not scale image");
        goto done;
    }
    sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, src_h,
              planes, linesize);

    rgba = planes[0];
    rgba_pitch = linesize[0];
    if (linear) {
        rgba_pitch = out_w * 4;
        rgba = (uint8_t *)av_malloc((size_t)rgba_pitch * (size_t)out_h);
        if (!rgba) {
            snprintf(err, errlen, "out of memory for image");
            goto done;
        }
        rgba_allocated = true;
        media_srgb_from_rgba64(planes[0], linesize[0], rgba, rgba_pitch, out_w, out_h,
                               premultiplied);
    }

    texture = SDL_CreateTexture(m->renderer, SDL_PIXELFORMAT_RGBA32,
                                SDL_TEXTUREACCESS_STREAMING, out_w, out_h);
    if (!texture) {
        snprintf(err, errlen, "could not create texture: %s", SDL_GetError());
        goto done;
    }
    if (!SDL_UpdateTexture(texture, NULL, rgba, rgba_pitch)) {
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
    if (rgba_allocated) {
        av_free(rgba);
    }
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
