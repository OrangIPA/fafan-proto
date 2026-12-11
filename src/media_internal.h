#ifndef FAFAN_MEDIA_INTERNAL_H
#define FAFAN_MEDIA_INTERNAL_H

/* Private media implementation shared by media_*.c. The public API is in
   media.h. */

#include "media.h"
#include "util.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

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
    AVFrame *linear_frame; /* RGBA64 scratch for linear-light sequences */
    AVPacket *pkt;
    int out_w;
    int out_h;
    int out_fmt; /* AVPixelFormat */
    bool linear;
    bool premultiplied;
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

double media_pts_to_seconds(int64_t pts, AVRational tb);

/* Frame pool/cache helpers shared with media_pump()/media_close(). */
void media_pool_release(MediaDecoder *d, AVFrame *f);
void media_recycle_frame_locked(MediaDecoder *d, AVFrame *f);
void media_cache_clear(MediaDecoder *d);

/* Background decode thread. */
int media_decoder_thread_main(void *userdata);

/* media_open() helpers. */
void media_choose_display_size(MediaItem *m);
bool media_probe_streams(MediaItem *m, AVFormatContext *fmt, int *out_vidx,
                         int *out_aidx);
bool media_decode_still_image(MediaItem *m, AVFormatContext *fmt, int vidx,
                              char *err, int errlen);

/* Converts an RGBA64 frame holding linear-light values to an RGBA8 frame with
   the sRGB transfer applied. Shared by stills and EXR image sequences. */
void media_srgb_from_rgba64(const uint8_t *src, int src_stride, uint8_t *dst,
                            int dst_stride, int w, int h, bool premultiplied);

/* Audio worker lifecycle. media_audio_init() creates/binds the SDL stream;
   media_audio_start() launches the background worker. */
void media_audio_init(MediaItem *m, MediaDecoder *d,
                      SDL_AudioDeviceID audio_device);
void media_audio_start(MediaDecoder *d);
void media_audio_destroy(MediaDecoder *d);

#endif
