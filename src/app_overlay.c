#include "app_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OVERLAY_PANEL_W 360.0f
#define OVERLAY_PANEL_PAD 10.0f
#define OVERLAY_PANEL_TITLE_H 20.0f
#define OVERLAY_ROW_H 26.0f
#define OVERLAY_LABEL_W 104.0f
#define OVERLAY_PCT_W 54.0f
#define OVERLAY_MUTE_W 22.0f
#define OVERLAY_MUTE_GAP 6.0f

int app_overlay_members(const App *a, int group, MediaItem **out, int max)
{
    int n = 0;
    if (!a || group <= 0) {
        return 0;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group == group) {
            if (out && n < max) {
                out[n] = m;
            }
            n++;
        }
    }
    return n;
}

MediaItem *app_overlay_top_member(const App *a, int group)
{
    if (!a || group <= 0) {
        return NULL;
    }
    for (int i = a->item_count - 1; i >= 0; i--) {
        if (a->items[i]->overlay_group == group) {
            return a->items[i];
        }
    }
    return NULL;
}

bool app_overlay_is_top_member(const App *a, const MediaItem *item)
{
    if (!a || !item || item->overlay_group <= 0) {
        return true;
    }
    return app_overlay_top_member(a, item->overlay_group) == item;
}

int app_overlay_opacities(const App *a, int group, float *out, int max)
{
    if (!a || group <= 0) {
        return 0;
    }
    double max_weight = -HUGE_VAL;
    int count = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        if ((double)m->overlay_weight > max_weight) {
            max_weight = (double)m->overlay_weight;
        }
        count++;
    }
    if (count == 0) {
        return 0;
    }

    double sum = 0.0;
    int k = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        double e = exp((double)m->overlay_weight - max_weight);
        if (out && k < max) {
            out[k] = (float)e;
        }
        sum += e;
        k++;
    }
    if (!(sum > 0.0)) {
        for (int i = 0; i < count && i < max && out; i++) {
            out[i] = 1.0f / (float)count;
        }
        return count;
    }
    for (int i = 0; i < count && i < max && out; i++) {
        out[i] = (float)((double)out[i] / sum);
    }
    return count;
}

void app_overlay_sync_rect(App *a, int group)
{
    MediaItem *top = app_overlay_top_member(a, group);
    if (!top) {
        return;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        m->x = top->x;
        m->y = top->y;
        m->w = top->w;
        m->h = top->h;
        m->overlay_collapsed = top->overlay_collapsed;
    }
    if (top->base_w > 0.0f) {
        top->scale = top->w / top->base_w;
    }
}

static bool group_seen_before(const App *a, int index, int group)
{
    for (int i = 0; i < index; i++) {
        if (a->items[i]->overlay_group == group) {
            return true;
        }
    }
    return false;
}

void app_overlay_normalize(App *a)
{
    if (!a) {
        return;
    }

    /* A group needs at least two videos. */
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group <= 0) {
            continue;
        }
        int count = 0;
        for (int j = 0; j < a->item_count; j++) {
            if (a->items[j]->overlay_group == m->overlay_group) {
                count++;
            }
        }
        if (count < 2) {
            m->overlay_group = 0;
            m->overlay_weight = 0.0f;
        }
    }

    int next_group = 1;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group <= 0 || group_seen_before(a, i, m->overlay_group)) {
            continue;
        }
        app_overlay_sync_rect(a, m->overlay_group);
        if (m->overlay_group >= next_group) {
            next_group = m->overlay_group + 1;
        }
    }
    a->next_overlay_group = next_group;
    if (a->overlay_source && a->overlay_source->overlay_group > 0) {
        a->overlay_source = NULL;
        a->overlay_target = NULL;
    }
    if (a->overlay_slider_drag &&
        app_overlay_members(a, a->overlay_slider_group, NULL, 0) < 2) {
        a->overlay_slider_drag = false;
    }
}

