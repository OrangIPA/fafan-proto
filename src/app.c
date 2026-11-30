#include "app.h"

#include "util.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_FILES_PER_BATCH 256
#define HUD_MIN_W 120.0f
#define HUD_MIN_H 90.0f
#define ZOOM_MIN 0.05f
#define ZOOM_MAX 12.0f
#define BOARD_MAX_BYTES (16u * 1024u * 1024u)
#define BOARD_RENAME_MAX 32

static const SDL_DialogFileFilter kOpenFilters[] = {
    {"Media files",
     "mp4;mkv;webm;mov;avi;m4v;mpg;mpeg;ts;m2ts;ogv;wmv;flv;gif;apng;png;jpg;jpeg;webp;bmp;tif;tiff;avif"},
    {"All files", "*"},
};

static bool app_board_dir_init(App *a);
static bool app_select_board(App *a, const char *path);
static uint64_t app_board_signature(const App *a);
static bool app_save_board_ex(App *a, const char *path, bool notify);
static void app_autosave_update(App *a, bool force);

static const SDL_Color kGroupColors[] = {
    {255, 122, 89, 255},  /* coral */
    {192, 132, 252, 255}, /* violet */
    {74, 222, 128, 255},  /* green */
    {250, 204, 21, 255},  /* yellow */
    {56, 189, 248, 255},  /* sky */
    {251, 113, 133, 255}, /* rose */
};

SDL_Color app_group_color(int group)
{
    if (group <= 0) {
        SDL_Color c = {120, 120, 132, 255};
        return c;
    }
    return kGroupColors[(group - 1) % ARRAY_LEN(kGroupColors)];
}

static bool point_in_rect(float x, float y, const SDL_FRect *r)
{
    return x >= r->x && y >= r->y && x <= r->x + r->w && y <= r->y + r->h;
}

void app_item_screen_rect(const App *a, const MediaItem *item, SDL_FRect *out)
{
    out->x = item->x * a->zoom + a->pan_x;
    out->y = item->y * a->zoom + a->pan_y;
    out->w = item->w * a->zoom;
    out->h = item->h * a->zoom;
}

int app_selected_count(const App *a)
{
    int n = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->selected) {
            n++;
        }
    }
    return n;
}

int app_video_count(const App *a)
{
    int n = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->is_video) {
            n++;
        }
    }
    return n;
}

int app_group_size(const App *a, int group)
{
    if (group <= 0) {
        return 0;
    }
    int n = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->is_video && a->items[i]->sync_group == group) {
            n++;
        }
    }
    return n;
}

int app_frame_count(const MediaItem *item)
{
    if (!item || !item->is_video) {
        return 0;
    }
    int64_t nb = item->nb_frames;
    if (nb > 0 && item->duration > 0.0 && item->fps > 0.01) {
        double estimate = item->duration * item->fps;
        if (estimate > 0.5 &&
            ((double)nb > estimate * 2.0 + 30.0 || (double)nb < estimate * 0.5 - 30.0)) {
            nb = 0; /* implausible container metadata; estimate instead */
        }
    }
    if (nb > 0 && nb <= 100000000) {
        return (int)nb;
    }
    if (item->duration > 0.0 && item->fps > 0.01) {
        long long n = (long long)llround(item->duration * item->fps);
        if (n < 1) {
            n = 1;
        }
        if (n > 100000000) {
            n = 100000000;
        }
        return (int)n;
    }
    return 0;
}

int app_frame_index_at(const MediaItem *item, double t)
{
    int n = app_frame_count(item);
    if (n <= 0 || !item || !(item->fps > 0.01)) {
        return 0;
    }
    double frame = floor(t * item->fps + 0.01);
    if (!(frame >= 0.0)) {
        frame = 0.0;
    }
    if (frame > (double)(n - 1)) {
        frame = (double)(n - 1);
    }
    return (int)frame;
}

double app_frame_time(const MediaItem *item, int frame)
{
    if (!item || !(item->fps > 0.01)) {
        return 0.0;
    }
    int n = app_frame_count(item);
    if (n > 0) {
        if (frame < 0) {
            frame = 0;
        }
        if (frame >= n) {
            frame = n - 1;
        }
    }
    double t = (double)frame / item->fps;
    if (item->duration > 0.0 && t > item->duration) {
        t = item->duration;
    }
    if (t < 0.0) {
        t = 0.0;
    }
    return t;
}

double app_scrub_target(const MediaItem *item, float frac)
{
    if (!item) {
        return 0.0;
    }
    frac = fafan_clampf(frac, 0.0f, 1.0f);
    if (!(frac >= 0.0f)) {
        frac = 0.0f;
    }
    int n = app_frame_count(item);
    if (n > 0) {
        int frame = (int)floor((double)frac * (double)n);
        if (frame >= n) {
            frame = n - 1;
        }
        if (frame < 0) {
            frame = 0;
        }
        return app_frame_time(item, frame);
    }
    double duration = item->duration > 0.0 ? item->duration : 0.0;
    return (double)frac * duration;
}

bool app_item_hud_visible(const App *a, const MediaItem *item)
{
    if (!item->is_video) {
        return false;
    }
    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    return (item->selected || item == a->hover) && r.w >= HUD_MIN_W && r.h >= HUD_MIN_H &&
           a->zoom > 0.08f;
}

void app_item_hud_rects(const App *a, const MediaItem *item,
                        SDL_FRect *play, SDL_FRect *mute, SDL_FRect *loop,
                        SDL_FRect *bar)
{
    SDL_FRect zero = {0, 0, 0, 0};
    if (play) {
        *play = zero;
    }
    if (mute) {
        *mute = zero;
    }
    if (loop) {
        *loop = zero;
    }
    if (bar) {
        *bar = zero;
    }
    if (!item->is_video) {
        return;
    }
    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    bool hud = app_item_hud_visible(a, item);
    float bar_h = hud ? HUD_BAR_H : HUD_COMPACT_BAR_H;
    if (bar) {
        *bar = (SDL_FRect){r.x, r.y + r.h - bar_h, r.w, bar_h};
    }
    if (!hud) {
        return;
    }
    if (play) {
        *play = (SDL_FRect){r.x + 7.0f, r.y + r.h - HUD_STRIP_H, 24.0f, 24.0f};
    }
    float right = r.x + r.w - 7.0f;
    if (loop) {
        *loop = (SDL_FRect){right - 22.0f, r.y + r.h - HUD_STRIP_H, 22.0f, 22.0f};
        right -= 26.0f;
    }
    if (mute && item->has_audio) {
        *mute = (SDL_FRect){right - 22.0f, r.y + r.h - HUD_STRIP_H, 22.0f, 22.0f};
    }
}

bool app_item_audio_badge_rect(const App *a, const MediaItem *item, SDL_FRect *out)
{
    if (out) {
        *out = (SDL_FRect){0, 0, 0, 0};
    }
    if (!a || !item || !item->is_video || !item->has_audio || a->zoom <= 0.08f) {
        return false;
    }
    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    if (r.w < 90.0f || r.h < 56.0f) {
        return false;
    }

    const float size = 22.0f;
    float x = r.x + r.w - size - 8.0f;
    float y = r.y + 8.0f;
    /* Keep the badge out from under the fixed top/bottom bars and inside the
       window when the item is partially scrolled off-screen. */
    float top_limit = 44.0f + 6.0f;
    float bottom_limit = (float)a->win_h - 30.0f - 6.0f;
    if (y < top_limit) {
        y = top_limit;
    }
    if (y + size > bottom_limit) {
        y = bottom_limit - size;
    }
    if (x + size > (float)a->win_w - 6.0f) {
        x = (float)a->win_w - size - 6.0f;
    }
    if (x < 6.0f) {
        x = 6.0f;
    }
    if (y < r.y + 2.0f || y + size > r.y + r.h - 2.0f ||
        x < r.x + 2.0f || x + size > r.x + r.w - 2.0f) {
        return false;
    }
    if (out) {
        *out = (SDL_FRect){x, y, size, size};
    }
    return true;
}

static MediaItem *app_item_at(const App *a, float sx, float sy)
{
    for (int i = a->item_count - 1; i >= 0; i--) {
        MediaItem *m = a->items[i];
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        if (point_in_rect(sx, sy, &r)) {
            return m;
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* Strings and loading                                                        */
/* ------------------------------------------------------------------------- */

typedef struct StrVec {
    char **items;
    int count;
    int cap;
} StrVec;

static bool strvec_push(StrVec *v, char *owned)
{
    if (!owned) {
        return false;
    }
    if (v->count == v->cap) {
        int ncap = v->cap ? v->cap * 2 : 16;
        char **nitems = (char **)SDL_realloc(v->items, (size_t)ncap * sizeof(char *));
        if (!nitems) {
            return false;
        }
        v->items = nitems;
        v->cap = ncap;
    }
    v->items[v->count++] = owned;
    return true;
}

static void strvec_free(StrVec *v)
{
    for (int i = 0; i < v->count; i++) {
        SDL_free(v->items[i]);
    }
    SDL_free(v->items);
    v->items = NULL;
    v->count = 0;
    v->cap = 0;
}

static int str_ptr_cmp(const void *a, const void *b)
{
    const char *const *sa = (const char *const *)a;
    const char *const *sb = (const char *const *)b;
    return strcmp(*sa, *sb);
}

static SDL_EnumerationResult SDLCALL directory_callback(void *userdata,
                                                        const char *dirname,
                                                        const char *fname)
{
    StrVec *vec = (StrVec *)userdata;
    if (!fname || !fafan_has_media_extension(fname)) {
        return SDL_ENUM_CONTINUE;
    }
    size_t len = strlen(dirname) + strlen(fname) + 1;
    char *full = (char *)SDL_malloc(len);
    if (full) {
        SDL_snprintf(full, len, "%s%s", dirname, fname);
        SDL_PathInfo info;
        if (SDL_GetPathInfo(full, &info) && info.type != SDL_PATHTYPE_FILE) {
            SDL_free(full);
        } else if (!strvec_push(vec, full)) {
            SDL_free(full);
        }
    }
    if (vec->count >= MAX_FILES_PER_BATCH) {
        return SDL_ENUM_SUCCESS;
    }
    return SDL_ENUM_CONTINUE;
}

static void update_window_title(App *a)
{
    char title[1024];
    char board_label[BOARD_NAME_CAP];
    board_label[0] = '\0';
    if (a->board_path[0]) {
        app_board_label(a->board_path, board_label, sizeof(board_label));
    }
    const char *board = board_label[0] ? board_label : NULL;
    if (a->item_count == 0) {
        if (board) {
            SDL_snprintf(title, sizeof(title), "fafan - %s", board);
        } else {
            SDL_snprintf(title, sizeof(title), "fafan");
        }
    } else if (board) {
        SDL_snprintf(title, sizeof(title), "fafan - %s - %d item%s", board,
                     a->item_count, a->item_count == 1 ? "" : "s");
    } else {
        SDL_snprintf(title, sizeof(title), "fafan - %d item%s", a->item_count,
                     a->item_count == 1 ? "" : "s");
    }
    SDL_SetWindowTitle(a->window, title);
}

static void app_append_item(App *a, MediaItem *m)
{
    if (a->item_count == a->item_cap) {
        int ncap = a->item_cap ? a->item_cap * 2 : 16;
        MediaItem **nitems = (MediaItem **)SDL_realloc(a->items,
                                                       (size_t)ncap * sizeof(MediaItem *));
        if (!nitems) {
            media_close(m);
            return;
        }
        a->items = nitems;
        a->item_cap = ncap;
    }
    a->items[a->item_count++] = m;
}

static void app_arrange_batch(App *a, int first, int count, float sx, float sy)
{
    if (count <= 0) {
        return;
    }
    SDL_FPoint center = app_screen_to_canvas(a, sx, sy);
    const float gap = 28.0f;
    float cell_w = 320.0f;
    float cell_h = 220.0f;
    for (int i = 0; i < count; i++) {
        MediaItem *m = a->items[first + i];
        cell_w = fmaxf(cell_w, m->w);
        cell_h = fmaxf(cell_h, m->h);
    }
    cell_w += gap;
    cell_h += gap;
    int cols = (int)ceil(sqrt((double)count));
    if (cols > 4) {
        cols = 4;
    }
    if (cols < 1) {
        cols = 1;
    }
    for (int i = 0; i < count; i++) {
        int col = i % cols;
        int row = i / cols;
        float cx = center.x + ((float)col - (float)(cols - 1) * 0.5f) * cell_w;
        float cy = center.y + (float)row * cell_h;
        MediaItem *m = a->items[first + i];
        m->x = cx - m->w * 0.5f;
        m->y = cy - m->h * 0.5f;
    }
}

void app_toast(App *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->toast, sizeof(a->toast), fmt, ap);
    va_end(ap);
    fafan_ascii_sanitize(a->toast);
    a->toast_until_ns = a->now_ns + fafan_seconds_to_ns(3.6);
}

static void app_bind_pending_audio(App *a)
{
    if (!a->audio_device) {
        return;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && m->has_audio && !m->audio_ready) {
            media_attach_audio(m, a->audio_device);
        }
    }
}

/* Opens the default playback device with SDL's preferred format. Audio
   streams are converted to the device format when they are bound, so a
   device that only does 44.1 kHz or S16 still works. */
static bool app_open_audio(App *a, bool log_failure)
{
    if (a->audio_device) {
        return true;
    }
    if (!a->audio_subsystem) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            if (log_failure) {
                SDL_Log("fafan: audio subsystem unavailable: %s", SDL_GetError());
            }
            return false;
        }
        a->audio_subsystem = true;
    }
    a->audio_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL);
    if (!a->audio_device) {
        if (log_failure) {
            SDL_Log("fafan: audio unavailable: %s", SDL_GetError());
        }
        return false;
    }
    a->audio_ok = true;
    SDL_AudioSpec devspec;
    int sample_frames = 0;
    if (SDL_GetAudioDeviceFormat(a->audio_device, &devspec, &sample_frames)) {
        const char *devname = SDL_GetAudioDeviceName(a->audio_device);
        SDL_Log("fafan: audio=%s device='%s' %d Hz %d ch format=0x%x buffer=%d",
                SDL_GetCurrentAudioDriver(), devname ? devname : "?", devspec.freq,
                devspec.channels, (unsigned)devspec.format, sample_frames);
    } else {
        SDL_Log("fafan: audio=%s", SDL_GetCurrentAudioDriver());
    }
    app_bind_pending_audio(a);
    return true;
}

static void app_stop_test_tone(App *a)
{
    if (a->test_tone) {
        SDL_DestroyAudioStream(a->test_tone);
        a->test_tone = NULL;
    }
    a->test_tone_until_ns = 0;
}

/* Plays a short tone through the same device the clips use. This makes it
   possible to distinguish "no media audio" from "the app is routed to the
   wrong sink" without leaving fafan. */
