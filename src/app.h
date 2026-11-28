#ifndef FAFAN_APP_H
#define FAFAN_APP_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stdint.h>

#include "font.h"
#include "media.h"

typedef enum DragMode {
    DRAG_NONE = 0,
    DRAG_PAN,
    DRAG_MOVE,
    DRAG_MARQUEE,
    DRAG_SCRUB,
} DragMode;

/* HUD geometry shared by input hit testing and drawing. */
#define HUD_STRIP_H 39.0f
#define HUD_BAR_H 12.0f
#define HUD_COMPACT_BAR_H 6.0f

typedef struct App {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_AudioDeviceID audio_device;
    bool audio_subsystem;
    bool audio_ok;
    uint64_t audio_retry_ns;
    SDL_AudioStream *test_tone;
    uint64_t test_tone_until_ns;

    Font *font_ui;
    Font *font_big;
    Font *font_small;
    SDL_Cursor *cursor_default;
    SDL_Cursor *cursor_hand;
    SDL_Cursor *cursor_move;
    SDL_Cursor *active_cursor;

    MediaItem **items;
    int item_count;
    int item_cap;

    /* Camera: screen = canvas * zoom + pan, logical pixels */
    float zoom;
    float pan_x;
    float pan_y;
    int win_w;
    int win_h;
    float pixel_density;
    bool fullscreen;

    /* Input state */
    float mouse_x;
    float mouse_y;
    bool mouse_inside;
    DragMode drag;
    MediaItem *drag_item;
    float drag_mx;
    float drag_my;
    float drag_last_mx;
    float drag_last_my;
    float drag_pan_x;
    float drag_pan_y;
    bool drag_moved;
    float marquee_x0;
    float marquee_y0;
    float marquee_x1;
    float marquee_y1;
    bool marquee_add;
    MediaItem *anchor;
    MediaItem *hover;

    /* Scrub scheduling: preview while moving, exact when the drag settles. */
    uint64_t scrub_last_request_ns;
    double scrub_target;
    bool scrub_exact_sent;

    /* Drag & drop overlay + debounce batch */
    bool drop_active;
    float drop_x;
    float drop_y;
    uint64_t drop_last_ns;
    char **drop_paths;
    int drop_count;
    int drop_cap;
    float drop_pos_x;
    float drop_pos_y;
    bool drop_has_pos;
    uint64_t drop_deadline_ns;

    /* File dialog results (callback may fire on another thread) */
    SDL_Mutex *load_mu;
    char **load_paths;
    int load_count;
    int load_cap;
    char *save_path;

    /* Board file currently open (empty when unsaved) */
    char board_path[4096];

    /* UI */
    char toast[512];
    uint64_t toast_until_ns;
    bool show_help;
    int next_group_id;
    bool screenshot_pending;
    char screenshot_path[1024];
    uint64_t now_ns;
    uint64_t last_frame_ns;
    bool quit;
    bool vsync;

    /* --test */
    char test_summary[1024];
    bool test_passed;
} App;

bool app_init(App *a, int width, int height, bool fullscreen);
void app_shutdown(App *a);

void app_handle_event(App *a, const SDL_Event *event);
void app_update(App *a);
void app_render(App *a);
void app_save_screenshot_dialog(App *a);

void app_toast(App *a, const char *fmt, ...);

/* Adds files/directories. sx/sy are logical window coordinates; if has_pos is
   false the items are placed near the middle of the window. */
void app_add_paths(App *a, const char *const *paths, int count,
                   float sx, float sy, bool has_pos);

/* Thread-safe: used from the SDL file dialog callback. */
void app_enqueue_load(App *a, const char *path);

/* Canvas helpers (logical pixels). */
static inline SDL_FPoint app_canvas_to_screen(const App *a, float x, float y)
{
    SDL_FPoint p = {x * a->zoom + a->pan_x, y * a->zoom + a->pan_y};
    return p;
}

static inline SDL_FPoint app_screen_to_canvas(const App *a, float x, float y)
{
    SDL_FPoint p = {(x - a->pan_x) / a->zoom, (y - a->pan_y) / a->zoom};
    return p;
}

void app_item_screen_rect(const App *a, const MediaItem *item, SDL_FRect *out);
int app_selected_count(const App *a);
int app_video_count(const App *a);
int app_group_size(const App *a, int group);
SDL_Color app_group_color(int group);

/* Frame helpers used by the transport and the scrub ruler. Frame indices are
   zero based; frame 0 starts at t=0. Returns 0 frames when unknown. */
int app_frame_count(const MediaItem *item);
int app_frame_index_at(const MediaItem *item, double t);
double app_frame_time(const MediaItem *item, int frame);
double app_scrub_target(const MediaItem *item, float frac);

bool app_item_hud_visible(const App *a, const MediaItem *item);
void app_item_hud_rects(const App *a, const MediaItem *item,
                        SDL_FRect *play, SDL_FRect *mute, SDL_FRect *loop,
                        SDL_FRect *bar);

/* Persistent mute badge at the top-right of a video with audio. Unlike the
   hover HUD it stays put, so the control cannot vanish while the pointer
   travels to it. Returns false when the item is too small or has no audio. */
bool app_item_audio_badge_rect(const App *a, const MediaItem *item, SDL_FRect *out);

/* Actions shared by keyboard/mouse and the self test. */
void app_select_all(App *a);
void app_clear_selection(App *a);
void app_sync_selected(App *a, bool to_zero);
void app_unsync_selected(App *a);
void app_toggle_playback(App *a);
void app_set_playback(App *a, bool playing);
void app_seek_selected(App *a, double seconds);
void app_seek_relative(App *a, double delta);
void app_step_frame(App *a, int direction);
void app_toggle_loop_selected(App *a);
void app_toggle_mute_selected(App *a);
void app_delete_selected(App *a);
void app_fit_view(App *a);
void app_zoom_at(App *a, float new_zoom, float sx, float sy);
void app_toggle_fullscreen(App *a);

bool app_save_screenshot(App *a, const char *path);
void app_save_screenshot_dialog(App *a);
bool app_run_selftest(App *a, const char *screenshot_path);

/* Board files store media by path (plus layout, sync, mute/loop and time), not
   embedded data. Saves to path; returns false and leaves the board untouched
   on I/O failure. */
bool app_save_board(App *a, const char *path);
void app_save_board_current(App *a);
void app_save_board_dialog(App *a);
bool app_load_board(App *a, const char *path);

#endif