static void overlay_move_group_to_top(App *a, int group)
{
    MediaItem **tmp =
        (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
    if (!tmp) {
        return;
    }
    int w = 0;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->overlay_group != group) {
            tmp[w++] = a->items[i];
        }
    }
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->overlay_group == group) {
            tmp[w++] = a->items[i];
        }
    }
    memcpy(a->items, tmp, (size_t)a->item_count * sizeof(MediaItem *));
    SDL_free(tmp);
}

bool app_overlay_apply(App *a, MediaItem *source, MediaItem *target)
{
    if (!a || !source || !target || source == target) {
        return false;
    }
    if (!source->is_video || !target->is_video) {
        return false;
    }
    if (source->overlay_group > 0 &&
        source->overlay_group != target->overlay_group) {
        return false;
    }

    int group = target->overlay_group;
    if (group <= 0) {
        group = a->next_overlay_group++;
        target->overlay_group = group;
        target->overlay_weight = 0.0f;
    }
    source->overlay_group = group;
    source->overlay_weight = 0.0f;

    float x = target->x;
    float y = target->y;
    float w = target->w;
    float h = target->h;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        m->x = x;
        m->y = y;
        m->w = w;
        m->h = h;
        m->overlay_weight = 0.0f;
        m->overlay_collapsed = false;
    }

    overlay_move_group_to_top(a, group);
    app_overlay_sync_rect(a, group);

    app_clear_selection(a);
    int count = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group == group) {
            m->selected = true;
            count++;
        }
    }
    a->anchor = source;
    app_overlay_normalize(a);
    app_sync_selected(a, false);
    app_toast(a, "Overlaid %d videos - synced", count);
    return true;
}

static void overlay_dissolve_group(App *a, int group)
{
    MediaItem *top = app_overlay_top_member(a, group);
    int count = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        m->overlay_group = 0;
        m->overlay_weight = 0.0f;
        m->overlay_collapsed = false;
        count++;
    }
    if (count > 0) {
        app_clear_selection(a);
        if (top) {
            top->selected = true;
            a->anchor = top;
        }
        app_toast(a, "Unoverlaid %d videos", count);
        app_overlay_normalize(a);
    }
}

void app_unoverlay_selected(App *a)
{
    if (!a) {
        return;
    }
    int groups[64];
    int group_count = 0;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!m->selected || m->overlay_group <= 0) {
            continue;
        }
        bool seen = false;
        for (int k = 0; k < group_count; k++) {
            if (groups[k] == m->overlay_group) {
                seen = true;
                break;
            }
        }
        if (!seen && group_count < ARRAY_LEN(groups)) {
            groups[group_count++] = m->overlay_group;
        }
    }
    for (int i = 0; i < group_count; i++) {
        overlay_dissolve_group(a, groups[i]);
    }
}

bool app_overlay_close_rect(const App *a, int group, SDL_FRect *out)
{
    SDL_FRect panel;
    if (!app_overlay_panel_rect(a, group, &panel) || !out) {
        return false;
    }
    out->w = 74.0f;
    out->h = 16.0f;
    out->x = panel.x + panel.w - out->w - 8.0f;
    out->y = panel.y + 3.0f;
    return true;
}

void app_overlay_clear_drag(App *a)
{
    if (!a) {
        return;
    }
    a->overlay_source = NULL;
    a->overlay_target = NULL;
    a->overlay_cancelled = false;
}

void app_overlay_begin_drag(App *a, MediaItem *source)
{
    app_overlay_clear_drag(a);
    if (!a || !source || !source->is_video || source->overlay_group > 0) {
        return;
    }
    a->overlay_source = source;
}

void app_overlay_cancel_drag(App *a)
{
    if (!a) {
        return;
    }
    a->overlay_cancelled = true;
    a->overlay_target = NULL;
}