static void app_play_test_tone(App *a)
{
    app_stop_test_tone(a);
    if (!a->audio_device) {
        app_open_audio(a, false);
    }
    if (!a->audio_device) {
        app_toast(a, "No audio output device");
        return;
    }

    SDL_AudioSpec spec = {SDL_AUDIO_F32, 2, 48000};
    SDL_AudioStream *stream = SDL_CreateAudioStream(&spec, &spec);
    if (!stream) {
        app_toast(a, "Could not create audio stream: %s", SDL_GetError());
        return;
    }
    if (!SDL_BindAudioStream(a->audio_device, stream)) {
        app_toast(a, "Could not bind audio stream: %s", SDL_GetError());
        SDL_DestroyAudioStream(stream);
        return;
    }

    const int frames = 43200; /* 0.9 s at 48 kHz */
    float *samples = (float *)SDL_malloc((size_t)frames * 2u * sizeof(float));
    if (!samples) {
        SDL_DestroyAudioStream(stream);
        app_toast(a, "Out of memory for test tone");
        return;
    }
    for (int i = 0; i < frames; i++) {
        float v = 0.22f * sinf((float)(6.283185307179586 * 440.0 * (double)i / 48000.0));
        samples[i * 2] = v;
        samples[i * 2 + 1] = v;
    }
    if (!SDL_PutAudioStreamData(stream, samples,
                                frames * 2 * (int)sizeof(float))) {
        SDL_free(samples);
        SDL_DestroyAudioStream(stream);
        app_toast(a, "Could not queue test tone: %s", SDL_GetError());
        return;
    }
    SDL_free(samples);
    SDL_SetAudioStreamGain(stream, 1.0f);
    a->test_tone = stream;
    a->test_tone_until_ns = SDL_GetTicksNS() + fafan_seconds_to_ns(1.2);
    const char *devname = SDL_GetAudioDeviceName(a->audio_device);
    app_toast(a, "Test tone: %s", devname ? devname : "default device");
}

void app_add_paths(App *a, const char *const *paths, int count,
                   float sx, float sy, bool has_pos)
{
    if (!a || !paths || count <= 0) {
        return;
    }
    if (!a->audio_device) {
        app_open_audio(a, false);
    }
    if (!has_pos) {
        sx = (float)a->win_w * 0.5f;
        sy = (float)a->win_h * 0.5f;
    }

    StrVec files = {0};
    int dirs_scanned = 0;
    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0]) {
            continue;
        }
        SDL_PathInfo info;
        bool is_dir = SDL_GetPathInfo(paths[i], &info) &&
                      info.type == SDL_PATHTYPE_DIRECTORY;
        if (is_dir) {
            dirs_scanned++;
            SDL_EnumerateDirectory(paths[i], directory_callback, &files);
        } else {
            if (!strvec_push(&files, SDL_strdup(paths[i]))) {
                break;
            }
        }
        if (files.count >= MAX_FILES_PER_BATCH) {
            break;
        }
    }

    if (dirs_scanned > 0 && files.count > 1) {
        qsort(files.items, (size_t)files.count, sizeof(char *), str_ptr_cmp);
    }

    int before = a->item_count;
    int failed = 0;
    char first_error[192] = {0};
    for (int i = 0; i < files.count && i < MAX_FILES_PER_BATCH; i++) {
        char err[192] = {0};
        MediaItem *m = media_open(files.items[i], a->renderer, a->audio_device,
                                  err, (int)sizeof(err));
        if (!m) {
            failed++;
            if (!first_error[0]) {
                fafan_strlcpy(first_error, err[0] ? err : "unknown error",
                              sizeof(first_error));
            }
            SDL_Log("fafan: failed to load '%s': %s", files.items[i],
                    err[0] ? err : "unknown error");
            continue;
        }
        SDL_Log("fafan: loaded '%s' kind=%s duration=%.3f tex=%dx%d audio=%d ready=%d",
                m->name, m->is_video ? "video" : "image", m->duration, m->src_w,
                m->src_h, m->has_audio, m->audio_ready);
        app_append_item(a, m);
    }
    if (a->audio_device) {
        app_bind_pending_audio(a);
    }
    int added = a->item_count - before;
    strvec_free(&files);

    if (added > 0) {
        for (int i = 0; i < a->item_count; i++) {
            a->items[i]->selected = false;
        }
        for (int i = before; i < a->item_count; i++) {
            a->items[i]->selected = true;
        }
        a->anchor = a->items[a->item_count - 1];
        app_arrange_batch(a, before, added, sx, sy);
        update_window_title(a);
        if (!has_pos && before == 0) {
            app_fit_view(a);
        }
    }

    if (added == 0) {
        if (failed > 0) {
            app_toast(a, "Could not open file: %s", first_error);
        } else if (dirs_scanned > 0) {
            app_toast(a, "No media files found in folder");
        } else {
            app_toast(a, "No files to add");
        }
    } else if (failed > 0) {
        app_toast(a, "Added %d item%s, %d failed: %s", added, added == 1 ? "" : "s",
                  failed, first_error);
    } else if (added > 1) {
        app_toast(a, "Added %d items - F fit, S sync videos", added);
    } else {
        app_toast(a, "Added %s", a->items[a->item_count - 1]->name);
    }
}

void app_enqueue_load(App *a, const char *path)
{
    if (!a || !path || !path[0]) {
        return;
    }
    SDL_LockMutex(a->load_mu);
    if (a->load_count < 1024) {
        if (a->load_count == a->load_cap) {
            int ncap = a->load_cap ? a->load_cap * 2 : 8;
            char **npaths = (char **)SDL_realloc(a->load_paths,
                                                 (size_t)ncap * sizeof(char *));
            if (npaths) {
                a->load_paths = npaths;
                a->load_cap = ncap;
            }
        }
        if (a->load_count < a->load_cap) {
            a->load_paths[a->load_count] = SDL_strdup(path);
            if (a->load_paths[a->load_count]) {
                a->load_count++;
            }
        }
    }
    SDL_UnlockMutex(a->load_mu);
}

static void app_flush_dialog_loads(App *a)
{
    char **paths = NULL;
    int count = 0;
    SDL_LockMutex(a->load_mu);
    paths = a->load_paths;
    count = a->load_count;
    a->load_paths = NULL;
    a->load_count = 0;
    a->load_cap = 0;
    SDL_UnlockMutex(a->load_mu);
    if (count > 0) {
        app_add_paths(a, (const char *const *)paths, count,
                      (float)a->win_w * 0.5f, (float)a->win_h * 0.5f, false);
        for (int i = 0; i < count; i++) {
            SDL_free(paths[i]);
        }
        SDL_free(paths);
    }
}

static void app_flush_drop_batch(App *a)
{
    if (a->drop_count == 0) {
        a->drop_active = false;
        return;
    }
    app_add_paths(a, (const char *const *)a->drop_paths, a->drop_count,
                  a->drop_pos_x, a->drop_pos_y, a->drop_has_pos);
    for (int i = 0; i < a->drop_count; i++) {
        SDL_free(a->drop_paths[i]);
    }
    a->drop_count = 0;
    a->drop_active = false;
    a->drop_has_pos = false;
}

static void app_queue_drop(App *a, const char *path, float x, float y)
{
    if (!path) {
        return;
    }
    if (a->drop_count == a->drop_cap) {
        int ncap = a->drop_cap ? a->drop_cap * 2 : 8;
        char **npaths = (char **)SDL_realloc(a->drop_paths,
                                             (size_t)ncap * sizeof(char *));
        if (!npaths) {
            return;
        }
        a->drop_paths = npaths;
        a->drop_cap = ncap;
    }
    char *copy = SDL_strdup(path);
    if (!copy) {
        return;
    }
    a->drop_paths[a->drop_count++] = copy;
    a->drop_pos_x = x;
    a->drop_pos_y = y;
    a->drop_has_pos = true;
    a->drop_deadline_ns = a->now_ns + fafan_seconds_to_ns(0.15);
}

/* ------------------------------------------------------------------------- */
/* Init / shutdown                                                            */
/* ------------------------------------------------------------------------- */

bool app_init(App *a, int width, int height, bool fullscreen)
{
    SDL_zero(*a);
    a->zoom = 1.0f;
    a->next_group_id = 1;
    a->audio_device = 0;
    a->last_frame_ns = SDL_GetTicksNS();

    SDL_SetAppMetadata("fafan", FAFAN_VERSION, "com.alanbahana.fafan-proto");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
        SDL_Log("fafan: SDL_Init failed: %s", SDL_GetError());
        return false;
    }

    SDL_Rect usable;
    if (!fullscreen && !SDL_getenv("FAFAN_NO_SIZE_CLAMP") &&
        SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable)) {
        int maxw = usable.w - 60;
        int maxh = usable.h - 80;
        if (maxw >= 640 && width > maxw) {
            width = maxw;
        }
        if (maxh >= 480 && height > maxh) {
            height = maxh;
        }
    }
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (fullscreen) {
        flags |= SDL_WINDOW_FULLSCREEN;
    }
    a->window = SDL_CreateWindow("fafan", width, height, flags);
    if (!a->window) {
        SDL_Log("fafan: could not create window: %s", SDL_GetError());
        return false;
    }
    a->fullscreen = fullscreen;

    a->renderer = SDL_CreateRenderer(a->window, NULL);
    if (!a->renderer) {
        SDL_Log("fafan: could not create renderer: %s", SDL_GetError());
        return false;
    }
    a->vsync = SDL_SetRenderVSync(a->renderer, 1);
    SDL_SetRenderDrawBlendMode(a->renderer, SDL_BLENDMODE_BLEND);
    SDL_Log("fafan: video=%s renderer=%s", SDL_GetCurrentVideoDriver(),
            SDL_GetRendererName(a->renderer));

    SDL_GetWindowSize(a->window, &a->win_w, &a->win_h);
    int pw = a->win_w;
    int ph = a->win_h;
    SDL_GetWindowSizeInPixels(a->window, &pw, &ph);
    a->pixel_density = a->win_w > 0 ? (float)pw / (float)a->win_w : 1.0f;
    if (a->pixel_density <= 0.0f) {
        a->pixel_density = 1.0f;
    }
    SDL_SetRenderScale(a->renderer, a->pixel_density, a->pixel_density);

    a->pan_x = (float)a->win_w * 0.5f;
    a->pan_y = (float)a->win_h * 0.5f;

    app_open_audio(a, true);

    a->font_ui = font_create(a->renderer, 2);
    a->font_big = font_create(a->renderer, 3);
    a->font_small = font_create(a->renderer, 1);
    if (!a->font_ui || !a->font_big || !a->font_small) {
        SDL_Log("fafan: could not create fonts: %s", SDL_GetError());
        return false;
    }
    a->cursor_default = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    a->cursor_hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    a->cursor_move = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_MOVE);
    a->active_cursor = a->cursor_default;

    a->load_mu = SDL_CreateMutex();
    if (!a->load_mu) {
        return false;
    }

    SDL_SetWindowTitle(a->window, "fafan");
    a->now_ns = SDL_GetTicksNS();

    if (!app_board_dir_init(a)) {
        SDL_Log("fafan: could not prepare board folder: %s", SDL_GetError());
    }

    /* Small QA hooks used by the screenshot script; harmless in normal use. */
    if (SDL_getenv("FAFAN_UI_HELP")) {
        a->show_help = true;
    }
    if (SDL_getenv("FAFAN_UI_DROP")) {
        a->drop_active = true;
        a->drop_x = (float)a->win_w * 0.5f;
        a->drop_y = (float)a->win_h * 0.5f;
        a->drop_last_ns = a->now_ns;
    }

    const char *audio_driver = SDL_GetCurrentAudioDriver();
    if (a->audio_ok && audio_driver &&
        (SDL_strcasecmp(audio_driver, "dummy") == 0 ||
         SDL_strcasecmp(audio_driver, "disk") == 0)) {
        SDL_Log("fafan: warning: audio driver '%s' produces no audible output",
                audio_driver);
        app_toast(a, "Audio driver '%s' produces no sound", audio_driver);
    }
    return true;
}

void app_shutdown(App *a)
{
    app_autosave_update(a, true);
    a->autosave_pending = false;
    a->board_path[0] = '\0';
    if (a->renderer) {
        for (int i = 0; i < a->item_count; i++) {
            media_close(a->items[i]);
        }
        a->item_count = 0;
        SDL_free(a->items);
        a->items = NULL;
    }
    for (int i = 0; i < a->drop_count; i++) {
        SDL_free(a->drop_paths[i]);
    }
    SDL_free(a->drop_paths);
    SDL_free(a->boards);
    a->boards = NULL;
    a->board_count = 0;
    a->board_cap = 0;
    if (a->load_mu) {
        SDL_LockMutex(a->load_mu);
        for (int i = 0; i < a->load_count; i++) {
            SDL_free(a->load_paths[i]);
        }
        SDL_free(a->load_paths);
        a->load_paths = NULL;
        a->load_count = 0;
        SDL_UnlockMutex(a->load_mu);
        SDL_DestroyMutex(a->load_mu);
        a->load_mu = NULL;
    }
    if (a->audio_device) {
        app_stop_test_tone(a);
        SDL_CloseAudioDevice(a->audio_device);
        a->audio_device = 0;
    }
    font_destroy(a->font_ui);
    font_destroy(a->font_big);
    font_destroy(a->font_small);
    SDL_DestroyCursor(a->cursor_default);
    SDL_DestroyCursor(a->cursor_hand);
    SDL_DestroyCursor(a->cursor_move);
    if (a->renderer) {
        SDL_DestroyRenderer(a->renderer);
        a->renderer = NULL;
    }
    if (a->window) {
        if (a->board_rename_active) {
            SDL_StopTextInput(a->window);
        }
        SDL_DestroyWindow(a->window);
        a->window = NULL;
    }
    SDL_Quit();
}

/* ------------------------------------------------------------------------- */
/* Selection and playback actions                                             */
/* ------------------------------------------------------------------------- */

static bool group_has_selected_video(const App *a, int group)
{
    if (group <= 0) {
        return false;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->selected && m->is_video && m->sync_group == group) {
            return true;
        }
    }
    return false;
}

/* Collects the videos a playback command should apply to. If no videos are
   selected, all videos are targeted. With expand_groups, sync group members of
   selected items are included even if they are not selected themselves. */
static int collect_targets(App *a, MediaItem **out, int cap, bool expand_groups)
{
    bool any_selected = false;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->selected) {
            any_selected = true;
            break;
        }
    }
    int n = 0;
    for (int i = 0; i < a->item_count && n < cap; i++) {
        MediaItem *m = a->items[i];
        if (!m->is_video) {
            continue;
        }
        bool include = !any_selected || m->selected;
        if (!include && expand_groups && group_has_selected_video(a, m->sync_group)) {
            include = true;
        }
        if (include) {
            out[n++] = m;
        }
    }
    return n;
}

static int collect_group_targets(App *a, MediaItem *item, MediaItem **out, int cap)
{
    int n = 0;
    if (!item || !item->is_video || cap <= 0) {
        return 0;
    }
    out[n++] = item;
    if (item->sync_group > 0) {
        for (int i = 0; i < a->item_count && n < cap; i++) {
            MediaItem *m = a->items[i];
            if (m != item && m->is_video && m->sync_group == item->sync_group) {
                out[n++] = m;
            }
        }
    }
    return n;
}

static void app_prune_groups(App *a)
{
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->sync_group > 0 && app_group_size(a, m->sync_group) < 2) {
            m->sync_group = 0;
        }
    }
}

void app_clear_selection(App *a)
{
    for (int i = 0; i < a->item_count; i++) {
        a->items[i]->selected = false;
    }
    a->anchor = NULL;
}

void app_select_all(App *a)
{
    for (int i = 0; i < a->item_count; i++) {
        a->items[i]->selected = true;
    }
    if (a->item_count > 0) {
        a->anchor = a->items[a->item_count - 1];
    }
}

static void set_targets_playing(App *a, MediaItem **targets, int n, bool playing)
{
    if (playing && !a->audio_device) {
        app_open_audio(a, false);
    }
    uint64_t now = SDL_GetTicksNS();
    for (int i = 0; i < n; i++) {
        MediaItem *m = targets[i];
        m->playing = playing;
        m->tick_ns = now;
        media_playback_changed(m, playing);
    }
}

void app_toggle_playback(App *a)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    if (n == 0) {
        SDL_free(targets);
        if (app_selected_count(a) > 0) {
            app_toast(a, "No videos selected");
        }
        return;
    }
    bool any_playing = false;
    for (int i = 0; i < n; i++) {
        if (targets[i]->playing) {
            any_playing = true;
            break;
        }
    }
    set_targets_playing(a, targets, n, !any_playing);
    SDL_free(targets);
}

