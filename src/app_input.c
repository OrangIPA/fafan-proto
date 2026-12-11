#include "app_internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static const SDL_DialogFileFilter kOpenFilters[] = {
    {"Media files",
     "mp4;mkv;webm;mov;avi;m4v;mpg;mpeg;ts;m2ts;ogv;wmv;flv;gif;apng;png;jpg;jpeg;webp;bmp;tif;tiff;avif;exr"},
    {"All files", "*"},
};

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

/* Body scrubbing is relative: the same mouse distance steps the same number
   of frames regardless of clip length. The scrub bar keeps its absolute
   progress-bar behavior. */

static double app_scrub_target_from_drag(const App *a, MediaItem *item, float mx)
{
    float dx = mx - a->scrub_start_mx;
    int frames = app_frame_count(item);
    if (frames > 0 && item->fps > 0.01) {
        int base = app_frame_index_at(item, a->scrub_start_time);
        int delta = (int)(dx / SCRUB_PIXELS_PER_FRAME);
        int frame = base + delta;
        if (frame < 0) {
            frame = 0;
        } else if (frame >= frames) {
            frame = frames - 1;
        }
        return app_frame_time(item, frame);
    }
    double fps = item->fps > 0.01 ? item->fps : 30.0;
    double target = a->scrub_start_time +
                    (double)(dx / SCRUB_PIXELS_PER_FRAME) / fps;
    if (target < 0.0) {
        target = 0.0;
    } else if (item->duration > 0.0 && target > item->duration) {
        target = item->duration;
    }
    return target;
}

/* A press on the scrub bar seeks immediately. A press inside the video body
   waits until the mouse actually moves, so a plain click still only selects. */
static void app_begin_scrub(App *a, MediaItem *item, float mx, bool seek_now)
{
    a->drag = DRAG_SCRUB;
    a->drag_item = item;
    a->drag_mx = mx;
    a->drag_my = a->mouse_y;
    a->drag_last_mx = mx;
    a->drag_last_my = a->mouse_y;
    a->drag_moved = false;
    a->scrub_last_request_ns = seek_now ? SDL_GetTicksNS() : 0;
    a->scrub_start_time = item->time;
    a->scrub_start_mx = mx;
    if (!seek_now) {
        a->scrub_target = item->time;
        a->scrub_exact_sent = true;
        return;
    }
    app_pause_scrub_group(a, item);
    SDL_FRect r;
    app_item_screen_rect(a, item, &r);
    float frac = r.w > 0.0f ? (mx - r.x) / r.w : 0.0f;
    frac = fafan_clampf(frac, 0.0f, 1.0f);
    double target = app_scrub_target(item, frac);
    a->scrub_target = target;
    a->scrub_exact_sent = false;
    app_seek_group_to(a, item, target, true);
}