void app_overlay_update_drag(App *a)
{
    if (!a) {
        return;
    }
    if (a->drag != DRAG_MOVE) {
        app_overlay_clear_drag(a);
        return;
    }
    if (!a->overlay_source || a->overlay_cancelled ||
        a->overlay_source->overlay_group > 0) {
        a->overlay_target = NULL;
        return;
    }

    MediaItem *target = NULL;
    for (int i = a->item_count - 1; i >= 0; i--) {
        MediaItem *m = a->items[i];
        if (m == a->overlay_source || !m->is_video || m->selected) {
            continue;
        }
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        if (app_point_in_rect(a->mouse_x, a->mouse_y, &r)) {
            target = m;
            break;
        }
    }

    a->overlay_target = target;
}

static bool overlay_rect_hits_other_item(const App *a, int group,
                                         const SDL_FRect *rect)
{
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group == group) {
            continue;
        }
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        if (SDL_HasRectIntersectionFloat(rect, &r)) {
            return true;
        }
    }
    return false;
}

static bool overlay_place_rect(const App *a, int group, const SDL_FRect *anchor,
                               float w, float h, SDL_FRect *out)
{
    if (!a || !anchor || !out) {
        return false;
    }
    float max_x = (float)a->win_w - w - 8.0f;
    float max_y = (float)a->win_h - 34.0f - h;
    if (max_x < 8.0f || max_y < 48.0f) {
        return false;
    }
    float candidates[4][2] = {
        {anchor->x + (anchor->w - w) * 0.5f, anchor->y - h - 12.0f},
        {anchor->x + (anchor->w - w) * 0.5f, anchor->y + anchor->h + 10.0f},
        {anchor->x + anchor->w + 12.0f, anchor->y + (anchor->h - h) * 0.5f},
        {anchor->x - w - 12.0f, anchor->y + (anchor->h - h) * 0.5f},
    };
    for (int i = 0; i < 4; i++) {
        float x = candidates[i][0];
        float y = candidates[i][1];
        if (x < 8.0f || y < 48.0f || x > max_x || y > max_y) {
            continue;
        }
        SDL_FRect r = {x, y, w, h};
        if (!overlay_rect_hits_other_item(a, group, &r)) {
            *out = r;
            return true;
        }
    }
    return false;
}

bool app_overlay_panel_rect(const App *a, int group, SDL_FRect *out)
{
    int count = app_overlay_members(a, group, NULL, 0);
    MediaItem *top = app_overlay_top_member(a, group);
    if (count < 2 || !top || !out || top->overlay_collapsed) {
        return false;
    }
    SDL_FRect r;
    app_item_screen_rect(a, top, &r);
    if (r.x > (float)a->win_w || r.y > (float)a->win_h ||
        r.x + r.w < 0.0f || r.y + r.h < 0.0f) {
        return false;
    }
    float w = fminf(OVERLAY_PANEL_W, (float)a->win_w - 16.0f);
    if (w < 180.0f) {
        w = 180.0f;
    }
    float h = OVERLAY_PANEL_PAD * 2.0f + OVERLAY_PANEL_TITLE_H +
              (float)count * OVERLAY_ROW_H;
    SDL_FRect placed;
    if (overlay_place_rect(a, group, &r, w, h, &placed)) {
        *out = placed;
        return true;
    }
    float x = r.x + (r.w - w) * 0.5f;
    float y = r.y - h - 12.0f;
    if (y < 48.0f) {
        y = r.y + r.h + 10.0f;
    }
    x = fafan_clampf(x, 8.0f, fmaxf(8.0f, (float)a->win_w - w - 8.0f));
    y = fafan_clampf(y, 48.0f, fmaxf(48.0f, (float)a->win_h - 34.0f - h));
    out->x = x;
    out->y = y;
    out->w = w;
    out->h = h;
    return true;
}