void app_set_playback(App *a, bool playing)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    if (n > 0) {
        set_targets_playing(a, targets, n, playing);
    }
    SDL_free(targets);
}

static void seek_group_to(App *a, MediaItem *item, double target, bool preview)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_group_targets(a, item, targets, a->item_count);
    for (int i = 0; i < n; i++) {
        MediaItem *m = targets[i];
        double t = target;
        if (m->duration > 0.0 && t > m->duration) {
            t = m->duration;
        }
        if (t < 0.0) {
            t = 0.0;
        }
        m->time = t;
        m->tick_ns = a->now_ns;
        if (preview) {
            media_request_seek_preview(m, t);
        } else {
            media_request_seek(m, t);
        }
    }
    SDL_free(targets);
}

void app_seek_selected(App *a, double seconds)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    for (int i = 0; i < n; i++) {
        MediaItem *m = targets[i];
        double t = seconds;
        if (m->duration > 0.0 && t > m->duration) {
            t = m->duration;
        }
        if (t < 0.0) {
            t = 0.0;
        }
        m->time = t;
        m->tick_ns = a->now_ns;
        media_request_seek(m, t);
    }
    SDL_free(targets);
}

void app_seek_relative(App *a, double delta)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    if (n == 0) {
        SDL_free(targets);
        return;
    }
    /* Compute all new times from the old ones first. Group members share the
       first member's base time so a clamped short clip cannot desync the rest
       of its group. */
    double *new_times = (double *)SDL_malloc((size_t)n * sizeof(double));
    if (!new_times) {
        SDL_free(targets);
        return;
    }
    for (int i = 0; i < n; i++) {
        MediaItem *m = targets[i];
        double base = m->time;
        if (m->sync_group > 0) {
            for (int j = 0; j < n; j++) {
                if (targets[j]->sync_group == m->sync_group) {
                    base = targets[j]->time;
                    break;
                }
            }
        }
        double t = base + delta;
        if (t < 0.0) {
            t = 0.0;
        }
        if (m->duration > 0.0 && t > m->duration) {
            t = m->duration;
        }
        new_times[i] = t;
    }
    for (int i = 0; i < n; i++) {
        targets[i]->time = new_times[i];
        targets[i]->tick_ns = a->now_ns;
        media_request_seek(targets[i], new_times[i]);
    }
    SDL_free(new_times);
    SDL_free(targets);
}

void app_step_frame(App *a, int direction)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    if (n == 0) {
        SDL_free(targets);
        return;
    }
    MediaItem *ref = (a->anchor && a->anchor->is_video && a->anchor->selected) ? a->anchor
                                                                              : targets[0];
    double ref_t = ref->shown_time;
    if (!ref->tex_ready) {
        ref_t = ref->time;
    }
    double step = 1.0 / (ref->fps > 0.01 ? ref->fps : 30.0);
    int ref_frames = app_frame_count(ref);
    double group_t = ref_t + (double)direction * step;
    if (ref_frames > 0) {
        int frame = app_frame_index_at(ref, ref_t) + direction;
        if (frame < 0) {
            frame = 0;
        }
        if (frame >= ref_frames) {
            frame = ref_frames - 1;
        }
        group_t = app_frame_time(ref, frame);
    }
    uint64_t now = SDL_GetTicksNS();

    for (int i = 0; i < n; i++) {
        MediaItem *m = targets[i];
        bool same_group = (m == ref) || (ref->sync_group > 0 && m->sync_group == ref->sync_group);
        double t;
        if (same_group) {
            t = group_t;
        } else {
            double base = m->tex_ready ? m->shown_time : m->time;
            int frames = app_frame_count(m);
            if (frames > 0) {
                int frame = app_frame_index_at(m, base) + direction;
                if (frame < 0) {
                    frame = 0;
                }
                if (frame >= frames) {
                    frame = frames - 1;
                }
                t = app_frame_time(m, frame);
            } else {
                t = base + (double)direction * step;
            }
        }
        if (t < 0.0) {
            t = 0.0;
        }
        if (m->duration > 0.0 && t > m->duration) {
            t = m->duration;
        }
        m->playing = false;
        m->tick_ns = now;
        media_playback_changed(m, false);
        m->time = t;
        media_request_seek(m, t);
    }
    SDL_free(targets);
}

void app_sync_selected(App *a, bool to_zero)
{
    MediaItem **videos = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!videos) {
        return;
    }
    int n = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->selected && a->items[i]->is_video) {
            videos[n++] = a->items[i];
        }
    }
    if (n < 2) {
        SDL_free(videos);
        app_toast(a, "Select two or more videos to sync");
        return;
    }
    MediaItem *anchor = a->anchor;
    if (!anchor || !anchor->selected || !anchor->is_video) {
        anchor = videos[0];
    }

    /* The time anchor is not necessarily a clip with usable audio. Pick the
       anchor when it can play sound, otherwise the first audio-ready member
       so syncing a silent animatic against a soundtrack does not silence the
       whole group. */
    MediaItem *audio_anchor = NULL;
    if (anchor->has_audio && anchor->audio_ready) {
        audio_anchor = anchor;
    }
    for (int i = 0; i < n && !audio_anchor; i++) {
        if (videos[i]->has_audio && videos[i]->audio_ready) {
            audio_anchor = videos[i];
        }
    }
    if (!audio_anchor) {
        if (anchor->has_audio) {
            audio_anchor = anchor;
        } else {
            for (int i = 0; i < n; i++) {
                if (videos[i]->has_audio) {
                    audio_anchor = videos[i];
                    break;
                }
            }
        }
    }

    double target = to_zero ? 0.0 : anchor->time;
    bool playing = anchor->playing;
    int group = a->next_group_id++;
    uint64_t now = SDL_GetTicksNS();

    for (int i = 0; i < n; i++) {
        MediaItem *m = videos[i];
        double t = target;
        if (m->duration > 0.0 && t > m->duration) {
            t = m->duration;
        }
        m->sync_group = group;
        m->time = t;
        m->tick_ns = now;
        m->playing = playing;
        if (m->has_audio) {
            m->muted = (m != audio_anchor);
        }
        media_apply_mute(m);
        if (playing) {
            media_playback_changed(m, true);
        } else {
            media_request_seek(m, t);
        }
    }
    app_prune_groups(a);
    a->anchor = anchor;

    char tbuf[32];
    fafan_format_time(target, tbuf, sizeof(tbuf));
    if (audio_anchor && audio_anchor->audio_ready) {
        if (audio_anchor == anchor) {
            app_toast(a, "Synced %d videos at %s (anchor audio only - M to unmute)", n,
                      tbuf);
        } else {
            app_toast(a, "Synced %d videos at %s (audio: %s - M to unmute)", n, tbuf,
                      audio_anchor->name);
        }
    } else if (audio_anchor) {
        app_toast(a, "Synced %d videos at %s (no audio output)", n, tbuf);
    } else {
        app_toast(a, "Synced %d videos at %s", n, tbuf);
    }
    SDL_free(videos);
}

void app_unsync_selected(App *a)
{
    int n = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->selected && m->is_video && m->sync_group > 0) {
            m->sync_group = 0;
            n++;
        }
    }
    app_prune_groups(a);
    if (n > 0) {
        app_toast(a, "Unlinked %d video%s", n, n == 1 ? "" : "s");
    } else {
        app_toast(a, "No linked videos selected");
    }
}

void app_toggle_loop_selected(App *a)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, true);
    if (n == 0) {
        SDL_free(targets);
        return;
    }
    bool new_loop = !targets[0]->loop;
    for (int i = 0; i < n; i++) {
        targets[i]->loop = new_loop;
    }
    app_toast(a, "Loop %s for %d video%s", new_loop ? "on" : "off", n, n == 1 ? "" : "s");
    SDL_free(targets);
}

void app_toggle_mute_selected(App *a)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = collect_targets(a, targets, a->item_count, false);
    int n_audio = 0;
    int n_ready = 0;
    bool any_unmuted = false;
    for (int i = 0; i < n; i++) {
        if (targets[i]->has_audio) {
            n_audio++;
            if (targets[i]->audio_ready) {
                n_ready++;
            }
            if (!targets[i]->muted) {
                any_unmuted = true;
            }
        }
    }
    if (n_audio == 0) {
        SDL_free(targets);
        app_toast(a, "Selected videos have no audio");
        return;
    }
    bool mute = any_unmuted;
    for (int i = 0; i < n; i++) {
        if (!targets[i]->has_audio) {
            continue;
        }
        targets[i]->muted = mute;
        media_apply_mute(targets[i]);
    }
    if (n_ready == 0) {
        app_toast(a, "No audio output device");
    } else {
        app_toast(a, "%sd %d video%s", mute ? "Mute" : "Unmute", n_audio,
                  n_audio == 1 ? "" : "s");
    }
    SDL_free(targets);
}

void app_delete_selected(App *a)
{
    int removed = 0;
    int w = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->selected) {
            if (m == a->hover) {
                a->hover = NULL;
            }
            if (m == a->anchor) {
                a->anchor = NULL;
            }
            if (m == a->drag_item) {
                a->drag_item = NULL;
                a->drag = DRAG_NONE;
            }
            media_close(m);
            removed++;
        } else {
            a->items[w++] = m;
        }
    }
    a->item_count = w;
    if (removed > 0) {
        app_prune_groups(a);
        if (!a->anchor) {
            for (int i = a->item_count - 1; i >= 0; i--) {
                if (a->items[i]->selected) {
                    a->anchor = a->items[i];
                    break;
                }
            }
        }
        update_window_title(a);
        app_toast(a, "Removed %d item%s", removed, removed == 1 ? "" : "s");
        if (a->item_count == 0) {
            a->anchor = NULL;
        }
    }
}

/* ------------------------------------------------------------------------- */
/* View                                                                       */
/* ------------------------------------------------------------------------- */

void app_zoom_at(App *a, float new_zoom, float sx, float sy)
{
    new_zoom = fafan_clampf(new_zoom, ZOOM_MIN, ZOOM_MAX);
    float old = a->zoom;
    if (fabsf(new_zoom - old) < 1e-6f) {
        return;
    }
    a->pan_x = sx - (sx - a->pan_x) * (new_zoom / old);
    a->pan_y = sy - (sy - a->pan_y) * (new_zoom / old);
    a->zoom = new_zoom;
}

void app_fit_view(App *a)
{
    if (a->item_count == 0) {
        a->zoom = 1.0f;
        a->pan_x = (float)a->win_w * 0.5f;
        a->pan_y = (float)a->win_h * 0.5f;
        return;
    }
    bool any_sel = app_selected_count(a) > 0;
    bool have = false;
    float minx = 0, miny = 0, maxx = 0, maxy = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (any_sel && !m->selected) {
            continue;
        }
        if (!have) {
            minx = m->x;
            miny = m->y;
            maxx = m->x + m->w;
            maxy = m->y + m->h;
            have = true;
        } else {
            minx = fminf(minx, m->x);
            miny = fminf(miny, m->y);
            maxx = fmaxf(maxx, m->x + m->w);
            maxy = fmaxf(maxy, m->y + m->h);
        }
    }
    if (!have) {
        return;
    }
    float pad = 50.0f;
    float top_bar = 44.0f;
    float bottom_bar = 30.0f;
    float avail_w = (float)a->win_w - pad * 2.0f;
    float avail_h = (float)a->win_h - top_bar - bottom_bar - pad * 2.0f;
    if (avail_w < 80.0f) {
        avail_w = 80.0f;
    }
    if (avail_h < 80.0f) {
        avail_h = 80.0f;
    }
    float bw = fmaxf(maxx - minx, 1.0f);
    float bh = fmaxf(maxy - miny, 1.0f);
    float z = fminf(avail_w / bw, avail_h / bh);
    z = fafan_clampf(z, ZOOM_MIN, 1.6f);
    a->zoom = z;
    float cx = (minx + maxx) * 0.5f;
    float cy = (miny + maxy) * 0.5f;
    float center_y = (top_bar + ((float)a->win_h - bottom_bar)) * 0.5f;
    a->pan_x = (float)a->win_w * 0.5f - cx * z;
    a->pan_y = center_y - cy * z;
}

void app_toggle_fullscreen(App *a)
{
    a->fullscreen = !a->fullscreen;
    if (!SDL_SetWindowFullscreen(a->window, a->fullscreen)) {
        a->fullscreen = !a->fullscreen;
        app_toast(a, "Fullscreen failed: %s", SDL_GetError());
    }
}

/* ------------------------------------------------------------------------- */
/* Board files                                                              */
/* ------------------------------------------------------------------------- */

static void app_clear_board(App *a)
{
    for (int i = 0; i < a->item_count; i++) {
        media_close(a->items[i]);
    }
    SDL_free(a->items);
    a->items = NULL;
    a->item_count = 0;
    a->item_cap = 0;
    a->anchor = NULL;
    a->hover = NULL;
    a->drag_item = NULL;
    a->drag = DRAG_NONE;
    a->drag_moved = false;
    a->next_group_id = 1;
    a->board_path[0] = '\0';
    a->autosave_signature = app_board_signature(a);
    a->autosave_pending = false;
    a->autosave_due_ns = 0;
    update_window_title(a);
}

static void path_relative_to_dir(const char *base_dir, const char *path, char *out,
                                 size_t outlen)
{
    if (!out || outlen == 0) {
        return;
    }
    out[0] = '\0';
    if (!base_dir || !base_dir[0] || !path) {
        return;
    }
    size_t n = strlen(base_dir);
    while (n > 0 && (base_dir[n - 1] == '/' || base_dir[n - 1] == '\\')) {
        n--;
    }
    if (strncmp(path, base_dir, n) != 0) {
        return;
    }
    const char *rest = path + n;
    if (*rest != '\0' && *rest != '/' && *rest != '\\') {
        return;
    }
    while (*rest == '/' || *rest == '\\') {
        rest++;
    }
    if (*rest) {
        fafan_strlcpy(out, rest, outlen);
    }
}

