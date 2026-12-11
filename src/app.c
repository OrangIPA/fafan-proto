#include "app_internal.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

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

bool app_point_in_rect(float x, float y, const SDL_FRect *r)
{
    return x >= r->x && y >= r->y && x <= r->x + r->w && y <= r->y + r->h;
}

void app_update_window_title(App *a)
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

void app_toast(App *a, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(a->toast, sizeof(a->toast), fmt, ap);
    va_end(ap);
    fafan_ascii_sanitize(a->toast);
    a->toast_until_ns = a->now_ns + fafan_seconds_to_ns(3.6);
}

void app_bind_pending_audio(App *a)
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
bool app_open_audio(App *a, bool log_failure)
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
void app_play_test_tone(App *a)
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

bool app_init(App *a, int width, int height, bool fullscreen)
{
    SDL_zero(*a);
    a->zoom = 1.0f;
    a->next_group_id = 1;
    a->next_overlay_group = 1;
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
    app_update_shutdown(a);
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

void app_update(App *a)
{
    a->now_ns = SDL_GetTicksNS();
    app_update_poll(a);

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

    /* While the pointer rests during a scrub, stop showing the preview and
       land on the exact frame under the cursor. Motion starts a new preview
       round, so dragging stays cheap while holding still becomes exact. */
    if (a->drag == DRAG_SCRUB && a->drag_item && a->drag_item->is_video &&
        !a->scrub_exact_sent &&
        a->now_ns - a->scrub_last_request_ns > fafan_seconds_to_ns(0.12)) {
        app_seek_group_to(a, a->drag_item, a->scrub_target, false);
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
    app_overlay_update_drag(a);

    bool over_dialog = false;
    if (a->board_rename_active || a->board_delete_active) {
        SDL_FRect ok, cancel;
        app_board_dialog_ok_rect(a, &ok);
        app_board_dialog_cancel_rect(a, &cancel);
        over_dialog = a->mouse_inside &&
                      (app_point_in_rect(a->mouse_x, a->mouse_y, &ok) ||
                       app_point_in_rect(a->mouse_x, a->mouse_y, &cancel));
    }

    bool over_update = false;
    if (a->update_popup_open) {
        SDL_FRect download, later;
        app_update_download_rect(a, &download);
        app_update_later_rect(a, &later);
        over_update = a->mouse_inside &&
                      (app_point_in_rect(a->mouse_x, a->mouse_y, &download) ||
                       app_point_in_rect(a->mouse_x, a->mouse_y, &later));
    } else if (a->update_available) {
        SDL_FRect update_button;
        app_update_button_rect(a, &update_button);
        over_update = a->mouse_inside &&
                      app_point_in_rect(a->mouse_x, a->mouse_y, &update_button);
    }

    SDL_FRect board_button;
    app_board_button_rect(a, &board_button);
    bool over_board = a->mouse_inside && app_point_in_rect(a->mouse_x, a->mouse_y, &board_button);
    if (!over_board && !over_dialog && a->board_menu_open) {
        SDL_FRect menu;
        app_board_menu_rect(a, &menu);
        over_board = a->mouse_inside && app_point_in_rect(a->mouse_x, a->mouse_y, &menu);
    }

    SDL_Cursor *want = a->cursor_default;
    if (over_update || over_dialog || over_board) {
        want = a->cursor_hand;
    } else if (a->drag == DRAG_PAN || a->drag == DRAG_MOVE) {
        want = a->cursor_move;
    } else if (a->drag == DRAG_SCRUB) {
        want = a->cursor_hand;
    } else if (a->hover && a->hover->is_video) {
        SDL_FRect play, mute, loop, bar;
        app_item_hud_rects(a, a->hover, &play, &mute, &loop, &bar);
        SDL_FRect bar_hit = {bar.x - 2.0f, bar.y - 4.0f, bar.w + 4.0f, bar.h + 8.0f};
        if ((play.w > 0.0f && app_point_in_rect(a->mouse_x, a->mouse_y, &play)) ||
            (mute.w > 0.0f && app_point_in_rect(a->mouse_x, a->mouse_y, &mute)) ||
            (loop.w > 0.0f && app_point_in_rect(a->mouse_x, a->mouse_y, &loop)) ||
            (bar.w > 0.0f && app_point_in_rect(a->mouse_x, a->mouse_y, &bar_hit))) {
            want = a->cursor_hand;
        } else {
            want = a->cursor_move;
        }
    } else if (a->hover) {
        want = a->cursor_move;
    }
    if (want && want != a->active_cursor) {
        SDL_SetCursor(want);
        a->active_cursor = want;
    }

    app_autosave_update(a, false);
}
