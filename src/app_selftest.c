#include "app_internal.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static void test_click(App *a, float x, float y)
{
    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = x;
    e.button.y = y;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = x;
    e.button.y = y;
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

    float cx = r.x + r.w * 0.5f;
    float cy = r.y + r.h * 0.35f;

    /* A plain click selects without scrubbing. */
    double clicked_time = item->time;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = cx;
    e.button.y = cy;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = cx;
    e.button.y = cy;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (fabs(item->time - clicked_time) > 1e-9) {
        return false;
    }

    /* Right drag inside a video scrubs by mouse distance. Five frames of
       movement must advance five frames, not cover a fraction of the clip. */
    item->time = 0.0;
    item->tick_ns = SDL_GetTicksNS();
    media_request_seek(item, 0.0);
    for (int i = 0; i < 40 && fabs(item->shown_time) > 0.05; i++) {
        test_frame(a, 10);
    }
    double old_time = item->time;
    float scrub_start = cx;
    float scrub_end = cx + SCRUB_PIXELS_PER_FRAME * 5.0f;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = scrub_start;
    e.button.y = cy;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = scrub_end;
    e.motion.y = cy;
    e.motion.xrel = scrub_end - scrub_start;
    e.motion.state = SDL_BUTTON_RMASK;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_RIGHT;
    e.button.x = scrub_end;
    e.button.y = cy;
    app_handle_event(a, &e);
    test_frame(a, 0);
    if (item->time <= old_time + 0.01) {
        return false;
    }
    int frame_count = app_frame_count(item);
    int expected_frames = 5;
    if (frame_count > 1 && expected_frames >= frame_count) {
        expected_frames = frame_count - 1;
    }
    if (frame_count > 1 &&
        app_frame_index_at(item, item->time) != expected_frames) {
        return false;
    }

    /* Left drag moves the item. */
    float old_x = item->x;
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

static bool test_overlay(App *a)
{
    MediaItem *src = NULL;
    MediaItem *dst = NULL;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!m->is_video || m->overlay_group > 0) {
            continue;
        }
        if (!src) {
            src = m;
        } else {
            dst = m;
            break;
        }
    }
    if (!src || !dst) {
        return true;
    }

    app_clear_selection(a);
    app_fit_view(a);
    src->selected = true;
    a->anchor = src;
    test_frame(a, 0);

    SDL_FRect sr, dr;
    app_item_screen_rect(a, src, &sr);
    app_item_screen_rect(a, dst, &dr);
    float sx = sr.x + sr.w * 0.5f;
    float sy = sr.y + sr.h * 0.5f;
    float dx = dr.x + dr.w * 0.5f;
    float dy = dr.y + dr.h * 0.5f;

    SDL_Event e;
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.down = true;
    e.button.clicks = 1;
    e.button.x = sx;
    e.button.y = sy;
    app_handle_event(a, &e);
    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_MOTION;
    e.motion.x = dx;
    e.motion.y = dy;
    e.motion.xrel = dx - sx;
    e.motion.yrel = dy - sy;
    e.motion.state = SDL_BUTTON_LMASK;
    app_handle_event(a, &e);
    test_frame(a, 0);

    if (a->overlay_source != src || a->overlay_target != dst) {
        SDL_zero(e);
        e.type = SDL_EVENT_MOUSE_BUTTON_UP;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.x = dx;
        e.button.y = dy;
        app_handle_event(a, &e);
        return false;
    }

    SDL_zero(e);
    e.type = SDL_EVENT_MOUSE_BUTTON_UP;
    e.button.button = SDL_BUTTON_LEFT;
    e.button.x = dx;
    e.button.y = dy;
    app_handle_event(a, &e);
    test_frame(a, 0);

    if (src->overlay_group <= 0 || src->overlay_group != dst->overlay_group) {
        return false;
    }
    if (fabsf(src->x - dst->x) > 0.01f || fabsf(src->w - dst->w) > 0.01f) {
        return false;
    }
    float opacities[4];
    int count = app_overlay_opacities(a, src->overlay_group, opacities, 4);
    if (count != 2 || fabsf(opacities[0] - 0.5f) > 0.01f ||
        fabsf(opacities[1] - 0.5f) > 0.01f) {
        return false;
    }

    MediaItem *members[4];
    int member_count = app_overlay_members(a, src->overlay_group, members, 4);
    if (member_count != 2) {
        return false;
    }
    double sync_target = src->time;
    for (int i = 0; i < member_count; i++) {
        double expected = sync_target;
        if (members[i]->duration > 0.0 && expected > members[i]->duration) {
            expected = members[i]->duration;
        }
        if (members[i]->sync_group != src->sync_group ||
            fabs(members[i]->time - expected) > 0.01) {
            return false;
        }
    }
    int audio_index = -1;
    for (int i = 0; i < member_count; i++) {
        if (members[i]->has_audio) {
            audio_index = i;
            break;
        }
    }
    if (audio_index >= 0) {
        SDL_FRect mute;
        if (!app_overlay_mute_rect(a, src->overlay_group, audio_index, &mute)) {
            return false;
        }
        bool was_muted = members[audio_index]->muted;
        if (!app_overlay_slider_begin(a, mute.x + mute.w * 0.5f,
                                      mute.y + mute.h * 0.5f)) {
            return false;
        }
        if (members[audio_index]->muted == was_muted) {
            return false;
        }
        members[audio_index]->muted = was_muted;
        media_apply_mute(members[audio_index]);
    }

    SDL_FRect collapse;
    if (!app_overlay_collapse_rect(a, src->overlay_group, &collapse)) {
        return false;
    }
    if (!app_overlay_slider_begin(a, collapse.x + collapse.w * 0.5f,
                                  collapse.y + collapse.h * 0.5f)) {
        return false;
    }
    if (!members[0]->overlay_collapsed) {
        return false;
    }
    SDL_FRect collapsed_panel;
    if (app_overlay_panel_rect(a, src->overlay_group, &collapsed_panel)) {
        return false;
    }
    SDL_FRect arrow;
    if (!app_overlay_collapsed_rect(a, src->overlay_group, &arrow)) {
        return false;
    }
    if (!app_overlay_slider_begin(a, arrow.x + arrow.w * 0.5f,
                                  arrow.y + arrow.h * 0.5f)) {
        return false;
    }
    if (members[0]->overlay_collapsed) {
        return false;
    }

    SDL_FRect row, track;
    if (!app_overlay_slider_rect(a, src->overlay_group, 0, &row, &track)) {
        return false;
    }
    if (!app_overlay_slider_begin(a, track.x + track.w * 0.75f,
                                  row.y + row.h * 0.5f)) {
        return false;
    }
    a->overlay_slider_drag = false;
    count = app_overlay_opacities(a, src->overlay_group, opacities, 4);
    if (count != 2 || fabsf(opacities[0] - 0.75f) > 0.02f ||
        fabsf(opacities[0] + opacities[1] - 1.0f) > 0.01f) {
        return false;
    }

    /* Push both sliders to their maximum in turn; the second pass must still
       be able to reach the extreme instead of being blocked by the other
       logit. */
    SDL_FRect row0, row1, track0, track1;
    if (!app_overlay_slider_rect(a, src->overlay_group, 0, &row0, &track0) ||
        !app_overlay_slider_rect(a, src->overlay_group, 1, &row1, &track1)) {
        return false;
    }
    for (int pass = 0; pass < 3; pass++) {
        SDL_FRect *rowp = pass == 1 ? &row1 : &row0;
        SDL_FRect *t = pass == 1 ? &track1 : &track0;
        if (!app_overlay_slider_begin(a, t->x + t->w * 0.999f,
                                      rowp->y + rowp->h * 0.5f)) {
            return false;
        }
        a->overlay_slider_drag = false;
    }
    count = app_overlay_opacities(a, src->overlay_group, opacities, 4);
    if (count != 2 || opacities[0] < 0.98f || opacities[1] > 0.02f) {
        return false;
    }

    MediaItem *extra = NULL;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && m->overlay_group == 0 && m != src && m != dst) {
            extra = m;
            break;
        }
    }
    if (!extra) {
        return true;
    }

    app_clear_selection(a);
    app_fit_view(a);
    extra->selected = true;
    a->anchor = extra;
    test_frame(a, 0);

    SDL_FRect er, gr;
    app_item_screen_rect(a, extra, &er);
    MediaItem *group_top = app_overlay_top_member(a, src->overlay_group);
    if (!group_top) {
        return false;
    }
    app_item_screen_rect(a, group_top, &gr);
    float ex = er.x + er.w * 0.5f;
    float ey = er.y + er.h * 0.5f;
    float gx = gr.x + gr.w * 0.5f;
    float gy = gr.y + gr.h * 0.5f;

    SDL_Event se;
    SDL_zero(se);
    se.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
    se.button.button = SDL_BUTTON_LEFT;
    se.button.down = true;
    se.button.clicks = 1;
    se.button.x = ex;
    se.button.y = ey;
    app_handle_event(a, &se);
    SDL_zero(se);
    se.type = SDL_EVENT_MOUSE_MOTION;
    se.motion.x = gx;
    se.motion.y = gy;
    se.motion.xrel = gx - ex;
    se.motion.yrel = gy - ey;
    se.motion.state = SDL_BUTTON_LMASK;
    app_handle_event(a, &se);
    test_frame(a, 0);
    if (a->overlay_source != extra || !a->overlay_target) {
        SDL_zero(se);
        se.type = SDL_EVENT_MOUSE_BUTTON_UP;
        se.button.button = SDL_BUTTON_LEFT;
        se.button.x = gx;
        se.button.y = gy;
        app_handle_event(a, &se);
        return false;
    }
    SDL_zero(se);
    se.type = SDL_EVENT_MOUSE_BUTTON_UP;
    se.button.button = SDL_BUTTON_LEFT;
    se.button.x = gx;
    se.button.y = gy;
    app_handle_event(a, &se);
    test_frame(a, 0);

    count = app_overlay_members(a, src->overlay_group, NULL, 0);
    if (count != 3) {
        return false;
    }
    member_count = app_overlay_members(a, src->overlay_group, members, 4);
    sync_target = src->time;
    for (int i = 0; i < member_count; i++) {
        double expected = sync_target;
        if (members[i]->duration > 0.0 && expected > members[i]->duration) {
            expected = members[i]->duration;
        }
        if (members[i]->sync_group != src->sync_group ||
            fabs(members[i]->time - expected) > 0.01) {
            return false;
        }
    }
    float p3[4];
    count = app_overlay_opacities(a, src->overlay_group, p3, 4);
    if (count != 3 || fabsf(p3[0] - 1.0f / 3.0f) > 0.02f ||
        fabsf(p3[1] - 1.0f / 3.0f) > 0.02f ||
        fabsf(p3[2] - 1.0f / 3.0f) > 0.02f) {
        return false;
    }
    app_overlay_toggle_collapsed(a, src->overlay_group);
    return src->overlay_collapsed;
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

    if (!fafan_version_is_newer("v0.0.2", "0.0.1") ||
        !fafan_version_is_newer("1.0.0", "0.99.99") ||
        fafan_version_is_newer("0.0.1", "0.0.1") ||
        fafan_version_is_newer("0.0.1", "0.0.2") ||
        fafan_version_is_newer("banana", "0.0.1") ||
        !fafan_version_is_newer("v1.2.3", "1.2.2")) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: version comparison");
        return false;
    }
    test_append(summary, sizeof(summary), &used, " | update=ok");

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

    bool overlay_ok = test_overlay(a);
    if (!overlay_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: drag-to-overlay interaction. %s", summary);
        return false;
    }
    if (video_count >= 2) {
        test_append(summary, sizeof(summary), &used, " | overlay=ok");
    }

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
        bool had_overlay = false;
        int overlay_group_before = 0;
        float overlay_p_before = 0.0f;
        bool overlay_collapsed_before = false;
        for (int i = 0; i < a->item_count; i++) {
            if (a->items[i]->overlay_group > 0) {
                had_overlay = true;
                overlay_group_before = a->items[i]->overlay_group;
                app_overlay_opacities(a, overlay_group_before,
                                      &overlay_p_before, 1);
                MediaItem *top = app_overlay_top_member(a, overlay_group_before);
                overlay_collapsed_before = top && top->overlay_collapsed;
                break;
            }
        }
        bool loaded_overlay = !had_overlay;
        if (app_save_board(a, board_path) && app_load_board(a, board_path)) {
            if (had_overlay) {
                float loaded_p = 0.0f;
                for (int i = 0; i < a->item_count; i++) {
                    if (a->items[i]->overlay_group == overlay_group_before) {
                        loaded_overlay = true;
                        break;
                    }
                }
                if (loaded_overlay) {
                    app_overlay_opacities(a, overlay_group_before, &loaded_p, 1);
                    MediaItem *top =
                        app_overlay_top_member(a, overlay_group_before);
                    bool collapsed = top && top->overlay_collapsed;
                    loaded_overlay =
                        fabsf(loaded_p - overlay_p_before) < 0.01f &&
                        collapsed == overlay_collapsed_before;
                }
            }
            board_ok = a->item_count == before_items && loaded_overlay;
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

    bool had_loaded_overlay = false;
    for (int i = 0; i < a->item_count; i++) {
        if (a->items[i]->overlay_group > 0) {
            had_loaded_overlay = true;
            break;
        }
    }
    if (had_loaded_overlay) {
        app_select_all(a);
        test_key(a, SDLK_U, SDL_KMOD_SHIFT);
        for (int i = 0; i < a->item_count; i++) {
            if (a->items[i]->overlay_group > 0) {
                SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                             "FAIL: unoverlay left a group. %s", summary);
                return false;
            }
        }
        test_append(summary, sizeof(summary), &used, " | unoverlay=ok");
    }

    /* Update alert: the floating button opens the dialog, Esc closes it, and
       Later dismisses it without losing the button. */
    a->update_available = true;
    a->update_popup_open = false;
    fafan_strlcpy(a->update_version, "9.9.9", sizeof(a->update_version));
    fafan_strlcpy(a->update_url, "https://github.com/OrangIPA/fafan-proto/releases",
                  sizeof(a->update_url));
    test_frame(a, 0);
    SDL_FRect update_button;
    app_update_button_rect(a, &update_button);
    test_click(a, update_button.x + update_button.w * 0.5f,
               update_button.y + update_button.h * 0.5f);
    test_frame(a, 0);
    bool update_ok = a->update_popup_open;
    if (update_ok) {
        test_key(a, SDLK_ESCAPE, SDL_KMOD_NONE);
        update_ok = !a->update_popup_open;
    }
    if (update_ok) {
        a->update_popup_open = true;
        SDL_FRect later;
        app_update_later_rect(a, &later);
        test_click(a, later.x + later.w * 0.5f, later.y + later.h * 0.5f);
        update_ok = !a->update_popup_open && a->update_available;
    }
    a->update_available = false;
    a->update_popup_open = false;
    a->update_version[0] = '\0';
    a->update_url[0] = '\0';
    test_frame(a, 0);
    if (!update_ok) {
        SDL_snprintf(a->test_summary, sizeof(a->test_summary),
                     "FAIL: update alert interaction. %s", summary);
        return false;
    }
    test_append(summary, sizeof(summary), &used, " | update_ui=ok");

    test_append(summary, sizeof(summary), &used, " | PASS");
    fafan_strlcpy(a->test_summary, summary, sizeof(a->test_summary));
    a->test_passed = true;
    return true;
}