static uint64_t board_hash_bytes(uint64_t h, const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t board_hash_u64(uint64_t h, uint64_t v)
{
    return board_hash_bytes(h, &v, sizeof(v));
}

static uint64_t board_hash_float(uint64_t h, float v)
{
    uint32_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return board_hash_u64(h, bits);
}

static uint64_t board_hash_double(uint64_t h, double v)
{
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return board_hash_u64(h, bits);
}

static uint64_t app_board_signature(const App *a)
{
    uint64_t h = 1469598103934665603ull;
    h = board_hash_u64(h, (uint64_t)a->item_count);
    h = board_hash_float(h, a->zoom);
    h = board_hash_float(h, a->pan_x);
    h = board_hash_float(h, a->pan_y);
    for (int i = 0; i < a->item_count; i++) {
        const MediaItem *m = a->items[i];
        const char *path = m->path ? m->path : "";
        h = board_hash_bytes(h, path, strlen(path));
        h = board_hash_u64(h, (uint64_t)(unsigned char)0x1e);
        h = board_hash_float(h, m->x);
        h = board_hash_float(h, m->y);
        h = board_hash_float(h, m->scale);
        h = board_hash_u64(h, m->loop ? 1u : 0u);
        h = board_hash_u64(h, m->muted ? 1u : 0u);
        h = board_hash_u64(h, (uint64_t)(m->sync_group < 0 ? 0 : m->sync_group));
        h = board_hash_u64(h, m == a->anchor ? 1u : 0u);
        h = board_hash_double(h, m->time);
    }
    return h;
}

static bool app_save_board_ex(App *a, const char *path, bool notify)
{
    if (!a || !path || !path[0]) {
        return false;
    }
    char final_path[BOARD_PATH_CAP];
    if (fafan_has_board_extension(path)) {
        fafan_strlcpy(final_path, path, sizeof(final_path));
    } else {
        SDL_snprintf(final_path, sizeof(final_path), "%s.fafan", path);
    }

    char board_abs[BOARD_PATH_CAP];
    char board_dir[BOARD_PATH_CAP];
    fafan_path_absolute(final_path, board_abs, sizeof(board_abs));
    fafan_path_dirname(board_abs, board_dir, sizeof(board_dir));

    char tmp_path[BOARD_PATH_CAP + 8];
    SDL_snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", final_path);

    SDL_IOStream *io = SDL_IOFromFile(tmp_path, "wb");
    if (!io) {
        if (notify) {
            app_toast(a, "Could not save board: %s", SDL_GetError());
        } else {
            SDL_Log("fafan: autosave failed to open '%s': %s", tmp_path,
                    SDL_GetError());
        }
        return false;
    }

    bool ok = true;
    if (SDL_IOprintf(io, "fafan-board 1\n") == 0) {
        ok = false;
    }
    if (SDL_IOprintf(io, "view %.6f %.6f %.6f\n", a->zoom, a->pan_x, a->pan_y) == 0) {
        ok = false;
    }

    char abs[BOARD_PATH_CAP];
    char rel[BOARD_PATH_CAP];
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        fafan_path_absolute(m->path, abs, sizeof(abs));
        path_relative_to_dir(board_dir, abs, rel, sizeof(rel));
        if (SDL_IOprintf(io,
                         "item %.6f %.6f %.6f %d %d %d %d %.6f\t%s\t%s\n",
                         (double)m->x, (double)m->y, (double)m->scale,
                         m->loop ? 1 : 0, m->muted ? 1 : 0, m->sync_group,
                         m == a->anchor ? 1 : 0, m->time, rel, abs) == 0) {
            ok = false;
        }
    }
    if (!SDL_CloseIO(io)) {
        ok = false;
    }
    if (!ok) {
        SDL_RemovePath(tmp_path);
        if (notify) {
            app_toast(a, "Save failed: %s", SDL_GetError());
        } else {
            SDL_Log("fafan: autosave failed for '%s': %s", final_path,
                    SDL_GetError());
        }
        return false;
    }
    if (!SDL_RenamePath(tmp_path, final_path)) {
        SDL_RemovePath(final_path);
        if (!SDL_RenamePath(tmp_path, final_path)) {
            SDL_RemovePath(tmp_path);
            if (notify) {
                app_toast(a, "Save failed: %s", SDL_GetError());
            } else {
                SDL_Log("fafan: autosave rename failed for '%s': %s", final_path,
                        SDL_GetError());
            }
            return false;
        }
    }

    fafan_strlcpy(a->board_path, final_path, sizeof(a->board_path));
    update_window_title(a);
    a->autosave_signature = app_board_signature(a);
    a->autosave_pending = false;
    a->autosave_due_ns = 0;
    if (notify) {
        char label[BOARD_NAME_CAP];
        app_board_label(a->board_path, label, sizeof(label));
        SDL_Log("fafan: saved board '%s' (%d items)", final_path, a->item_count);
        app_toast(a, "Saved board: %s", label);
    }
    return true;
}

bool app_save_board(App *a, const char *path)
{
    return app_save_board_ex(a, path, true);
}

static void app_autosave_update(App *a, bool force)
{
    if (!a) {
        return;
    }
    uint64_t signature = app_board_signature(a);
    if (signature != a->autosave_signature) {
        a->autosave_signature = signature;
        if (!a->autosave_pending) {
            a->autosave_due_ns = a->now_ns + fafan_seconds_to_ns(0.5);
        }
        a->autosave_pending = true;
    }
    if (!a->autosave_pending || !a->board_path[0]) {
        return;
    }
    if (!force && a->now_ns < a->autosave_due_ns) {
        return;
    }
    if (app_save_board_ex(a, a->board_path, false)) {
        a->autosave_pending = false;
        a->autosave_due_ns = 0;
        a->autosave_signature = app_board_signature(a);
    } else {
        a->autosave_due_ns = a->now_ns + fafan_seconds_to_ns(2.0);
    }
}

bool app_load_board(App *a, const char *path)
{
    if (!a || !path || !path[0]) {
        return false;
    }
    char path_copy[BOARD_PATH_CAP];
    fafan_strlcpy(path_copy, path, sizeof(path_copy));
    path = path_copy;
    size_t len = 0;
    char *data = (char *)SDL_LoadFile(path, &len);
    if (!data) {
        app_toast(a, "Could not open board: %s", SDL_GetError());
        return false;
    }
    if (len == 0 || len > BOARD_MAX_BYTES) {
        SDL_free(data);
        app_toast(a, "Invalid board file");
        return false;
    }

    /* The first non-blank line must be the header. Do this before clearing
       the current board so a bad file cannot wipe the board. */
    char *scan = data;
    while (*scan == '\r' || *scan == '\n' || *scan == ' ' || *scan == '\t') {
        scan++;
    }
    int version = 0;
    if (sscanf(scan, "fafan-board %d", &version) != 1 || version != 1) {
        SDL_free(data);
        app_toast(a, "Not a fafan board file");
        return false;
    }

    app_clear_board(a);

    char board_abs[BOARD_PATH_CAP];
    char board_dir[BOARD_PATH_CAP];
    fafan_path_absolute(path, board_abs, sizeof(board_abs));
    fafan_path_dirname(board_abs, board_dir, sizeof(board_dir));

    double view_zoom = 1.0;
    double view_pan_x = 0.0;
    double view_pan_y = 0.0;
    bool have_view = false;
    MediaItem *anchor_item = NULL;
    int missing = 0;
    uint64_t now = SDL_GetTicksNS();

    char *cursor = data;
    while (*cursor) {
        char *line = cursor;
        char *nl = strchr(cursor, '\n');
        if (nl) {
            *nl = '\0';
            cursor = nl + 1;
        } else {
            cursor += strlen(cursor);
        }
        size_t line_len = strlen(line);
        if (line_len > 0 && line[line_len - 1] == '\r') {
            line[line_len - 1] = '\0';
        }
        if (!line[0] || line[0] == '#') {
            continue;
        }
        if (strncmp(line, "fafan-board", 11) == 0) {
            continue;
        }
        if (sscanf(line, "view %lf %lf %lf", &view_zoom, &view_pan_x,
                   &view_pan_y) == 3) {
            have_view = true;
            continue;
        }
        if (strncmp(line, "item ", 5) != 0) {
            continue;
        }

        double x = 0.0, y = 0.0, scale = 1.0, t = 0.0;
        int loop = 0, muted = 0, group = 0, is_anchor = 0, used = 0;
        int got = sscanf(line, "item %lf %lf %lf %d %d %d %d %lf%n", &x, &y,
                         &scale, &loop, &muted, &group, &is_anchor, &t, &used);
        if (got != 8) {
            SDL_Log("fafan: skipping malformed board item");
            continue;
        }
        if (!fafan_isfinite(x) || !fafan_isfinite(y) || !fafan_isfinite(scale) ||
            !fafan_isfinite(t)) {
            SDL_Log("fafan: skipping board item with invalid numbers");
            continue;
        }
        const char *rest = line + used;
        if (*rest == '\t') {
            rest++;
        } else {
            while (*rest == ' ' || *rest == '\t') {
                rest++;
            }
        }
        const char *tab = strchr(rest, '\t');
        char rel[BOARD_PATH_CAP];
        char abs[BOARD_PATH_CAP];
        rel[0] = '\0';
        abs[0] = '\0';
        if (tab) {
            size_t rel_len = (size_t)(tab - rest);
            if (rel_len >= sizeof(rel)) {
                rel_len = sizeof(rel) - 1;
            }
            memcpy(rel, rest, rel_len);
            rel[rel_len] = '\0';
            fafan_strlcpy(abs, tab + 1, sizeof(abs));
        } else {
            fafan_strlcpy(abs, rest, sizeof(abs));
        }

        char resolved[BOARD_PATH_CAP];
        resolved[0] = '\0';
        SDL_PathInfo info;
        bool found = false;
        if (rel[0]) {
            fafan_path_join(board_dir, rel, resolved, sizeof(resolved));
            if (SDL_GetPathInfo(resolved, &info)) {
                found = true;
            }
        }
        if (!found && abs[0]) {
            char abs_path[BOARD_PATH_CAP];
            fafan_path_absolute(abs, abs_path, sizeof(abs_path));
            if (SDL_GetPathInfo(abs_path, &info)) {
                fafan_strlcpy(resolved, abs_path, sizeof(resolved));
                found = true;
            }
        }
        if (!found) {
            SDL_Log("fafan: board item missing: %s", abs[0] ? abs : rel);
            missing++;
            continue;
        }

        char err[192] = {0};
        MediaItem *m = media_open(resolved, a->renderer, a->audio_device, err,
                                  (int)sizeof(err));
        if (!m) {
            SDL_Log("fafan: could not load board item '%s': %s", resolved,
                    err[0] ? err : "unknown error");
            missing++;
            continue;
        }
        float sc = (float)scale;
        if (!(sc > 0.01f) || sc > 100.0f) {
            sc = 1.0f;
        }
        m->x = (float)x;
        m->y = (float)y;
        m->scale = sc;
        m->w = m->base_w * sc;
        m->h = m->base_h * sc;
        m->loop = loop != 0;
        m->muted = muted != 0;
        m->sync_group = group > 0 ? group : 0;
        if (m->sync_group >= a->next_group_id) {
            a->next_group_id = m->sync_group + 1;
        }
        double mt = t;
        if (mt < 0.0) {
            mt = 0.0;
        }
        if (m->duration > 0.0 && mt > m->duration) {
            mt = m->duration;
        }
        m->time = mt;
        m->tick_ns = now;
        int before = a->item_count;
        app_append_item(a, m);
        if (a->item_count == before) {
            missing++;
            continue;
        }
        media_apply_mute(m);
        media_request_seek(m, mt);
        if (is_anchor) {
            anchor_item = m;
        }
    }
    SDL_free(data);

    app_prune_groups(a);
    app_clear_selection(a);
    a->anchor = anchor_item;
    a->hover = NULL;
    a->drag = DRAG_NONE;
    a->drag_item = NULL;

    if (have_view && fafan_isfinite(view_zoom) && fafan_isfinite(view_pan_x) &&
        fafan_isfinite(view_pan_y)) {
        a->zoom = fafan_clampf((float)view_zoom, ZOOM_MIN, ZOOM_MAX);
        a->pan_x = (float)view_pan_x;
        a->pan_y = (float)view_pan_y;
    } else {
        app_fit_view(a);
    }

    fafan_strlcpy(a->board_path, path, sizeof(a->board_path));
    update_window_title(a);
    SDL_Log("fafan: opened board '%s' (%d items, %d missing)", path,
            a->item_count, missing);
    char label[BOARD_NAME_CAP];
    app_board_label(path, label, sizeof(label));
    if (missing > 0) {
        app_toast(a, "Opened board: %s - %d item%s, %d missing", label,
                  a->item_count, a->item_count == 1 ? "" : "s", missing);
    } else {
        app_toast(a, "Opened board: %s - %d item%s", label, a->item_count,
                  a->item_count == 1 ? "" : "s");
    }
    a->autosave_signature = app_board_signature(a);
    a->autosave_pending = false;
    a->autosave_due_ns = 0;
    return true;
}

/* ------------------------------------------------------------------------- */
/* Boards                                                                   */
/* ------------------------------------------------------------------------- */

static bool app_boards_base_dir(char *out, size_t outlen)
{
    if (!out || outlen == 0) {
        return false;
    }
    out[0] = '\0';

    char base[BOARD_PATH_CAP];
    base[0] = '\0';
#if defined(_WIN32)
    const char *local = SDL_getenv("LOCALAPPDATA");
    if (!local || !local[0]) {
        local = SDL_getenv("APPDATA");
    }
    if (local && local[0]) {
        fafan_strlcpy(base, local, sizeof(base));
    }
#elif defined(__APPLE__)
    const char *home = SDL_getenv("HOME");
    if (home && home[0]) {
        SDL_snprintf(base, sizeof(base), "%s/Library/Application Support", home);
    }
#else
    const char *xdg = SDL_getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        fafan_strlcpy(base, xdg, sizeof(base));
    } else {
        const char *home = SDL_getenv("HOME");
        if (home && home[0]) {
            SDL_snprintf(base, sizeof(base), "%s/.local/share", home);
        }
    }
#endif

    if (!base[0]) {
        char *pref = SDL_GetPrefPath("com.alanbahana", "fafan-proto");
        if (!pref) {
            return false;
        }
        fafan_path_join(pref, "saves", out, outlen);
        SDL_free(pref);
        return true;
    }

    size_t n = strlen(base);
    while (n > 1 && (base[n - 1] == '/' || base[n - 1] == '\\')) {
        n--;
    }
#if defined(_WIN32)
    SDL_snprintf(out, outlen, "%.*s\\com.alanbahana.fafan-proto\\saves", (int)n, base);
#else
    SDL_snprintf(out, outlen, "%.*s/com.alanbahana.fafan-proto/saves", (int)n, base);
#endif
    return out[0] != '\0';
}

static bool app_board_dir_init(App *a)
{
    char dir[BOARD_PATH_CAP];
    if (!app_boards_base_dir(dir, sizeof(dir)) || !dir[0]) {
        return false;
    }
    if (!SDL_CreateDirectory(dir)) {
        SDL_Log("fafan: could not create board folder '%s': %s", dir,
                SDL_GetError());
        return false;
    }
    fafan_strlcpy(a->board_dir, dir, sizeof(a->board_dir));
    return true;
}

void app_board_label(const char *path, char *out, size_t outlen)
{
    if (!out || outlen == 0) {
        return;
    }
    out[0] = '\0';
    if (!path || !path[0]) {
        return;
    }
    const char *base = fafan_basename(path);
    size_t n = strlen(base);
    if (n > 6 && SDL_strcasecmp(base + n - 6, ".fafan") == 0) {
        n -= 6;
    }
    if (n >= outlen) {
        n = outlen - 1;
    }
    memcpy(out, base, n);
    out[n] = '\0';
    if (!out[0]) {
        fafan_strlcpy(out, "Board", outlen);
    }
}

