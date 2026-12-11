#include "app_internal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Board files                                                              */
/* ------------------------------------------------------------------------- */

static uint64_t app_board_signature(const App *a);

void app_clear_board(App *a)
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
    a->scrub_from_bar = false;
    a->next_group_id = 1;
    a->next_overlay_group = 1;
    a->overlay_slider_drag = false;
    app_overlay_clear_drag(a);
    a->board_path[0] = '\0';
    a->autosave_signature = app_board_signature(a);
    a->autosave_pending = false;
    a->autosave_due_ns = 0;
    app_update_window_title(a);
}

static bool board_path_found(const char *path, SDL_PathInfo *info)
{
    if (SDL_GetPathInfo(path, info)) {
        return true;
    }
    if (fafan_path_is_sequence_pattern(path)) {
        int first = 0;
        return fafan_sequence_first_frame(path, &first);
    }
    return false;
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
        h = board_hash_float(h, m->w);
        h = board_hash_float(h, m->h);
        h = board_hash_u64(h, (uint64_t)(m->overlay_group < 0 ? 0 : m->overlay_group));
        h = board_hash_float(h, m->overlay_weight);
        h = board_hash_u64(h, m->overlay_collapsed ? 1u : 0u);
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
                         "item %.6f %.6f %.6f %d %d %d %d %.6f\t%s\t%s\t%d %.6f %.6f %.6f %d\n",
                         (double)m->x, (double)m->y, (double)m->scale,
                         m->loop ? 1 : 0, m->muted ? 1 : 0, m->sync_group,
                         m == a->anchor ? 1 : 0, m->time, rel, abs,
                         m->overlay_group, (double)m->overlay_weight,
                         (double)m->w, (double)m->h,
                         m->overlay_collapsed ? 1 : 0) == 0) {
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
    app_update_window_title(a);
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

void app_autosave_update(App *a, bool force)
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
        const char *extra = tab ? strchr(tab + 1, '\t') : NULL;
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
            size_t abs_len = extra ? (size_t)(extra - (tab + 1)) : strlen(tab + 1);
            if (abs_len >= sizeof(abs)) {
                abs_len = sizeof(abs) - 1;
            }
            memcpy(abs, tab + 1, abs_len);
            abs[abs_len] = '\0';
        } else {
            fafan_strlcpy(abs, rest, sizeof(abs));
        }

        int overlay_group = 0;
        int overlay_collapsed = 0;
        double overlay_weight = 0.0;
        double overlay_w = 0.0;
        double overlay_h = 0.0;
        if (extra) {
            sscanf(extra + 1, "%d %lf %lf %lf %d", &overlay_group,
                   &overlay_weight, &overlay_w, &overlay_h, &overlay_collapsed);
        }

        char resolved[BOARD_PATH_CAP];
        resolved[0] = '\0';
        SDL_PathInfo info;
        bool found = false;
        if (rel[0]) {
            fafan_path_join(board_dir, rel, resolved, sizeof(resolved));
            if (board_path_found(resolved, &info)) {
                found = true;
            }
        }
        if (!found && abs[0]) {
            char abs_path[BOARD_PATH_CAP];
            fafan_path_absolute(abs, abs_path, sizeof(abs_path));
            if (board_path_found(abs_path, &info)) {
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
        m->overlay_group = overlay_group > 0 ? overlay_group : 0;
        m->overlay_weight =
            (float)fafan_clampd(overlay_weight, -12.0, 12.0);
        m->overlay_collapsed = overlay_collapsed != 0;
        if (m->overlay_group > 0 && overlay_w > 0.0 && overlay_h > 0.0) {
            m->w = (float)overlay_w;
            m->h = (float)overlay_h;
        }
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

    app_overlay_normalize(a);
    app_prune_groups(a);
    app_clear_selection(a);
    a->anchor = anchor_item;
    a->hover = NULL;
    a->drag = DRAG_NONE;
    a->drag_item = NULL;
    a->scrub_from_bar = false;
    a->overlay_slider_drag = false;
    app_overlay_clear_drag(a);

    if (have_view && fafan_isfinite(view_zoom) && fafan_isfinite(view_pan_x) &&
        fafan_isfinite(view_pan_y)) {
        a->zoom = fafan_clampf((float)view_zoom, ZOOM_MIN, ZOOM_MAX);
        a->pan_x = (float)view_pan_x;
        a->pan_y = (float)view_pan_y;
    } else {
        app_fit_view(a);
    }

    fafan_strlcpy(a->board_path, path, sizeof(a->board_path));
    app_update_window_title(a);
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

bool app_board_dir_init(App *a)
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

bool app_select_board(App *a, const char *path)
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