static void app_click_hud(App *a, MediaItem *item, float mx, float my)
{
    SDL_FRect play, mute, loop, bar;
    app_item_hud_rects(a, item, &play, &mute, &loop, &bar);
    if (play.w > 0.0f && app_point_in_rect(mx, my, &play)) {
        MediaItem **targets = (MediaItem **)SDL_malloc((size_t)a->item_count * sizeof(MediaItem *));
        if (targets) {
            int n = app_collect_group_targets(a, item, targets, a->item_count);
            bool any_playing = false;
            for (int i = 0; i < n; i++) {
                if (targets[i]->playing) {
                    any_playing = true;
                }
            }
            app_set_targets_playing(a, targets, n, !any_playing);
            SDL_free(targets);
        }
        return;
    }
    if (mute.w > 0.0f && app_point_in_rect(mx, my, &mute)) {
        item->muted = !item->muted;
        media_apply_mute(item);
        if (!item->audio_ready) {
            app_toast(a, "No audio output device");
        } else {
            app_toast(a, "%s %s", item->muted ? "Muted" : "Unmuted", item->name);
        }
        return;
    }
    if (loop.w > 0.0f && app_point_in_rect(mx, my, &loop)) {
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
    if (app_update_popup_key(a, key, repeat)) {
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
            if (mod & SDL_KMOD_SHIFT) {
                app_unoverlay_selected(a);
            } else {
                app_unsync_selected(a);
            }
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
        if (a->overlay_slider_drag) {
            app_overlay_slider_drag_to(a, mx);
            break;
        }
        if (a->drag == DRAG_PAN) {
            a->pan_x = a->drag_pan_x + (mx - a->drag_mx);
            a->pan_y = a->drag_pan_y + (my - a->drag_my);
            if (fabsf(mx - a->drag_mx) > 3.0f || fabsf(my - a->drag_my) > 3.0f) {
                a->drag_moved = true;
            }
        } else if (a->drag == DRAG_MOVE && a->drag_item) {
            float dx = (mx - a->drag_last_mx) / a->zoom;
            float dy = (my - a->drag_last_my) / a->zoom;
            int overlay_group = a->drag_item->overlay_group;
            for (int i = 0; i < a->item_count; i++) {
                MediaItem *m = a->items[i];
                if (m->selected ||
                    (overlay_group > 0 && m->overlay_group == overlay_group)) {
                    m->x += dx;
                    m->y += dy;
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
            if (!a->drag_moved && !a->scrub_from_bar) {
                if (fabsf(mx - a->drag_mx) <= 2.0f &&
                    fabsf(my - a->drag_my) <= 2.0f) {
                    break;
                }
                app_pause_scrub_group(a, a->drag_item);
                a->scrub_start_time = a->drag_item->tex_ready
                                          ? a->drag_item->shown_time
                                          : a->drag_item->time;
                a->scrub_start_mx = a->drag_mx;
                a->scrub_exact_sent = false;
                a->scrub_last_request_ns = 0;
            }
            double target;
            if (a->scrub_from_bar) {
                SDL_FRect r;
                app_item_screen_rect(a, a->drag_item, &r);
                float frac = r.w > 0.0f ? (mx - r.x) / r.w : 0.0f;
                frac = fafan_clampf(frac, 0.0f, 1.0f);
                target = app_scrub_target(a->drag_item, frac);
            } else {
                target = app_scrub_target_from_drag(a, a->drag_item, mx);
            }
            double previous = a->scrub_target;
            a->scrub_target = target;
            uint64_t now = SDL_GetTicksNS();
            bool moved_frames = fabs(target - previous) > 1e-9;
            bool big_jump = fabs(target - previous) >= 0.2;
            if (moved_frames &&
                (big_jump || now - a->scrub_last_request_ns >= 16 * SDL_NS_PER_MS)) {
                if (a->scrub_from_bar) {
                    app_seek_group_to(a, a->drag_item, target, true);
                } else {
                    app_seek_group_to_frame(a, a->drag_item, target);
                }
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
        if (a->update_popup_open) {
            if (event->button.button == SDL_BUTTON_LEFT) {
                app_update_dialog_click(a, mx, my);
            }
            break;
        }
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
            a->scrub_from_bar = false;
            SDL_FRect board_button;
            app_board_button_rect(a, &board_button);
            if (a->board_menu_open) {
                SDL_FRect menu;
                app_board_menu_rect(a, &menu);
                if (app_point_in_rect(mx, my, &menu)) {
                    app_board_menu_click(a, mx, my);
                    break;
                }
                a->board_menu_open = false;
                if (app_point_in_rect(mx, my, &board_button)) {
                    break;
                }
                break;
            }
            if (a->update_available) {
                SDL_FRect update_button;
                app_update_button_rect(a, &update_button);
                if (app_point_in_rect(mx, my, &update_button)) {
                    a->update_popup_open = true;
                    break;
                }
            }
            if (app_point_in_rect(mx, my, &board_button)) {
                app_refresh_boards(a);
                a->board_menu_open = true;
                a->board_menu_scroll = 0;
                break;
            }
            MediaItem *hit = app_item_at(a, mx, my);
            if (!hit && app_overlay_slider_begin(a, mx, my)) {
                break;
            }
            if (hit) {
                /* Refresh hover immediately: the stored hover is from the
                   previous frame and would hide HUD buttons for a fast
                   move-and-click. */
                a->hover = hit;
                if (hit->is_video) {
                    SDL_FRect audio_badge;
                    if (app_item_audio_badge_rect(a, hit, &audio_badge) &&
                        app_point_in_rect(mx, my, &audio_badge)) {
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
                        if ((play.w > 0.0f && app_point_in_rect(mx, my, &play)) ||
                            (mute.w > 0.0f && app_point_in_rect(mx, my, &mute)) ||
                            (loop.w > 0.0f && app_point_in_rect(mx, my, &loop))) {
                            app_click_hud(a, hit, mx, my);
                            a->anchor = hit;
                            break;
                        }
                    }
                    SDL_FRect bar_hit = {bar.x - 2.0f, bar.y - 4.0f, bar.w + 4.0f,
                                         bar.h + 8.0f};
                    if (bar.w > 0.0f && app_point_in_rect(mx, my, &bar_hit)) {
                        if (!hit->selected) {
                            app_clear_selection(a);
                            hit->selected = true;
                        }
                        a->anchor = hit;
                        app_begin_scrub(a, hit, mx, true);
                        a->scrub_from_bar = true;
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
                        int n = app_collect_group_targets(a, hit, targets, a->item_count);
                        bool any_playing = false;
                        for (int i = 0; i < n; i++) {
                            if (targets[i]->playing) {
                                any_playing = true;
                            }
                        }
                        app_set_targets_playing(a, targets, n, !any_playing);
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
                app_overlay_begin_drag(a, hit);
            } else {
                bool shift = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                if (!shift) {
                    app_clear_selection(a);
                }
                app_begin_marquee(a, mx, my, shift);
            }
        } else if (event->button.button == SDL_BUTTON_RIGHT) {
            if (a->drag == DRAG_MOVE && a->overlay_source) {
                app_overlay_cancel_drag(a);
                break;
            }
            a->scrub_from_bar = false;
            MediaItem *hit = app_item_at(a, mx, my);
            if (hit && hit->is_video) {
                a->hover = hit;
                app_begin_scrub(a, hit, mx, false);
            } else {
                app_begin_pan(a, mx, my);
            }
        } else if (event->button.button == SDL_BUTTON_MIDDLE) {
            a->scrub_from_bar = false;
            app_begin_pan(a, mx, my);
        }
        break;
    }
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (event->button.button == SDL_BUTTON_LEFT && a->overlay_slider_drag) {
            a->overlay_slider_drag = false;
            break;
        }
        a->mouse_x = event->button.x;
        a->mouse_y = event->button.y;
        if (event->button.button == SDL_BUTTON_LEFT ||
            event->button.button == SDL_BUTTON_MIDDLE ||
            event->button.button == SDL_BUTTON_RIGHT) {
            if (event->button.button == SDL_BUTTON_LEFT && a->drag == DRAG_MOVE) {
                app_overlay_update_drag(a);
                if (a->overlay_source && a->overlay_target &&
                    !a->overlay_cancelled) {
                    app_overlay_apply(a, a->overlay_source, a->overlay_target);
                }
                app_overlay_clear_drag(a);
            }
            if (a->drag == DRAG_MARQUEE) {
                app_apply_marquee(a);
            } else if (a->drag == DRAG_SCRUB && a->drag_item && a->drag_item->is_video) {
                if (a->drag_moved || a->scrub_from_bar) {
                    double target;
                    if (a->scrub_from_bar) {
                        SDL_FRect r;
                        app_item_screen_rect(a, a->drag_item, &r);
                        float frac = r.w > 0.0f ? (event->button.x - r.x) / r.w : 0.0f;
                        frac = fafan_clampf(frac, 0.0f, 1.0f);
                        target = app_scrub_target(a->drag_item, frac);
                    } else {
                        target = app_scrub_target_from_drag(a, a->drag_item,
                                                            event->button.x);
                    }
                    a->scrub_target = target;
                    app_seek_group_to(a, a->drag_item, target, false);
                }
            }
            a->drag = DRAG_NONE;
            a->drag_item = NULL;
            a->drag_moved = false;
            a->scrub_from_bar = false;
            a->scrub_exact_sent = true;
        }
        break;
    case SDL_EVENT_MOUSE_WHEEL: {
        if (a->board_rename_active || a->board_delete_active ||
            a->update_popup_open) {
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
            if (app_point_in_rect(mx, my, &menu)) {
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
            if (hit && hit->overlay_group > 0) {
                MediaItem *top = app_overlay_top_member(a, hit->overlay_group);
                if (top) {
                    float old_scale = top->scale;
                    float ns =
                        fafan_clampf(old_scale * expf(dy * 0.12f), 0.15f, 8.0f);
                    if (fabsf(ns - old_scale) > 1e-4f) {
                        SDL_FPoint c = app_screen_to_canvas(a, mx, my);
                        float ratio = ns / old_scale;
                        float nx = c.x - (c.x - top->x) * ratio;
                        float ny = c.y - (c.y - top->y) * ratio;
                        float nw = top->w * ratio;
                        float nh = top->h * ratio;
                        for (int i = 0; i < a->item_count; i++) {
                            MediaItem *m = a->items[i];
                            if (m->overlay_group == hit->overlay_group) {
                                m->x = nx;
                                m->y = ny;
                                m->w = nw;
                                m->h = nh;
                            }
                        }
                        top->scale = ns;
                    }
                }
            } else if (hit) {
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