static bool overlay_row_rect(const App *a, int group, int index, int *count_out,
                             SDL_FRect *row, SDL_FRect *track, SDL_FRect *mute)
{
    SDL_FRect panel;
    int count = app_overlay_members(a, group, NULL, 0);
    if (!app_overlay_panel_rect(a, group, &panel) || index < 0 ||
        index >= count || !row || !track) {
        return false;
    }
    row->x = panel.x + OVERLAY_PANEL_PAD;
    row->y = panel.y + OVERLAY_PANEL_PAD + OVERLAY_PANEL_TITLE_H +
             (float)index * OVERLAY_ROW_H;
    row->w = panel.w - OVERLAY_PANEL_PAD * 2.0f;
    row->h = OVERLAY_ROW_H;

    track->x = row->x + OVERLAY_LABEL_W;
    track->y = row->y + row->h * 0.5f - 3.0f;
    track->w = row->w - OVERLAY_LABEL_W - OVERLAY_MUTE_W - OVERLAY_MUTE_GAP -
               OVERLAY_PCT_W - 8.0f;
    track->h = 6.0f;
    if (mute) {
        mute->x = track->x + track->w + OVERLAY_MUTE_GAP;
        mute->y = row->y + (row->h - 20.0f) * 0.5f;
        mute->w = OVERLAY_MUTE_W;
        mute->h = 20.0f;
    }
    if (count_out) {
        *count_out = count;
    }
    return track->w >= 20.0f;
}

bool app_overlay_slider_rect(const App *a, int group, int index,
                             SDL_FRect *row, SDL_FRect *track)
{
    return overlay_row_rect(a, group, index, NULL, row, track, NULL);
}

bool app_overlay_mute_rect(const App *a, int group, int index, SDL_FRect *out)
{
    SDL_FRect row, track;
    return overlay_row_rect(a, group, index, NULL, &row, &track, out);
}

bool app_overlay_collapsed_rect(const App *a, int group, SDL_FRect *out)
{
    MediaItem *top = app_overlay_top_member(a, group);
    if (!top || !top->overlay_collapsed || !out) {
        return false;
    }
    SDL_FRect r;
    app_item_screen_rect(a, top, &r);
    if (r.x > (float)a->win_w || r.y > (float)a->win_h ||
        r.x + r.w < 0.0f || r.y + r.h < 0.0f) {
        return false;
    }
    SDL_FRect placed;
    if (overlay_place_rect(a, group, &r, 30.0f, 22.0f, &placed)) {
        *out = placed;
        return true;
    }
    out->w = 30.0f;
    out->h = 22.0f;
    out->x = r.x + (r.w - out->w) * 0.5f;
    out->y = r.y - out->h - 10.0f;
    if (out->y < 48.0f) {
        out->y = r.y + r.h + 10.0f;
    }
    out->x = fafan_clampf(out->x, 8.0f,
                          fmaxf(8.0f, (float)a->win_w - out->w - 8.0f));
    out->y = fafan_clampf(out->y, 48.0f,
                          fmaxf(48.0f, (float)a->win_h - 34.0f - out->h));
    return true;
}

bool app_overlay_collapse_rect(const App *a, int group, SDL_FRect *out)
{
    SDL_FRect panel;
    if (!app_overlay_panel_rect(a, group, &panel) || !out) {
        return false;
    }
    out->x = panel.x + 6.0f;
    out->y = panel.y + 3.0f;
    out->w = 16.0f;
    out->h = 16.0f;
    return true;
}

void app_overlay_toggle_collapsed(App *a, int group)
{
    MediaItem *top = app_overlay_top_member(a, group);
    if (!top) {
        return;
    }
    bool collapsed = !top->overlay_collapsed;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group == group) {
            m->overlay_collapsed = collapsed;
        }
    }
}

/* Softmax is invariant to a constant shift. Keep the largest logit at zero
   before every edit so the other logits cannot slowly drift into the clamp and
   block a slider from reaching high or low opacities. */