bool app_board_path_equal(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
#if defined(_WIN32)
    while (*a && *b) {
        char ca = *a == '\\' ? '/' : *a;
        char cb = *b == '\\' ? '/' : *b;
        if (tolower((unsigned char)ca) != tolower((unsigned char)cb)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
#else
    return strcmp(a, b) == 0;
#endif
}

typedef struct BoardVec {
    BoardEntry *items;
    int count;
    int cap;
} BoardVec;

static bool board_vec_push(BoardVec *v, const BoardEntry *entry)
{
    if (v->count == v->cap) {
        int ncap = v->cap ? v->cap * 2 : 16;
        BoardEntry *nitems = (BoardEntry *)SDL_realloc(
            v->items, (size_t)ncap * sizeof(BoardEntry));
        if (!nitems) {
            return false;
        }
        v->items = nitems;
        v->cap = ncap;
    }
    v->items[v->count++] = *entry;
    return true;
}

static SDL_EnumerationResult SDLCALL board_dir_callback(void *userdata,
                                                           const char *dirname,
                                                           const char *fname)
{
    BoardVec *vec = (BoardVec *)userdata;
    if (!fname || !fafan_has_board_extension(fname)) {
        return SDL_ENUM_CONTINUE;
    }
    char full[BOARD_PATH_CAP];
    fafan_path_join(dirname, fname, full, sizeof(full));
    SDL_PathInfo info;
    if (!SDL_GetPathInfo(full, &info) || info.type != SDL_PATHTYPE_FILE) {
        return SDL_ENUM_CONTINUE;
    }
    BoardEntry entry;
    SDL_zero(entry);
    fafan_strlcpy(entry.path, full, sizeof(entry.path));
    app_board_label(full, entry.name, sizeof(entry.name));
    entry.mtime_ns = info.modify_time;
    board_vec_push(vec, &entry);
    return SDL_ENUM_CONTINUE;
}

static int board_entry_cmp(const void *pa, const void *pb)
{
    const BoardEntry *a = (const BoardEntry *)pa;
    const BoardEntry *b = (const BoardEntry *)pb;
    if (a->mtime_ns != b->mtime_ns) {
        return a->mtime_ns < b->mtime_ns ? 1 : -1;
    }
    return strcmp(a->name, b->name);
}

void app_refresh_boards(App *a)
{
    if (!a) {
        return;
    }
    a->board_count = 0;
    if (!a->board_dir[0]) {
        SDL_free(a->boards);
        a->boards = NULL;
        a->board_cap = 0;
        return;
    }

    BoardVec vec = {0};
    SDL_EnumerateDirectory(a->board_dir, board_dir_callback, &vec);
    if (vec.count > 1) {
        qsort(vec.items, (size_t)vec.count, sizeof(BoardEntry), board_entry_cmp);
    }

    SDL_free(a->boards);
    a->boards = vec.items;
    a->board_count = vec.count;
    a->board_cap = vec.cap;

    int rows = app_board_menu_visible_rows(a);
    int max_scroll = a->board_count > rows ? a->board_count - rows : 0;
    a->board_menu_scroll = fafan_clampi(a->board_menu_scroll, 0, max_scroll);
}

static void app_make_board_path(App *a, char *out, size_t outlen)
{
    out[0] = '\0';
    for (int n = 1; n < 10000; n++) {
        char filename[BOARD_NAME_CAP];
        SDL_snprintf(filename, sizeof(filename), "board %d.fafan", n);
        fafan_path_join(a->board_dir, filename, out, outlen);
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(out, &info)) {
            return;
        }
    }
    out[0] = '\0';
}

void app_save_board_current(App *a)
{
    if (!a) {
        return;
    }
    if (a->board_path[0]) {
        if (app_save_board(a, a->board_path)) {
            app_refresh_boards(a);
        }
        return;
    }
    if (!a->board_dir[0] || !SDL_CreateDirectory(a->board_dir)) {
        app_toast(a, "Could not save board: %s", SDL_GetError());
        return;
    }
    char path[BOARD_PATH_CAP];
    app_make_board_path(a, path, sizeof(path));
    if (path[0] && app_save_board(a, path)) {
        app_refresh_boards(a);
    }
}

/* Persists the current board before replacing it. An unsaved board that has
   content gets its own board instead of being discarded. */
static bool app_save_current_before_switch(App *a)
{
    if (a->board_path[0]) {
        return app_save_board(a, a->board_path);
    }
    if (a->item_count > 0) {
        app_save_board_current(a);
        return a->board_path[0] != '\0';
    }
    return true;
}

void app_save_board_as_new(App *a)
{
    if (!a) {
        return;
    }
    if (!a->board_dir[0] || !SDL_CreateDirectory(a->board_dir)) {
        app_toast(a, "Could not save board: %s", SDL_GetError());
        return;
    }
    char path[BOARD_PATH_CAP];
    app_make_board_path(a, path, sizeof(path));
    if (path[0] && app_save_board(a, path)) {
        app_refresh_boards(a);
    }
}

void app_new_board(App *a)
{
    if (!a) {
        return;
    }
    if (!a->board_dir[0] || !SDL_CreateDirectory(a->board_dir)) {
        app_toast(a, "Could not create board: %s", SDL_GetError());
        return;
    }
    if (!app_save_current_before_switch(a)) {
        return;
    }
    app_clear_board(a);
    char path[BOARD_PATH_CAP];
    app_make_board_path(a, path, sizeof(path));
    if (path[0] && app_save_board(a, path)) {
        app_refresh_boards(a);
    }
}

static bool app_select_board(App *a, const char *path)
{
    if (!a || !path || !path[0]) {
        return false;
    }
    if (a->board_path[0] && app_board_path_equal(a->board_path, path)) {
        fafan_touch_file(path);
        app_refresh_boards(a);
        return true;
    }
    if (!app_save_current_before_switch(a)) {
        return false;
    }
    if (!app_load_board(a, path)) {
        return false;
    }
    /* Reading a board counts as using it, so it moves to the top of the
       dropdown and is the one reopened on the next launch. */
    if (!fafan_touch_file(path)) {
        SDL_Log("fafan: could not update board time for '%s': %s", path,
                SDL_GetError());
    }
    app_refresh_boards(a);
    return true;
}

bool app_open_latest_board(App *a)
{
    if (!a) {
        return false;
    }
    app_refresh_boards(a);
    for (int i = 0; i < a->board_count && a->boards; i++) {
        char path[BOARD_PATH_CAP];
        fafan_strlcpy(path, a->boards[i].path, sizeof(path));
        if (!app_load_board(a, path)) {
            continue;
        }
        fafan_touch_file(path);
        app_refresh_boards(a);
        return true;
    }
    return false;
}

void app_board_button_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    float x = 336.0f;
    float w = fminf(360.0f, (float)a->win_w - x - 180.0f);
    if (w < 120.0f) {
        w = (float)a->win_w - x - 16.0f;
    }
    if (w < 80.0f) {
        x = fmaxf(16.0f, (float)a->win_w - 96.0f);
        w = 80.0f;
    }
    if (w > (float)a->win_w - x - 16.0f) {
        w = (float)a->win_w - x - 16.0f;
    }
    if (w < 20.0f) {
        w = 20.0f;
    }
    *out = (SDL_FRect){x, 9.0f, w, 26.0f};
}

int app_board_menu_visible_rows(const App *a)
{
    if (!a || a->board_count <= 0) {
        return 0;
    }
    SDL_FRect button;
    app_board_button_rect(a, &button);
    float top = button.y + button.h + 4.0f + BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
                BOARD_MENU_PAD;
    float avail = (float)a->win_h - top - 40.0f;
    int rows = (int)(avail / BOARD_MENU_ROW_H);
    if (rows < 1) {
        rows = 1;
    }
    if (rows > 12) {
        rows = 12;
    }
    if (rows > a->board_count) {
        rows = a->board_count;
    }
    return rows;
}

void app_board_menu_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect button;
    app_board_button_rect(a, &button);
    int rows = app_board_menu_visible_rows(a);
    float w = fmaxf(button.w, 500.0f);
    if (w > (float)a->win_w - 32.0f) {
        w = (float)a->win_w - 32.0f;
    }
    if (w < 80.0f) {
        w = 80.0f;
    }
    float x = button.x;
    if (x + w > (float)a->win_w - 16.0f) {
        x = (float)a->win_w - 16.0f - w;
    }
    if (x < 16.0f) {
        x = 16.0f;
    }
    float h = BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
              (float)rows * BOARD_MENU_ROW_H + BOARD_MENU_PAD;
    *out = (SDL_FRect){x, button.y + button.h + 4.0f, w, h};
}

bool app_board_menu_row_rect(const App *a, int index, SDL_FRect *out)
{
    if (!a || !out || index < 0 || index >= a->board_count) {
        return false;
    }
    int visible = index - a->board_menu_scroll;
    int rows = app_board_menu_visible_rows(a);
    if (visible < 0 || visible >= rows) {
        return false;
    }
    SDL_FRect menu;
    app_board_menu_rect(a, &menu);
    float y = menu.y + BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
              (float)visible * BOARD_MENU_ROW_H;
    *out = (SDL_FRect){menu.x + 6.0f, y, menu.w - 12.0f, BOARD_MENU_ROW_H};
    return true;
}

void app_board_row_action_rects(const SDL_FRect *row, SDL_FRect *rename_btn,
                                  SDL_FRect *delete_btn)
{
    if (!row) {
        return;
    }
    float y = row->y + (row->h - BOARD_ACTION_H) * 0.5f;
    float x = row->x + row->w - 6.0f - BOARD_ACTION_W;
    if (delete_btn) {
        *delete_btn = (SDL_FRect){x, y, BOARD_ACTION_W, BOARD_ACTION_H};
    }
    x -= BOARD_ACTION_GAP + BOARD_ACTION_W;
    if (rename_btn) {
        *rename_btn = (SDL_FRect){x, y, BOARD_ACTION_W, BOARD_ACTION_H};
    }
}

void app_board_dialog_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    float w = fminf(620.0f, (float)a->win_w - 40.0f);
    if (w < 300.0f) {
        w = (float)a->win_w - 20.0f;
    }
    if (w < 180.0f) {
        w = 180.0f;
    }
    float h = fminf(190.0f, (float)a->win_h - 40.0f);
    if (h < 140.0f) {
        h = 140.0f;
    }
    *out = (SDL_FRect){(float)a->win_w * 0.5f - w * 0.5f,
                       (float)a->win_h * 0.5f - h * 0.5f, w, h};
}

void app_board_dialog_input_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect dialog;
    app_board_dialog_rect(a, &dialog);
    *out = (SDL_FRect){dialog.x + 20.0f, dialog.y + 70.0f, dialog.w - 40.0f, 34.0f};
}

void app_board_dialog_ok_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect dialog;
    app_board_dialog_rect(a, &dialog);
    float w = 110.0f;
    float h = 32.0f;
    *out = (SDL_FRect){dialog.x + dialog.w - 20.0f - w,
                       dialog.y + dialog.h - 20.0f - h, w, h};
}

void app_board_dialog_cancel_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect ok;
    app_board_dialog_ok_rect(a, &ok);
    float w = 110.0f;
    *out = (SDL_FRect){ok.x - 8.0f - w, ok.y, w, ok.h};
}

static void app_board_menu_click(App *a, float mx, float my)
{
    SDL_FRect menu;
    app_board_menu_rect(a, &menu);
    SDL_FRect new_row = {menu.x + 6.0f, menu.y + BOARD_MENU_PAD, menu.w - 12.0f,
                         BOARD_NEW_ROW_H};
    if (point_in_rect(mx, my, &new_row)) {
        a->board_menu_open = false;
        app_new_board(a);
        return;
    }
    for (int i = 0; i < a->board_count; i++) {
        SDL_FRect row;
        if (!app_board_menu_row_rect(a, i, &row)) {
            continue;
        }
        SDL_FRect rename_btn, delete_btn;
        app_board_row_action_rects(&row, &rename_btn, &delete_btn);
        char path[BOARD_PATH_CAP];
        if (point_in_rect(mx, my, &delete_btn)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            a->board_rename_active = false;
            a->board_delete_active = true;
            fafan_strlcpy(a->board_dialog_path, path, sizeof(a->board_dialog_path));
            return;
        }
        if (point_in_rect(mx, my, &rename_btn)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            a->board_delete_active = false;
            a->board_rename_active = true;
            fafan_strlcpy(a->board_dialog_path, path, sizeof(a->board_dialog_path));
            app_board_label(path, a->rename_text, sizeof(a->rename_text));
            size_t len = strlen(a->rename_text);
            if (len > BOARD_RENAME_MAX) {
                a->rename_text[BOARD_RENAME_MAX] = '\0';
                len = BOARD_RENAME_MAX;
            }
            for (size_t k = 0; k < len; k++) {
                unsigned char c = (unsigned char)a->rename_text[k];
                if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
                    a->rename_text[k] = '-';
                }
            }
            a->rename_cursor = (int)len;
            SDL_StartTextInput(a->window);
            return;
        }
        if (point_in_rect(mx, my, &row)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            app_select_board(a, path);
            return;
        }
    }
}

static void app_rename_cancel(App *a)
{
    a->board_rename_active = false;
    a->board_dialog_path[0] = '\0';
    a->rename_text[0] = '\0';
    a->rename_cursor = 0;
    if (a->window) {
        SDL_StopTextInput(a->window);
    }
}

static void app_delete_cancel(App *a)
{
    a->board_delete_active = false;
    a->board_dialog_path[0] = '\0';
}

static void app_rename_commit(App *a)
{
    if (!a->board_rename_active) {
        return;
    }
    char name[BOARD_NAME_CAP];
    fafan_strlcpy(name, a->rename_text, sizeof(name));

    char *start = name;
    while (*start == ' ') {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '.')) {
        start[--len] = '\0';
    }
    if (len > 6 && SDL_strcasecmp(start + len - 6, ".fafan") == 0) {
        len -= 6;
        while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '.')) {
            start[--len] = '\0';
        }
    }
    if (len == 0) {
        app_toast(a, "Board name cannot be empty");
        return;
    }

    char clean[BOARD_NAME_CAP];
    size_t out = 0;
    for (size_t i = 0; i < len && out + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)start[i];
        if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
            clean[out++] = '-';
        } else {
            clean[out++] = (char)c;
        }
    }
    clean[out] = '\0';
    while (out > 0 && (clean[out - 1] == ' ' || clean[out - 1] == '.')) {
        clean[--out] = '\0';
    }
    if (out == 0 || strcmp(clean, ".") == 0 || strcmp(clean, "..") == 0) {
        app_toast(a, "Board name cannot be empty");
        return;
    }

    char filename[BOARD_NAME_CAP + 16];
    SDL_snprintf(filename, sizeof(filename), "%s.fafan", clean);
    char new_path[BOARD_PATH_CAP];
    fafan_path_join(a->board_dir, filename, new_path, sizeof(new_path));
    if (app_board_path_equal(new_path, a->board_dialog_path)) {
        app_rename_cancel(a);
        return;
    }

    SDL_PathInfo info;
    if (SDL_GetPathInfo(new_path, &info)) {
        app_toast(a, "A board with that name already exists");
        return;
    }
    if (!SDL_RenamePath(a->board_dialog_path, new_path)) {
        app_toast(a, "Could not rename board: %s", SDL_GetError());
        return;
    }
    if (a->board_path[0] && app_board_path_equal(a->board_path, a->board_dialog_path)) {
        fafan_strlcpy(a->board_path, new_path, sizeof(a->board_path));
        update_window_title(a);
    }
    app_rename_cancel(a);
    app_refresh_boards(a);
    app_toast(a, "Renamed board to %s", clean);
}

static void app_rename_insert(App *a, const char *text)
{
    if (!a->board_rename_active || !text) {
        return;
    }
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor < 0) {
        a->rename_cursor = 0;
    }
    if (a->rename_cursor > len) {
        a->rename_cursor = len;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char c = *p;
        if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
            continue;
        }
        if (len >= BOARD_RENAME_MAX) {
            break;
        }
        memmove(a->rename_text + a->rename_cursor + 1,
                a->rename_text + a->rename_cursor,
                (size_t)(len - a->rename_cursor + 1));
        a->rename_text[a->rename_cursor++] = (char)c;
        len++;
    }
}

static void app_rename_backspace(App *a)
{
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor <= 0 || a->rename_cursor > len) {
        return;
    }
    memmove(a->rename_text + a->rename_cursor - 1,
            a->rename_text + a->rename_cursor,
            (size_t)(len - a->rename_cursor + 1));
    a->rename_cursor--;
}

static void app_rename_delete(App *a)
{
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor < 0 || a->rename_cursor >= len) {
        return;
    }
    memmove(a->rename_text + a->rename_cursor,
            a->rename_text + a->rename_cursor + 1,
            (size_t)(len - a->rename_cursor));
}

static void app_delete_board(App *a)
{
    if (!a->board_delete_active || !a->board_dialog_path[0]) {
        return;
    }
    char path[BOARD_PATH_CAP];
    char label[BOARD_NAME_CAP];
    fafan_strlcpy(path, a->board_dialog_path, sizeof(path));
    app_board_label(path, label, sizeof(label));
    bool current = a->board_path[0] && app_board_path_equal(a->board_path, path);
    app_delete_cancel(a);
    if (!SDL_RemovePath(path)) {
        SDL_PathInfo info;
        if (SDL_GetPathInfo(path, &info)) {
            app_toast(a, "Could not delete board: %s", SDL_GetError());
            app_refresh_boards(a);
            return;
        }
    }
    if (current) {
        app_clear_board(a);
    }
    app_refresh_boards(a);
    if (!a->board_path[0]) {
        if (!app_open_latest_board(a)) {
            app_new_board(a);
        }
    }
    app_toast(a, "Deleted board: %s", label);
}

