#include "app_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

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
int app_collect_targets(App *a, MediaItem **out, int cap, bool expand_groups)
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

int app_collect_group_targets(App *a, MediaItem *item, MediaItem **out, int cap)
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

void app_prune_groups(App *a)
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

void app_set_targets_playing(App *a, MediaItem **targets, int n, bool playing)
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
    int n = app_collect_targets(a, targets, a->item_count, true);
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
    app_set_targets_playing(a, targets, n, !any_playing);
    SDL_free(targets);
}

void app_set_playback(App *a, bool playing)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = app_collect_targets(a, targets, a->item_count, true);
    if (n > 0) {
        app_set_targets_playing(a, targets, n, playing);
    }
    SDL_free(targets);
}

enum {
    SEEK_MODE_EXACT,
    SEEK_MODE_PREVIEW,
    SEEK_MODE_FRAME,
};

static void app_seek_group_to_mode(App *a, MediaItem *item, double target, int mode)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = app_collect_group_targets(a, item, targets, a->item_count);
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
        if (mode == SEEK_MODE_FRAME) {
            media_request_seek_frame(m, t);
        } else if (mode == SEEK_MODE_PREVIEW) {
            media_request_seek_preview(m, t);
        } else {
            media_request_seek(m, t);
        }
    }
    SDL_free(targets);
}

void app_seek_group_to(App *a, MediaItem *item, double target, bool preview)
{
    app_seek_group_to_mode(a, item, target,
                           preview ? SEEK_MODE_PREVIEW : SEEK_MODE_EXACT);
}

void app_seek_group_to_frame(App *a, MediaItem *item, double target)
{
    app_seek_group_to_mode(a, item, target, SEEK_MODE_FRAME);
}

void app_seek_selected(App *a, double seconds)
{
    MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!targets) {
        return;
    }
    int n = app_collect_targets(a, targets, a->item_count, true);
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
    int n = app_collect_targets(a, targets, a->item_count, true);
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
    int n = app_collect_targets(a, targets, a->item_count, true);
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
    int n = app_collect_targets(a, targets, a->item_count, true);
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
    int n = app_collect_targets(a, targets, a->item_count, false);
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
            if (m == a->overlay_source || m == a->overlay_target) {
                app_overlay_clear_drag(a);
            }
            media_close(m);
            removed++;
        } else {
            a->items[w++] = m;
        }
    }
    a->item_count = w;
    if (removed > 0) {
        app_overlay_normalize(a);
        app_prune_groups(a);
        if (!a->anchor) {
            for (int i = a->item_count - 1; i >= 0; i--) {
                if (a->items[i]->selected) {
                    a->anchor = a->items[i];
                    break;
                }
            }
        }
        app_update_window_title(a);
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

void app_update_clocks(App *a)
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