static void overlay_recenter_weights(App *a, int group)
{
    double max_weight = -HUGE_VAL;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group != group) {
            continue;
        }
        if ((double)m->overlay_weight > max_weight) {
            max_weight = (double)m->overlay_weight;
        }
    }
    if (!isfinite(max_weight)) {
        return;
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group == group) {
            m->overlay_weight = (float)((double)m->overlay_weight - max_weight);
        }
    }
}

static void overlay_set_slider(App *a, int group, int index, float value)
{
    MediaItem *members[64];
    int n = app_overlay_members(a, group, members, ARRAY_LEN(members));
    if (index < 0 || index >= n) {
        return;
    }
    value = fafan_clampf(value, 0.002f, 0.998f);
    overlay_recenter_weights(a, group);
    double sum_other = 0.0;
    for (int i = 0; i < n; i++) {
        if (i != index) {
            sum_other += exp((double)members[i]->overlay_weight);
        }
    }
    if (!(sum_other > 0.0)) {
        return;
    }
    double logit = log((double)value * sum_other / (1.0 - (double)value));
    if (!isfinite(logit)) {
        return;
    }
    members[index]->overlay_weight =
        (float)fafan_clampd(logit, -24.0, 24.0);
    overlay_recenter_weights(a, group);
}

bool app_overlay_slider_begin(App *a, float x, float y)
{
    if (!a) {
        return false;
    }
    for (int i = a->item_count - 1; i >= 0; i--) {
        MediaItem *m = a->items[i];
        if (m->overlay_group <= 0 || !app_overlay_is_top_member(a, m)) {
            continue;
        }
        int group = m->overlay_group;
        if (m->overlay_collapsed) {
            SDL_FRect arrow;
            if (app_overlay_collapsed_rect(a, group, &arrow) &&
                app_point_in_rect(x, y, &arrow)) {
                app_overlay_toggle_collapsed(a, group);
                return true;
            }
            continue;
        }
        SDL_FRect panel;
        if (!app_overlay_panel_rect(a, group, &panel) ||
            !app_point_in_rect(x, y, &panel)) {
            continue;
        }
        SDL_FRect collapse;
        if (app_overlay_collapse_rect(a, group, &collapse) &&
            app_point_in_rect(x, y, &collapse)) {
            app_overlay_toggle_collapsed(a, group);
            return true;
        }
        SDL_FRect close;
        if (app_overlay_close_rect(a, group, &close) &&
            app_point_in_rect(x, y, &close)) {
            overlay_dissolve_group(a, group);
            return true;
        }
        MediaItem *members[64];
        int count = app_overlay_members(a, group, members, ARRAY_LEN(members));
        for (int k = 0; k < count; k++) {
            SDL_FRect row, track, mute;
            if (!overlay_row_rect(a, group, k, NULL, &row, &track, &mute)) {
                continue;
            }
            if (app_point_in_rect(x, y, &mute)) {
                MediaItem *member = members[k];
                if (member->has_audio) {
                    member->muted = !member->muted;
                    media_apply_mute(member);
                    if (!member->audio_ready) {
                        app_toast(a, "No audio output device");
                    }
                }
                return true;
            }
            if (app_point_in_rect(x, y, &row)) {
                a->overlay_slider_drag = true;
                a->overlay_slider_group = group;
                a->overlay_slider_index = k;
                float value = fafan_clampf((x - track.x) / track.w, 0.002f, 0.998f);
                overlay_set_slider(a, group, k, value);
                return true;
            }
        }
        return true;
    }
    return false;
}

void app_overlay_slider_drag_to(App *a, float x)
{
    if (!a || !a->overlay_slider_drag) {
        return;
    }
    SDL_FRect row, track;
    if (!overlay_row_rect(a, a->overlay_slider_group, a->overlay_slider_index,
                          NULL, &row, &track, NULL)) {
        return;
    }
    float value = fafan_clampf((x - track.x) / track.w, 0.002f, 0.998f);
    overlay_set_slider(a, a->overlay_slider_group, a->overlay_slider_index,
                       value);
}