static void app_board_dialog_click(App *a, float mx, float my)
{
    SDL_FRect ok, cancel;
    app_board_dialog_ok_rect(a, &ok);
    app_board_dialog_cancel_rect(a, &cancel);
    if (point_in_rect(mx, my, &cancel)) {
        if (a->board_rename_active) {
            app_rename_cancel(a);
        } else {
            app_delete_cancel(a);
        }
        return;
    }
    if (point_in_rect(mx, my, &ok)) {
        if (a->board_rename_active) {
            app_rename_commit(a);
        } else {
            app_delete_board(a);
        }
        return;
    }
    if (a->board_rename_active) {
        SDL_FRect input;
        app_board_dialog_input_rect(a, &input);
        if (point_in_rect(mx, my, &input)) {
            int len = (int)strlen(a->rename_text);
            int cursor = (int)((mx - (input.x + 8.0f)) / (float)a->font_ui->cell_w);
            a->rename_cursor = fafan_clampi(cursor, 0, len);
        }
    }
}

static void app_rename_key(App *a, SDL_Keycode key, SDL_Keymod mod, bool repeat)
{
    (void)mod;
    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (!repeat) {
            app_rename_commit(a);
        }
        break;
    case SDLK_ESCAPE:
        if (!repeat) {
            app_rename_cancel(a);
        }
        break;
    case SDLK_BACKSPACE:
        app_rename_backspace(a);
        break;
    case SDLK_DELETE:
        app_rename_delete(a);
        break;
    case SDLK_LEFT:
        if (a->rename_cursor > 0) {
            a->rename_cursor--;
        }
        break;
    case SDLK_RIGHT:
        if (a->rename_cursor < (int)strlen(a->rename_text)) {
            a->rename_cursor++;
        }
        break;
    case SDLK_HOME:
        a->rename_cursor = 0;
        break;
    case SDLK_END:
        a->rename_cursor = (int)strlen(a->rename_text);
        break;
    default:
        break;
    }
}

static void app_delete_key(App *a, SDL_Keycode key, bool repeat)
{
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && !repeat) {
        app_delete_board(a);
    } else if (key == SDLK_ESCAPE && !repeat) {
        app_delete_cancel(a);
    }
}

/* ------------------------------------------------------------------------- */
/* Playback clock                                                             */
/* ------------------------------------------------------------------------- */

static void app_handle_end(App *a, MediaItem *item)
{
    if (item->loop && item->duration > 0.0) {
        double overflow = item->time - item->duration;
        if (overflow < 0.0) {
            overflow = 0.0;
        }
        overflow = fmod(overflow, item->duration);
        item->time = overflow;
        item->tick_ns = a->now_ns;
        media_request_seek(item, overflow);
        return;
    }

    /* Different clips can have different lengths. Stop only this clip at its
       last frame; the rest of a sync group keeps playing (and audio keeps
       going) instead of the shortest clip pausing everyone. */
    if (item->duration > 0.0) {
        item->time = item->duration;
    }
    item->playing = false;
    media_playback_changed(item, false);
}

static void app_update_clocks(App *a)
{
    uint64_t now = a->now_ns;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!m->is_video) {
            continue;
        }
        uint64_t last = m->tick_ns ? m->tick_ns : now;
        double dt = (double)(now - last) / (double)SDL_NS_PER_SECOND;
        m->tick_ns = now;
        if (!m->playing) {
            continue;
        }
        if (dt < 0.0) {
            dt = 0.0;
        }
        if (dt > 0.25) {
            dt = 0.25;
        }
        m->time += dt;
        if (m->duration > 0.0 && m->time >= m->duration) {
            app_handle_end(a, m);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Input helpers                                                              */
/* ------------------------------------------------------------------------- */

static void app_raise_item(App *a, MediaItem *item)
{
    int idx = -1;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i] == item) {
            idx = i;
            break;
        }
    }
    if (idx < 0 || idx == a->item_count - 1) {
        return;
    }
    memmove(&a->items[idx], &a->items[idx + 1],
            (size_t)(a->item_count - idx - 1) * sizeof(MediaItem *));
    a->items[a->item_count - 1] = item;
}

static void app_send_selected_to_back(App *a)
{
    MediaItem **tmp = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!tmp) {
        return;
    }
    int w = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->selected) {
            tmp[w++] = a->items[i];
        }
    }
    for (int i = 0; i < a->item_count; i++) {
        if (!a->items[i]->selected) {
            tmp[w++] = a->items[i];
        }
    }
    memcpy(a->items, tmp, (size_t)a->item_count * sizeof(MediaItem *));
    SDL_free(tmp);
}

static void app_raise_selected(App *a)
{
    MediaItem **tmp = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!tmp) {
        return;
    }
    int w = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (!a->items[i]->selected) {
            tmp[w++] = a->items[i];
        }
    }
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->selected) {
            tmp[w++] = a->items[i];
        }
    }
    memcpy(a->items, tmp, (size_t)a->item_count * sizeof(MediaItem *));
    SDL_free(tmp);
}

static void app_toggle_selection(App *a, MediaItem *item)
{
    item->selected = !item->selected;
    if (item->selected) {
        a->anchor = item;
    } else if (a->anchor == item) {
        a->anchor = NULL;
        for (int i = a->item_count - 1; i >= 0; i--) {
            if (a->items[i]->selected) {
                a->anchor = a->items[i];
                break;
            }
        }
    }
}

static void app_begin_pan(App *a, float mx, float my)
{
    a->drag = DRAG_PAN;
    a->drag_mx = mx;
    a->drag_my = my;
    a->drag_last_mx = mx;
    a->drag_last_my = my;
    a->drag_pan_x = a->pan_x;
    a->drag_pan_y = a->pan_y;
    a->drag_moved = false;
}

static void app_begin_move(App *a, MediaItem *item, float mx, float my)
{
    a->drag = DRAG_MOVE;
    a->drag_item = item;
    a->drag_mx = mx;
    a->drag_my = my;
    a->drag_last_mx = mx;
    a->drag_last_my = my;
    a->drag_moved = false;
    app_raise_item(a, item);
}

static void app_begin_marquee(App *a, float mx, float my, bool add)
{
    a->drag = DRAG_MARQUEE;
    a->marquee_x0 = mx;
    a->marquee_y0 = my;
    a->marquee_x1 = mx;
    a->marquee_y1 = my;
    a->marquee_add = add;
    a->drag_moved = false;
}

static void app_apply_marquee(App *a)
{
    SDL_FRect mr;
    mr.x = fminf(a->marquee_x0, a->marquee_x1);
    mr.y = fminf(a->marquee_y0, a->marquee_y1);
    mr.w = fabsf(a->marquee_x1 - a->marquee_x0);
    mr.h = fabsf(a->marquee_y1 - a->marquee_y0);
    if (!a->marquee_add) {
        for (int i = 0; i < a->item_count; i++) {
            a->items[i]->selected = false;
        }
        a->anchor = NULL;
    }
    for (int i = 0; i < a->item_count; i++) {
        SDL_FRect r;
        app_item_screen_rect(a, a->items[i], &r);
        if (SDL_HasRectIntersectionFloat(&r, &mr)) {
            a->items[i]->selected = true;
            a->anchor = a->items[i];
        }
    }
}

static void app_pause_scrub_group(App *a, MediaItem *item)
{
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!m->is_video) {
            continue;
        }
        if (m != item && !(item->sync_group > 0 && m->sync_group == item->sync_group)) {
            continue;
        }
        if (m->playing) {
            m->playing = false;
            media_playback_changed(m, false);
        }
    }
}

static void app_begin_scrub(App *a, MediaItem *item, float mx)
{
    a->drag = DRAG_SCRUB;
    a->drag_item = item;
    a->drag_mx = mx;
    a->drag_my = a->mouse_y;
    a->drag_last_mx = mx;
    a->drag_last_my = a->mouse_y;
    a->drag_moved = false;
    app_pause_scrub_group(a, item);
    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    float frac = r.w > 0.0f ? (mx - r.x) / r.w : 0.0f;
    frac = fafan_clampf(frac, 0.0f, 1.0f);
    double target = app_scrub_target(item, frac);
    a->scrub_target = target;
    a->scrub_last_request_ns = SDL_GetTicksNS();
    a->scrub_exact_sent = false;
    seek_group_to(a, item, target, true);
}

static void app_click_hud(App *a, MediaItem *item, float mx, float my)
{
    SDL_FRect play, mute, loop, bar;
    app_item_hud_rects(a, item, &play, &mute, &loop, &bar);
    if (play.w > 0.0f && point_in_rect(mx, my, &play)) {
        MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
        if (targets) {
            int n = collect_group_targets(a, item, targets, a->item_count);
            bool any_playing = false;
            for (int i = 0; i < n; i++) {
                if (targets[i]->playing) {
                    any_playing = true;
                }
            }
            set_targets_playing(a, targets, n, !any_playing);
            SDL_free(targets);
        }
        return;
    }
    if (mute.w > 0.0f && point_in_rect(mx, my, &mute)) {
        item->muted = !item->muted;
        media_apply_mute(item);
        if (!item->audio_ready) {
            app_toast(a, "No audio output device");
        } else {
            app_toast(a, "%s %s", item->muted ? "Muted" : "Unmuted", item->name);
        }
        return;
    }
    if (loop.w > 0.0f && point_in_rect(mx, my, &loop)) {
        bool new_loop = !item->loop;
        item->loop = new_loop;
        if (item->sync_group > 0) {
            for (int i = 0; i < a->item_count; i++) {
                MediaItem *m = a->items[i];
                if (m->is_video && m->sync_group == item->sync_group) {
                    m->loop = new_loop;
                }
            }
        }
    }
}

static void SDLCALL app_dialog_callback(void *userdata, const char *const *filelist, int filter)
{
    App *a = (App *)userdata;
    (void)filter;
    if (!filelist) {
        SDL_Log("fafan: file dialog error: %s", SDL_GetError());
        return;
    }
    for (int i = 0; filelist[i]; i++) {
        app_enqueue_load(a, filelist[i]);
    }
}

static void app_open_dialog(App *a)
{
    SDL_ShowOpenFileDialog(app_dialog_callback, a, a->window, kOpenFilters,
                           (int)ARRAY_LEN(kOpenFilters), NULL, true);
}

static void app_end_key(App *a, SDL_Keycode key, SDL_Keymod mod, bool repeat)
{
    if (a->board_rename_active) {
        app_rename_key(a, key, mod, repeat);
        return;
    }
    if (a->board_delete_active) {
        app_delete_key(a, key, repeat);
        return;
    }
    if (a->show_help) {
        if (key == SDLK_H || key == SDLK_ESCAPE || key == SDLK_F1) {
            a->show_help = false;
        }
        return;
    }

    switch (key) {
    case SDLK_SPACE:
        if (!repeat) {
            app_toggle_playback(a);
        }
        break;
    case SDLK_T:
        if (!repeat) {
            app_play_test_tone(a);
        }
        break;
    case SDLK_LEFT:
        if (mod & SDL_KMOD_ALT) {
            app_step_frame(a, -1);
        } else {
            app_seek_relative(a, (mod & SDL_KMOD_SHIFT) ? -1.0 : -5.0);
        }
        break;
    case SDLK_RIGHT:
        if (mod & SDL_KMOD_ALT) {
            app_step_frame(a, 1);
        } else {
            app_seek_relative(a, (mod & SDL_KMOD_SHIFT) ? 1.0 : 5.0);
        }
        break;
    case SDLK_COMMA:
        if (!repeat) {
            app_step_frame(a, -1);
        }
        break;
    case SDLK_PERIOD:
        if (!repeat) {
            app_step_frame(a, 1);
        }
        break;
    case SDLK_HOME:
        app_seek_selected(a, 0.0);
        break;
    case SDLK_END: {
        double max_dur = 0.0;
        for (int i = 0; i < a->item_count; i++) {
            MediaItem *m = a->items[i];
            if (m->is_video && (m->selected || app_selected_count(a) == 0) &&
                m->duration > max_dur) {
                max_dur = m->duration;
            }
        }
        if (max_dur > 0.0) {
            app_seek_selected(a, max_dur);
        }
        break;
    }
    case SDLK_S:
        if (!repeat) {
            if (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) {
                if (mod & SDL_KMOD_SHIFT) {
                    app_save_board_as_new(a);
                } else {
                    app_save_board_current(a);
                }
            } else {
                app_sync_selected(a, (mod & SDL_KMOD_SHIFT) != 0);
            }
        }
        break;
    case SDLK_N:
        if (!repeat && (mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI))) {
            a->board_menu_open = false;
            app_new_board(a);
        }
        break;
    case SDLK_U:
        if (!repeat) {
            app_unsync_selected(a);
        }
        break;
    case SDLK_M:
        if (!repeat) {
            app_toggle_mute_selected(a);
        }
        break;
    case SDLK_L:
        if (!repeat) {
            app_toggle_loop_selected(a);
        }
        break;
    case SDLK_DELETE:
    case SDLK_BACKSPACE:
        if (!repeat) {
            app_delete_selected(a);
        }
        break;
    case SDLK_A:
        if (!repeat && (mod & SDL_KMOD_CTRL)) {
            app_select_all(a);
        }
        break;
    case SDLK_O:
        if (!repeat) {
            app_open_dialog(a);
        }
        break;
    case SDLK_F:
        if (!repeat && !(mod & SDL_KMOD_CTRL)) {
            app_fit_view(a);
        }
        break;
    case SDLK_0:
        if (!repeat) {
            SDL_FPoint c = app_screen_to_canvas(a, (float)a->win_w * 0.5f,
                                               (float)a->win_h * 0.5f);
            a->zoom = 1.0f;
            a->pan_x = (float)a->win_w * 0.5f - c.x;
            a->pan_y = (float)a->win_h * 0.5f - c.y;
        }
        break;
    case SDLK_MINUS:
    case SDLK_KP_MINUS:
        app_zoom_at(a, a->zoom / 1.15f, (float)a->win_w * 0.5f, (float)a->win_h * 0.5f);
        break;
    case SDLK_EQUALS:
    case SDLK_PLUS:
    case SDLK_KP_PLUS:
        app_zoom_at(a, a->zoom * 1.15f, (float)a->win_w * 0.5f, (float)a->win_h * 0.5f);
        break;
    case SDLK_LEFTBRACKET:
        if (!repeat) {
            app_send_selected_to_back(a);
        }
        break;
    case SDLK_RIGHTBRACKET:
        if (!repeat) {
            app_raise_selected(a);
        }
        break;
    case SDLK_F1:
    case SDLK_H:
        if (!repeat) {
            a->board_menu_open = false;
            a->show_help = !a->show_help;
        }
        break;
    case SDLK_F11:
        if (!repeat) {
            app_toggle_fullscreen(a);
        }
        break;
    case SDLK_F12:
        if (!repeat) {
            app_save_screenshot_dialog(a);
        }
        break;
    case SDLK_ESCAPE:
        if (a->board_menu_open) {
            a->board_menu_open = false;
        } else if (a->show_help) {
            a->show_help = false;
        } else if (a->drag != DRAG_NONE) {
            a->drag = DRAG_NONE;
            a->drag_item = NULL;
        } else {
            app_clear_selection(a);
        }
        break;
    default:
        break;
    }
}

