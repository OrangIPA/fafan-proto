#ifndef FAFAN_MEDIA_H
#define FAFAN_MEDIA_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct MediaDecoder MediaDecoder;

/*
 * One image or video on the board.
 *
 * The fields above the "decoder" marker are owned by the app (main thread).
 * The display fields in the middle are written by the media internals on the
 * main thread. MediaDecoder is the background decode thread and is private to
 * the media_*.c implementation files.
 */
typedef struct MediaItem {
    char *path;       /* full path (UTF-8) or image2 pattern */
    char *name;       /* basename, ASCII-sanitized for the bitmap UI font */
    bool is_video;
    bool is_sequence; /* path is an image2 pattern loaded as a video */
    int overlay_group;      /* 0 = standalone, else videos shown on top of each other */
    float overlay_weight;   /* softmax logit within overlay_group */
    bool overlay_collapsed; /* opacity panel collapsed to an arrow button */
    bool has_audio;   /* the file contains an audio stream (UI capability) */
    bool audio_ready; /* an SDL audio stream is bound and can actually play */
    bool muted;
    bool loop;
    bool selected;

    /* Media metadata */
    double duration;  /* seconds; 0 when unknown or still image */
    double fps;
    int64_t nb_frames; /* container frame count when known, else 0 */
    int src_w;
    int src_h;
    double aspect;    /* width / height for display, sample aspect applied */

    /* Placement on the infinite canvas (canvas units) */
    float x, y;
    float w, h;
    float base_w, base_h;
    float scale;

    /* Playback state, maintained by the app */
    bool playing;
    double time;          /* current media position in seconds */
    uint64_t tick_ns;     /* last time this item's clock was advanced */
    int sync_group;       /* 0 = independent, otherwise group id */

    /* Display state, maintained by the media internals */
    SDL_Texture *texture;
    int tex_w, tex_h;
    bool tex_ready;
    bool decode_failed;
    char error[192];
    double shown_time;    /* PTS of the frame currently uploaded, seconds */

    SDL_Renderer *renderer; /* borrowed */
    MediaDecoder *dec;
} MediaItem;

/*
 * Opens a file and starts decoding. Returns NULL on failure and fills err.
 * For still images the texture is decoded synchronously.
 * audio_device may be 0 to disable audio.
 */
MediaItem *media_open(const char *path, SDL_Renderer *renderer,
                      SDL_AudioDeviceID audio_device,
                      char *err, int errlen);

/* Stops decoding threads and frees everything (including the item). */
void media_close(MediaItem *item);

/* Requests a decoder seek. Does not change item->time. */
void media_request_seek(MediaItem *item, double seconds);

/* Like media_request_seek, but for live scrubbing: the decoder may answer
   from its frame cache and may stop after a short preview decode instead of
   walking all the way to seconds. Send media_request_seek() when the drag
   ends to land exactly. Does not change item->time. */
void media_request_seek_preview(MediaItem *item, double seconds);

/* Like media_request_seek_preview, but skips decoded frames before the target
   so frame-by-frame scrubbing never flashes frames behind the playhead. */
void media_request_seek_frame(MediaItem *item, double seconds);

/* Call after changing item->playing. Flushes audio; on play, re-seeks to time. */
void media_playback_changed(MediaItem *item, bool playing);

/* Applies item->muted to the SDL audio stream. */
void media_apply_mute(MediaItem *item);

/* Tries to bind an item's existing (possibly unbound) audio stream to a newly
   available playback device. Safe to call repeatedly. */
bool media_attach_audio(MediaItem *item, SDL_AudioDeviceID audio_device);

/* Uploads the newest decoded frame that is due for display. Main thread only. */
void media_pump(MediaItem *item);

/* Seconds of audio currently queued in SDL, for diagnostics/selftest. */
double media_audio_queued_seconds(const MediaItem *item);

/* Checks whether the renderer can display NV12 textures (cached). */
bool media_nv12_supported(SDL_Renderer *renderer);

#endif
