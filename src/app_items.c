#include "app_internal.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

MediaItem *app_item_at(const App *a, float sx, float sy)
{
    for (int i = a->item_count - 1; i >= 0; i--) {
        MediaItem *m = a->items[i];
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        if (app_point_in_rect(sx, sy, &r)) {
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

/* Drag & drop collects every EXR frame as a separate path. Detect runs like
   shot.0001.exr, shot.0002.exr, ... and load them through FFmpeg's image2
   demuxer as one video instead. */

typedef struct SeqFile {
    const char *path;
    int index;
    int number;
    int width;
    bool padded;
    size_t digits_off;
    size_t ext_off;
} SeqFile;

static bool seq_file_parse(const char *path, int index, SeqFile *out)
{
    const char *base = fafan_basename(path);
    const char *dot = strrchr(base, '.');
    if (!dot || SDL_strcasecmp(dot, ".exr") != 0) {
        return false;
    }
    const char *digits = dot;
    while (digits > base && isdigit((unsigned char)digits[-1])) {
        digits--;
    }
    size_t digits_len = (size_t)(dot - digits);
    if (digits_len == 0 || digits_len >= 18) {
        return false;
    }
    char buf[32];
    memcpy(buf, digits, digits_len);
    buf[digits_len] = '\0';
    char *end = NULL;
    long value = strtol(buf, &end, 10);
    if (!end || *end != '\0' || value < 0 || value > INT_MAX) {
        return false;
    }
    out->path = path;
    out->index = index;
    out->number = (int)value;
    out->width = (int)digits_len;
    out->padded = digits_len > 1 && digits[0] == '0';
    out->digits_off = (size_t)(digits - path);
    out->ext_off = (size_t)(dot - path);
    return true;
}

static int seq_file_cmp(const void *pa, const void *pb)
{
    const SeqFile *a = (const SeqFile *)pa;
    const SeqFile *b = (const SeqFile *)pb;
    size_t common = a->digits_off < b->digits_off ? a->digits_off : b->digits_off;
    int cmp = memcmp(a->path, b->path, common);
    if (cmp != 0) {
        return cmp;
    }
    if (a->digits_off != b->digits_off) {
        return a->digits_off < b->digits_off ? -1 : 1;
    }
    cmp = strcmp(a->path + a->ext_off, b->path + b->ext_off);
    if (cmp != 0) {
        return cmp;
    }
    if (a->number != b->number) {
        return a->number < b->number ? -1 : 1;
    }
    return 0;
}

static bool seq_file_same_group(const SeqFile *a, const SeqFile *b)
{
    if (a->digits_off != b->digits_off ||
        memcmp(a->path, b->path, a->digits_off) != 0) {
        return false;
    }
    return strcmp(a->path + a->ext_off, b->path + b->ext_off) == 0;
}

static char *seq_build_pattern(const SeqFile *file, bool uniform_width)
{
    char spec[16];
    if (uniform_width) {
        SDL_snprintf(spec, sizeof(spec), "%%0%dd", file->width);
    } else {
        fafan_strlcpy(spec, "%d", sizeof(spec));
    }
    const char *ext = file->path + file->ext_off;
    size_t len = file->digits_off + strlen(spec) + strlen(ext) + 1;
    char *pattern = (char *)SDL_malloc(len);
    if (!pattern) {
        return NULL;
    }
    SDL_snprintf(pattern, len, "%.*s%s%s", (int)file->digits_off, file->path,
                 spec, ext);
    return pattern;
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

void app_append_item(App *a, MediaItem *m)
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

    /* Group matching EXR frames into one image2 pattern per contiguous run. */
    int *seq_for_file = NULL;
    char **seq_patterns = NULL;
    bool *seq_loaded = NULL;
    int seq_count = 0;
    if (files.count > 1) {
        SeqFile *seq_files =
            (SeqFile *)SDL_calloc((size_t)files.count, sizeof(SeqFile));
        int seq_file_count = 0;
        if (seq_files) {
            for (int i = 0; i < files.count; i++) {
                if (seq_file_parse(files.items[i], i, &seq_files[seq_file_count])) {
                    seq_file_count++;
                }
            }
        }
        if (seq_file_count > 1) {
            qsort(seq_files, (size_t)seq_file_count, sizeof(SeqFile), seq_file_cmp);
            seq_for_file = (int *)SDL_malloc((size_t)files.count * sizeof(int));
            seq_patterns =
                (char **)SDL_calloc((size_t)files.count, sizeof(char *));
            seq_loaded = (bool *)SDL_calloc((size_t)files.count, sizeof(bool));
        }
        if (seq_for_file && seq_patterns && seq_loaded) {
            for (int i = 0; i < files.count; i++) {
                seq_for_file[i] = -1;
            }
            for (int i = 0; i < seq_file_count;) {
                int j = i + 1;
                while (j < seq_file_count &&
                       seq_file_same_group(&seq_files[i], &seq_files[j]) &&
                       seq_files[j].number == seq_files[j - 1].number + 1) {
                    j++;
                }
                int run = j - i;
                if (run >= 2) {
                    bool uniform = true;
                    for (int k = i + 1; k < j; k++) {
                        if (seq_files[k].width != seq_files[i].width) {
                            uniform = false;
                            break;
                        }
                    }
                    bool usable = true;
                    if (!uniform) {
                        for (int k = i; k < j; k++) {
                            if (seq_files[k].padded) {
                                usable = false;
                                break;
                            }
                        }
                    }
                    if (usable) {
                        char *pattern = seq_build_pattern(&seq_files[i], uniform);
                        if (pattern) {
                            int seq = seq_count++;
                            seq_patterns[seq] = pattern;
                            for (int k = i; k < j; k++) {
                                seq_for_file[seq_files[k].index] = seq;
                            }
                        }
                    }
                }
                i = run >= 2 ? j : i + 1;
            }
        } else {
            SDL_free(seq_for_file);
            seq_for_file = NULL;
            SDL_free(seq_patterns);
            seq_patterns = NULL;
            SDL_free(seq_loaded);
            seq_loaded = NULL;
        }
        SDL_free(seq_files);
    }

    int before = a->item_count;
    int failed = 0;
    char first_error[192] = {0};
    for (int i = 0; i < files.count && i < MAX_FILES_PER_BATCH; i++) {
        const char *load_path = files.items[i];
        if (seq_for_file && seq_for_file[i] >= 0) {
            int seq = seq_for_file[i];
            if (seq_loaded[seq]) {
                continue;
            }
            seq_loaded[seq] = true;
            load_path = seq_patterns[seq];
        }
        char err[192] = {0};
        MediaItem *m = media_open(load_path, a->renderer, a->audio_device,
                                  err, (int)sizeof(err));
        if (!m) {
            failed++;
            if (!first_error[0]) {
                fafan_strlcpy(first_error, err[0] ? err : "unknown error",
                              sizeof(first_error));
            }
            SDL_Log("fafan: failed to load '%s': %s", load_path,
                    err[0] ? err : "unknown error");
            continue;
        }
        SDL_Log("fafan: loaded '%s' kind=%s duration=%.3f tex=%dx%d audio=%d ready=%d",
                m->name,
                m->is_video ? (m->is_sequence ? "sequence" : "video") : "image",
                m->duration, m->src_w, m->src_h, m->has_audio, m->audio_ready);
        app_append_item(a, m);
    }
    if (a->audio_device) {
        app_bind_pending_audio(a);
    }
    int added = a->item_count - before;
    for (int i = 0; i < seq_count; i++) {
        SDL_free(seq_patterns[i]);
    }
    SDL_free(seq_patterns);
    SDL_free(seq_loaded);
    SDL_free(seq_for_file);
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
        app_update_window_title(a);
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

void app_flush_dialog_loads(App *a)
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

void app_flush_drop_batch(App *a)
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

void app_queue_drop(App *a, const char *path, float x, float y)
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