void app_handle_event(App *a, const SDL_Event *event)
{
    switch (event->type) {
    case SDL_EVENT_QUIT:
        a->quit = true;
        break;
    case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        if (event->window.windowID == SDL_GetWindowID(a->window)) {
            a->quit = true;
        }
        break;
    case SDL_EVENT_KEY_DOWN:
        app_end_key(a, event->key.key, (SDL_Keymod)event->key.mod, event->key.repeat);
        break;
    case SDL_EVENT_KEY_UP:
        break;
    case SDL_EVENT_TEXT_INPUT:
        if (a->board_rename_active) {
            app_rename_insert(a, event->text.text);
        }
        break;
    case SDL_EVENT_MOUSE_MOTION: {
        float mx = event->motion.x;
        float my = event->motion.y;
        a->mouse_x = mx;
        a->mouse_y = my;
        a->mouse_inside = true;
        if (a->drag == DRAG_PAN) {
            a->pan_x = a->drag_pan_x + (mx - a->drag_mx);
            a->pan_y = a->drag_pan_y + (my - a->drag_my);
            if (fabsf(mx - a->drag_mx) > 3.0f || fabsf(my - a->drag_my) > 3.0f) {
                a->drag_moved = true;
            }
        } else if (a->drag == DRAG_MOVE && a->drag_item) {
            float dx = (mx - a->drag_last_mx) / a->zoom;
            float dy = (my - a->drag_last_my) / a->zoom;
            for (int i = 0; i < a->item_count; i++) {
                if (a->items[i]->selected) {
                    a->items[i]->x += dx;
                    a->items[i]->y += dy;
                }
            }
            a->drag_last_mx = mx;
            a->drag_last_my = my;
            if (fabsf(mx - a->drag_mx) > 2.0f || fabsf(my - a->drag_my) > 2.0f) {
                a->drag_moved = true;
            }
        } else if (a->drag == DRAG_MARQUEE) {
            a->marquee_x1 = mx;
            a->marquee_y1 = my;
            if (fabsf(mx - a->drag_mx) > 2.0f || fabsf(my - a->drag_my) > 2.0f) {
                a->drag_moved = true;
            }
            app_apply_marquee(a);
        } else if (a->drag == DRAG_SCRUB && a->drag_item && a->drag_item->is_video) {
            SDL_FRect r;
            app_item_screen_rect(a, a->drag_item, &r);
            float frac = r.w > 0.0f ? (mx - r.x) / r.w : 0.0f;
            frac = fafan_clampf(frac, 0.0f, 1.0f);
            double target = app_scrub_target(a->drag_item, frac);
            double previous = a->scrub_target;
            a->scrub_target = target;
            uint64_t now = SDL_GetTicksNS();
            bool moved_frames = fabs(target - previous) > 1e-9;
            bool big_jump = fabs(target - previous) >= 0.2;
            if (moved_frames &&
                (big_jump || now - a->scrub_last_request_ns >= 16 * SDL_NS_PER_MS)) {
                seek_group_to(a, a->drag_item, target, true);
                a->scrub_last_request_ns = now;
                a->scrub_exact_sent = false;
            }
            a->drag_moved = true;
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_DOWN: {
        float mx = event->button.x;
        float my = event->button.y;
        a->mouse_x = mx;
        a->mouse_y = my;
        a->mouse_inside = true;
        if (a->board_rename_active || a->board_delete_active) {
            if (event->button.button == SDL_BUTTON_LEFT) {
                app_board_dialog_click(a, mx, my);
            }
            break;
        }
        if (a->show_help) {
            a->show_help = false;
            break;
        }
        if (event->button.button == SDL_BUTTON_LEFT) {
            SDL_FRect board_button;
            app_board_button_rect(a, &board_button);
            if (a->board_menu_open) {
                SDL_FRect menu;
                app_board_menu_rect(a, &menu);
                if (point_in_rect(mx, my, &menu)) {
                    app_board_menu_click(a, mx, my);
                    break;
                }
                a->board_menu_open = false;
                if (point_in_rect(mx, my, &board_button)) {
                    break;
                }
                break;
            }
            if (point_in_rect(mx, my, &board_button)) {
                app_refresh_boards(a);
                a->board_menu_open = true;
                a->board_menu_scroll = 0;
                break;
            }
            MediaItem *hit = app_item_at(a, mx, my);
            if (hit) {
                /* Refresh hover immediately: the stored hover is from the
                   previous frame and would hide HUD buttons for a fast
                   move-and-click. */
                a->hover = hit;
                if (hit->is_video) {
                    SDL_FRect audio_badge;
                    if (app_item_audio_badge_rect(a, hit, &audio_badge) &&
                        point_in_rect(mx, my, &audio_badge)) {
                        hit->muted = !hit->muted;
                        media_apply_mute(hit);
                        if (!hit->audio_ready) {
                            app_toast(a, "No audio output device");
                        } else {
                            app_toast(a, "%s %s", hit->muted ? "Muted" : "Unmuted",
                                      hit->name);
                        }
                        a->anchor = hit;
                        break;
                    }
                    SDL_FRect play, mute, loop, bar;
                    app_item_hud_rects(a, hit, &play, &mute, &loop, &bar);
                    if (play.w > 0.0f || mute.w > 0.0f || loop.w > 0.0f) {
                        if ((play.w > 0.0f && point_in_rect(mx, my, &play)) ||
                            (mute.w > 0.0f && point_in_rect(mx, my, &mute)) ||
                            (loop.w > 0.0f && point_in_rect(mx, my, &loop))) {
                            app_click_hud(a, hit, mx, my);
                            a->anchor = hit;
                            break;
                        }
                    }
                    SDL_FRect bar_hit = {bar.x - 2.0f, bar.y - 4.0f, bar.w + 4.0f,
                                         bar.h + 8.0f};
                    if (bar.w > 0.0f && point_in_rect(mx, my, &bar_hit)) {
                        if (!hit->selected) {
                            app_clear_selection(a);
                            hit->selected = true;
                        }
                        a->anchor = hit;
                        app_begin_scrub(a, hit, mx);
                        break;
                    }
                }
                bool shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                if (event->button.clicks >= 2) {
                    if (!shift) {
                        app_clear_selection(a);
                        hit->selected = true;
                    } else if (!hit->selected) {
                        hit->selected = true;
                    }
                    a->anchor = hit;
                    MediaItem **targets = (MediaItem **)SDL_malloc(
                        (size_t)a->item_count * sizeof(MediaItem *));
                    if (targets) {
                        int n = collect_group_targets(a, hit, targets, a->item_count);
                        bool any_playing = false;
                        for (int i = 0; i < n; i++) {
                            if (targets[i]->playing) {
                                any_playing = true;
                            }
                        }
                        set_targets_playing(a, targets, n, !any_playing);
                        SDL_free(targets);
                    }
                    break;
                }
                if (shift) {
                    app_toggle_selection(a, hit);
                    if (!hit->selected) {
                        break;
                    }
                } else if (!hit->selected) {
                    app_clear_selection(a);
                    hit->selected = true;
                }
                a->anchor = hit;
                app_begin_move(a, hit, mx, my);
            } else {
                if (SDL_GetModState() & SDL_KMOD_SHIFT) {
                    app_begin_marquee(a, mx, my, true);
                } else {
                    app_clear_selection(a);
                    app_begin_pan(a, mx, my);
                }
            }
        } else if (event->button.button == SDL_BUTTON_MIDDLE ||
                   event->button.button == SDL_BUTTON_RIGHT) {
            app_begin_pan(a, mx, my);
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event->button.button == SDL_BUTTON_LEFT ||
            event->button.button == SDL_BUTTON_MIDDLE ||
            event->button.button == SDL_BUTTON_RIGHT) {
            if (a->drag == DRAG_MARQUEE) {
                app_apply_marquee(a);
            } else if (a->drag == DRAG_SCRUB && a->drag_item && a->drag_item->is_video) {
                SDL_FRect r;
                app_item_screen_rect(a, a->drag_item, &r);
                float frac = r.w > 0.0f ? (event->button.x - r.x) / r.w : 0.0f;
                frac = fafan_clampf(frac, 0.0f, 1.0f);
                double target = app_scrub_target(a->drag_item, frac);
                a->scrub_target = target;
                seek_group_to(a, a->drag_item, target, false);
                a->scrub_exact_sent = true;
            }
            a->drag = DRAG_NONE;
            a->drag_item = NULL;
            a->drag_moved = false;
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        if (a->board_rename_active || a->board_delete_active) {
            break;
        }
        float mx = event->wheel.mouse_x;
        float my = event->wheel.mouse_y;
        if (mx == 0.0f && my == 0.0f) {
            SDL_GetMouseState(&mx, &my);
        }
        float dy = event->wheel.y;
        if (dy == 0.0f && event->wheel.integer_y != 0) {
            dy = (float)event->wheel.integer_y;
        }
        if (dy == 0.0f) {
            break;
        }
        if (a->board_menu_open) {
            SDL_FRect menu;
            app_board_menu_rect(a, &menu);
            if (point_in_rect(mx, my, &menu)) {
                int rows = app_board_menu_visible_rows(a);
                int max_scroll = a->board_count > rows ? a->board_count - rows : 0;
                a->board_menu_scroll = fafan_clampi(
                    a->board_menu_scroll - (int)dy, 0, max_scroll);
                break;
            }
        }
        SDL_Keymod mods = SDL_GetModState();
        if (mods & SDL_KMOD_CTRL) {
            MediaItem *hit = app_item_at(a, mx, my);
            if (hit) {
                float old_scale = hit->scale;
                float ns = fafan_clampf(old_scale * expf(dy * 0.12f), 0.15f, 8.0f);
                if (fabsf(ns - old_scale) > 1e-4f) {
                    SDL_FPoint c = app_screen_to_canvas(a, mx, my);
                    float ratio = ns / old_scale;
                    hit->x = c.x - (c.x - hit->x) * ratio;
                    hit->y = c.y - (c.y - hit->y) * ratio;
                    hit->scale = ns;
                    hit->w = hit->base_w * ns;
                    hit->h = hit->base_h * ns;
                }
            }
        } else {
            app_zoom_at(a, a->zoom * expf(dy * 0.16f), mx, my);
        }
        break;
    }
    case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (a->drag == DRAG_NONE) {
            a->mouse_inside = false;
        }
        break;
    case SDL_EVENT_DROP_BEGIN:
        a->drop_active = true;
        a->drop_last_ns = SDL_GetTicksNS();
        break;
    case SDL_EVENT_DROP_POSITION:
        a->drop_active = true;
        a->drop_x = event->drop.x;
        a->drop_y = event->drop.y;
        a->drop_last_ns = SDL_GetTicksNS();
        break;
    case SDL_EVENT_DROP_FILE:
        a->drop_active = true;
        a->drop_x = event->drop.x;
        a->drop_y = event->drop.y;
        a->drop_last_ns = SDL_GetTicksNS();
        app_queue_drop(a, event->drop.data, event->drop.x, event->drop.y);
        break;
    case SDL_EVENT_DROP_COMPLETE:
        a->drop_active = false;
        app_flush_drop_batch(a);
        break;
    default:
        break;
    }
}

void app_update(App *a)
{
    a->now_ns = SDL_GetTicksNS();

    /* If the system had no audio device when the app started (or the device
       arrived late), keep trying so loading/playing a clip picks it up. */
    if (!a->audio_device && a->now_ns >= a->audio_retry_ns) {
        a->audio_retry_ns = a->now_ns + fafan_seconds_to_ns(5.0);
        app_open_audio(a, false);
    }
    if (a->test_tone && a->now_ns >= a->test_tone_until_ns) {
        app_stop_test_tone(a);
    }

    int lw = a->win_w;
    int lh = a->win_h;
    SDL_GetWindowSize(a->window, &lw, &lh);
    int pw = lw;
    int ph = lh;
    SDL_GetWindowSizeInPixels(a->window, &pw, &ph);
    float density = (lw > 0) ? (float)pw / (float)lw : 1.0f;
    if (density <= 0.0f) {
        density = 1.0f;
    }
    if (lw != a->win_w || lh != a->win_h || fabsf(density - a->pixel_density) > 0.001f) {
        a->win_w = lw;
        a->win_h = lh;
        a->pixel_density = density;
        SDL_SetRenderScale(a->renderer, density, density);
    }

    app_flush_dialog_loads(a);

    if (a->drop_count > 0 && a->now_ns >= a->drop_deadline_ns) {
        app_flush_drop_batch(a);
    }
    if (a->drop_active && a->drop_count == 0 &&
        a->now_ns > a->drop_last_ns + fafan_seconds_to_ns(1.0)) {
        a->drop_active = false;
    }

    /* While the pointer rests on the scrub bar, stop showing the preview and
       land on the exact frame under the cursor. Motion starts a new preview
       round, so dragging stays cheap while holding still becomes exact. */
    if (a->drag == DRAG_SCRUB && a->drag_item && a->drag_item->is_video &&
        !a->scrub_exact_sent &&
        a->now_ns - a->scrub_last_request_ns > fafan_seconds_to_ns(0.12)) {
        seek_group_to(a, a->drag_item, a->scrub_target, false);
        a->scrub_exact_sent = true;
    }

    app_update_clocks(a);
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->is_video) {
            media_pump(a->items[i]);
        }
    }

    if (!a->mouse_inside) {
        a->hover = NULL;
    } else if (a->drag == DRAG_MOVE || a->drag == DRAG_SCRUB) {
        a->hover = a->drag_item;
    } else {
        a->hover = app_item_at(a, a->mouse_x, a->mouse_y);
    }

    bool over_dialog = false;
    if (a->board_rename_active || a->board_delete_active) {
        SDL_FRect ok, cancel;
        app_board_dialog_ok_rect(a, &ok);
        app_board_dialog_cancel_rect(a, &cancel);
        over_dialog = a->mouse_inside &&
                      (point_in_rect(a->mouse_x, a->mouse_y, &ok) ||
                       point_in_rect(a->mouse_x, a->mouse_y, &cancel));
    }

    SDL_FRect board_button;
    app_board_button_rect(a, &board_button);
    bool over_board = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &board_button);
    if (!over_board && !over_dialog && a->board_menu_open) {
        SDL_FRect menu;
        app_board_menu_rect(a, &menu);
        over_board = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &menu);
    }

    SDL_Cursor *want = a->cursor_default;
    if (over_dialog || over_board) {
        want = a->cursor_hand;
    } else if (a->drag == DRAG_PAN) {
        want = a->cursor_move;
    } else if (a->hover && a->hover->is_video) {
        SDL_FRect play, mute, loop, bar;
        app_item_hud_rects(a, a->hover, &play, &mute, &loop, &bar);
        SDL_FRect bar_hit = {bar.x - 2.0f, bar.y - 4.0f, bar.w + 4.0f, bar.h + 8.0f};
        if ((play.w > 0.0f && point_in_rect(a->mouse_x, a->mouse_y, &play)) ||
            (mute.w > 0.0f && point_in_rect(a->mouse_x, a->mouse_y, &mute)) ||
            (loop.w > 0.0f && point_in_rect(a->mouse_x, a->mouse_y, &loop)) ||
            (bar.w > 0.0f && point_in_rect(a->mouse_x, a->mouse_y, &bar_hit))) {
            want = a->cursor_hand;
        }
    }
    if (want && want != a->active_cursor) {
        SDL_SetCursor(want);
        a->active_cursor = want;
    }

    app_autosave_update(a, false);
}

/* ------------------------------------------------------------------------- */
/* Screenshots and self test                                                  */
/* ------------------------------------------------------------------------- */

bool app_save_screenshot(App *a, const char *path)
{
    if (!a || !a->renderer || !path) {
        return false;
    }
    SDL_Surface *surface = SDL_RenderReadPixels(a->renderer, NULL);
    if (!surface) {
        return false;
    }
    bool ok = SDL_SaveBMP(surface, path);
    SDL_DestroySurface(surface);
    return ok;
}

void app_save_screenshot_dialog(App *a)
{
    char *pref = SDL_GetPrefPath("fafan", "fafan");
    const char *base = pref ? pref : "";
    for (int i = 0; i < 10000; i++) {
        SDL_snprintf(a->screenshot_path, sizeof(a->screenshot_path),
                     "%sfafan-%03d.bmp", base, i);
        SDL_PathInfo info;
        if (!SDL_GetPathInfo(a->screenshot_path, &info)) {
            break;
        }
    }
    SDL_free(pref);
    a->screenshot_pending = true;
}

static void test_key(App *a, SDL_Keycode key, SDL_Keymod mod)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = key;
    e.key.mod = mod;
    e.key.repeat = false;
    e.key.down = true;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_KEY_UP;
    e.key.key = key;
    e.key.mod = mod;
    e.key.down = false;
    app_handle_event(a, &e);
}

static void test_frame(App *a, int delay_ms);

static bool test_mouse(App *a, MediaItem *item)
{
    app_clear_selection(a);
    item->selected = true;
    a->anchor = item;
    app_fit_view(a);
    test_frame(a, 0);

    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    SDL_FRect play, mute, loop, bar;
    app_item_hud_rects(a, item, &play, &mute, &loop, &bar);
    if (play.w < 2.0f || r.w < 50.0f || r.h < 50.0f) {
        return false;
    }
    float px = play.x + play.w * 0.5f;
    float py = play.y + play.h * 0.5f;
    bool was_playing = item->playing;

    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = px;
    e.button.y = py;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = px;
    e.button.y = py;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (item->playing == was_playing) {
        return false;
    }

    /* Pause again with the same button. */
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = px;
    e.button.y = py;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = px;
    e.button.y = py;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (item->playing) {
        return false;
    }

    /* The persistent speaker badge must be clickable even when the item is
       selected and the hover HUD is also visible. */
    if (item->has_audio) {
        SDL_FRect badge;
        if (!app_item_audio_badge_rect(a, item, &badge)) {
            return false;
        }
        bool was_muted = item->muted;
        float bx = badge.x + badge.w * 0.5f;
        float by = badge.y + badge.h * 0.5f;
        for (int pass = 0; pass < 2; pass++) {
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.down = true;
            e.button.clicks = 1;
            e.button.x = bx;
            e.button.y = by;
            app_handle_event(a, &e);
            SDL_zero(e);
            e.type = SDL_EVENT_MOUSE_BUTTON_UP;
            e.button.button = SDL_BUTTON_LEFT;
            e.button.x = bx;
            e.button.y = by;
            app_handle_event(a, &e);
            test_frame(a, 0);
            if (item->muted == was_muted) {
                return false;
            }
            was_muted = item->muted;
        }
    }

    /* Drag the item a little. */
    float old_x = item->x;
    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.35f;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = cx;
    e.button.y = cy;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = cx + 70.0f;
    e.motion.y = cy;
    e.motion.xrel = 70.0f;
    e.motion.state = SDL_BUTTON_LMASK;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = cx + 70.0f;
    e.button.y = cy;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (item->x <= old_x + 0.1f) {
        return false;
    }

    /* Wheel zoom. */
    float old_zoom = a->zoom;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_WHEEL;
    e.wheel.y = 1.0f;
    e.wheel.integer_y = 1;
    e.wheel.mouse_x = cx + 70.0f;
    e.wheel.mouse_y = cy;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (a->zoom <= old_zoom) {
        return false;
    }
    return true;
}

static void test_frame(App *a, int delay_ms)
{
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
        app_handle_event(a, &event);
    }
    app_update(a);
    app_render(a);
    SDL_RenderPresent(a->renderer);
    if (delay_ms > 0) {
        SDL_Delay((Uint32)delay_ms);
    }
}

static bool test_synthetic_drop(App *a, const char *path)
{
    int before = a->item_count;
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_DROP_BEGIN;
    if (!SDL_PushEvent(&e)) {
        return false;
    }
    SDL_zero(e);
    e.type = SDL_EVENT_DROP_FILE;
    e.drop.data = path;
    e.drop.x = (float)a->win_w * 0.5f;
    e.drop.y = (float)a->win_h * 0.5f;
    if (!SDL_PushEvent(&e)) {
        return false;
    }
    SDL_zero(e);
    e.type = SDL_EVENT_DROP_COMPLETE;
    SDL_PushEvent(&e);

    for (int i = 0; i < 25 && a->item_count == before; i++) {
        test_frame(a, 10);
    }
    if (a->item_count != before + 1) {
        return false;
    }
    MediaItem *added = a->items[a->item_count - 1];
    a->anchor = added;
    app_delete_selected(a);
    test_frame(a, 0);
    return a->item_count == before;
}

static void test_append(char *buf, size_t buflen, size_t *used, const char *fmt, ...)
{
    if (*used + 2 >= buflen) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *used, buflen - *used, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *used += (size_t)n;
        if (*used >= buflen) {
            *used = buflen - 1;
        }
    }
}

bool app_run_selftest(App *a, const char *screenshot_path)
{
    char summary[1024];
    size_t used = 0;
    summary[0] = '\0';
    a->test_passed = false;

    if (a->item_count == 0) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary), "FAIL: no media items loaded");
        return false;
    }

    int video_count = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->is_video) {
            video_count++;
        }
    }
    test_append(summary, sizeof(summary), &used, "items=%d videos=%d", a->item_count,
                video_count);

    uint64_t deadline = SDL_GetTicksNS() + fafan_seconds_to_ns(8.0);
    bool all_ready = false;
    int frames = 0;
    while (SDL_GetTicksNS() < deadline) {
        all_ready = true;
        for (int i = 0; i < a->item_count; i++) {
            MediaItem *m = a->items[i];
            if (m->is_video && !m->tex_ready && !m->decode_failed) {
                all_ready = false;
            }
        }
        if (all_ready) {
            break;
        }
        test_frame(a, 10);
        frames++;
    }
    test_append(summary, sizeof(summary), &used, " | warmup_frames=%d", frames);

    int decoded = 0;
    int failed = 0;
    int images = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video) {
            if (m->tex_ready) {
                decoded++;
            }
            if (m->decode_failed) {
                failed++;
            }
        } else if (m->tex_ready) {
            images++;
        }
    }
    test_append(summary, sizeof(summary), &used, " | decoded=%d images=%d failed=%d", decoded,
                images, failed);
    if (decoded == 0 && video_count > 0) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: no video frame decoded. %s%s", summary,
                     a->items[0]->error[0] ? a->items[0]->error : "");
        return false;
    }

    /* Sync all videos at the anchor time (0 while paused). Pick the longest
       clip as the test anchor so mixed-duration helper clips do not end and
       freeze the anchor clock during the play test. */
    app_select_all(a);
    MediaItem *anchor = NULL;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && (!anchor || m->duration > anchor->duration)) {
            anchor = m;
        }
    }
    if (!anchor) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: no videos for sync test. %s", summary);
        return false;
    }
    a->anchor = anchor;
    bool have_sync = false;
    if (video_count >= 2) {
        test_key(a, SDLK_S, SDL_KMOD_NONE);
        have_sync = anchor->sync_group > 0;
        if (!have_sync) {
            SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                         "FAIL: sync did not assign a group. %s", summary);
            return false;
        }
        double base = anchor->time;
        for (int i = 0; i < a->item_count; i++) {
            MediaItem *m = a->items[i];
            if (m->is_video && m->sync_group == anchor->sync_group) {
                if (fabs(m->time - base) > 0.002) {
                    SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                                 "FAIL: synced clocks differ (%.4f vs %.4f). %s", base,
                                 m->time, summary);
                    return false;
                }
            }
        }
        test_append(summary, sizeof(summary), &used, " | sync_group=%d members=%d",
                    anchor->sync_group, app_group_size(a, anchor->sync_group));
    }

    /* Seek everything to 1.0s, let decoders catch up, then play for ~1 second. */
    app_seek_selected(a, 1.0);
    for (int i = 0; i < 40 && !anchor->tex_ready; i++) {
        test_frame(a, 10);
    }
    app_set_playback(a, false);
    test_key(a, SDLK_SPACE, SDL_KMOD_NONE);
    if (!anchor->playing) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: space did not start playback. %s", summary);
        return false;
    }
    uint64_t play_start = SDL_GetTicksNS();
    bool audio_seen = false;
    int play_frames = 0;
    while (SDL_GetTicksNS() - play_start < fafan_seconds_to_ns(1.1)) {
        test_frame(a, 10);
        play_frames++;
        for (int i = 0; i < a->item_count; i++) {
            MediaItem *m = a->items[i];
            if (m->is_video && m->has_audio && media_audio_queued_seconds(m) > 0.02) {
                audio_seen = true;
            }
        }
    }
    test_append(summary, sizeof(summary), &used, " | played=%.2fs frames=%d",
                (double)(SDL_GetTicksNS() - play_start) / (double)SDL_NS_PER_SECOND,
                play_frames);

    if (anchor->time < 1.4) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: clock did not advance while playing (t=%.3f). %s",
                     anchor->time, summary);
        return false;
    }

    if (have_sync) {
        double base = anchor->time;
        for (int i = 0; i < a->item_count; i++) {
            MediaItem *m = a->items[i];
            if (m->is_video && m->sync_group == anchor->sync_group) {
                if (m->duration > 0.0 && base > m->duration) {
                    continue;
                }
                if (fabs(m->time - base) > 0.05) {
                    SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                                 "FAIL: sync drift after playback (%.4f vs %.4f). %s", base,
                                 m->time, summary);
                    return false;
                }
            }
        }
    }

    test_key(a, SDLK_SPACE, SDL_KMOD_NONE);
    if (anchor->playing) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: space did not pause playback. %s", summary);
        return false;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && m->playing) {
            SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                         "FAIL: video still playing after pause. %s", summary);
            return false;
        }
    }
    if (a->audio_ok && !audio_seen) {
        test_append(summary, sizeof(summary), &used, " | audio=no-samples");
    } else if (audio_seen) {
        test_append(summary, sizeof(summary), &used, " | audio=ok");
    }

    /* Pause at 2.5s and verify the decoder lands near the target. */
    app_seek_selected(a, 2.5);
    for (int i = 0; i < 45; i++) {
        test_frame(a, 8);
    }
    bool seek_ok = false;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && m->tex_ready && m->duration > 2.7) {
            if (fabs(m->shown_time - 2.5) < 0.25) {
                seek_ok = true;
            }
        }
    }
    if (!seek_ok) {
        test_append(summary, sizeof(summary), &used, " | seek=warning");
    } else {
        test_append(summary, sizeof(summary), &used, " | seek=ok");
    }

    /* Loop test: unsync, run the anchor past its end, verify it wraps. */
    bool loop_ok = true;
    if (anchor->duration > 0.4) {
        test_key(a, SDLK_U, SDL_KMOD_NONE);
        bool prev_loop = anchor->loop;
        anchor->loop = true;
        double target = anchor->duration - 0.25;
        anchor->playing = true;
        anchor->time = target;
        anchor->tick_ns = SDL_GetTicksNS();
        media_playback_changed(anchor, true);
        media_request_seek(anchor, target);
        for (int i = 0; i < 60; i++) {
            test_frame(a, 8);
        }
        if (!anchor->playing || anchor->time > anchor->duration * 0.5) {
            loop_ok = false;
            test_append(summary, sizeof(summary), &used,
                        " | loop=FAIL(t=%.3f playing=%d)", anchor->time,
                        anchor->playing ? 1 : 0);
        } else {
            test_append(summary, sizeof(summary), &used, " | loop=ok");
        }
        anchor->playing = false;
        anchor->loop = prev_loop;
        media_playback_changed(anchor, false);
        anchor->time = 2.5;
        anchor->tick_ns = SDL_GetTicksNS();
        media_request_seek(anchor, anchor->time);
    }

    /* Re-sync everything for the demo screenshot. */
    app_select_all(a);
    a->anchor = anchor;
    if (video_count >= 2) {
        a->next_group_id = 1;
        app_sync_selected(a, false);
        app_seek_selected(a, 2.5);
    }
    for (int i = 0; i < 35; i++) {
        test_frame(a, 8);
    }

    app_render(a);
    const char *shot = screenshot_path;
    char default_shot[1024];
    if (!shot || !shot[0]) {
        char *pref = SDL_GetPrefPath("fafan", "fafan");
        if (pref) {
            SDL_snprintf(default_shot, sizeof(default_shot), "%sfafan-selftest.bmp", pref);
            SDL_free(pref);
            shot = default_shot;
        }
    }
    if (shot) {
        if (app_save_screenshot(a, shot)) {
            test_append(summary, sizeof(summary), &used, " | screenshot=%s", shot);
        } else {
            test_append(summary, sizeof(summary), &used, " | screenshot=FAILED");
        }
    }

    /* Make sure the frame isn't just the empty background. */
    SDL_Surface *surface = SDL_RenderReadPixels(a->renderer, NULL);
    if (surface) {
        int nonbg = 0;
        int total = 0;
        int step = 23;
        for (int y = 60; y < surface->h - 40; y += step) {
            for (int x = 20; x < surface->w - 20; x += step) {
                Uint8 r = 0, g = 0, b = 0, al = 0;
                if (SDL_ReadSurfacePixel(surface, x, y, &r, &g, &b, &al)) {
                    total++;
                    if (r != 17 || g != 17 || b != 21) {
                        nonbg++;
                    }
                }
            }
        }
        SDL_DestroySurface(surface);
        SDL_RenderPresent(a->renderer);
        test_append(summary, sizeof(summary), &used, " | non_bg=%d/%d", nonbg, total);
        if (total > 0 && nonbg < total / 20) {
            SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                         "FAIL: rendered frame looks blank. %s", summary);
            return false;
        }
    }

    /* Feed a synthetic SDL drop through the real event path and verify the
       item is added, then delete it again. */
    bool drop_ok = test_synthetic_drop(a, a->items[0]->path);
    if (!drop_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: synthetic drag & drop event. %s", summary);
        return false;
    }
    test_append(summary, sizeof(summary), &used, " | drop=ok delete=ok");

    bool mouse_ok = test_mouse(a, anchor);
    if (!mouse_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: synthetic mouse interaction. %s", summary);
        return false;
    }
    test_append(summary, sizeof(summary), &used, " | mouse=ok");

    /* Snapshot path: F12 defers the read until after rendering, before present. */
    test_key(a, SDLK_F12, SDL_KMOD_NONE);
    test_frame(a, 0);
    SDL_PathInfo shot_info;
    if (!a->screenshot_path[0] || !SDL_GetPathInfo(a->screenshot_path, &shot_info)) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: F12 snapshot was not written. %s", summary);
        return false;
    }
    SDL_RemovePath(a->screenshot_path);
    test_append(summary, sizeof(summary), &used, " | snapshot=ok");

    if (!loop_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary), "FAIL: loop test. %s", summary);
        return false;
    }

    /* Save and reload the board through the real path-reference format. */
    bool board_ok = false;
    char *pref = SDL_GetPrefPath("fafan", "fafan");
    if (pref) {
        char board_path[1024];
        SDL_snprintf(board_path, sizeof(board_path), "%sselftest.fafan", pref);
        int before_items = a->item_count;
        if (app_save_board(a, board_path) && app_load_board(a, board_path) &&
            a->item_count == before_items) {
            board_ok = true;
        }
        SDL_RemovePath(board_path);
        SDL_free(pref);
    }
    if (!board_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: board save/load. %s", summary);
        return false;
    }
    test_append(summary, sizeof(summary), &used, " | board=ok");

    test_append(summary, sizeof(summary), &used, " | PASS");
    fafan_strlcpy(a->test_summary, summary, sizeof(a->test_summary));
    a->test_passed = true;
    return true;
}
