#ifndef FAFAN_APP_H
#define FAFAN_APP_H

#include <SDL3/SDL.h>
#include <stdbool.h>
#include <stddef.h>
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

/* Mouse distance that advances one frame when dragging inside a video. */
#define SCRUB_PIXELS_PER_FRAME 24.0f

#define BOARD_PATH_CAP 4096
#define BOARD_NAME_CAP 192

/* Dropdown layout shared by input hit testing and drawing. */
#define BOARD_MENU_PAD 8.0f
#define BOARD_NEW_ROW_H 30.0f
#define BOARD_MENU_ROW_H 24.0f
#define BOARD_ACTION_W 38.0f
#define BOARD_ACTION_H 18.0f
#define BOARD_ACTION_GAP 4.0f

typedef struct BoardEntry {
    char name[BOARD_NAME_CAP];
    char path[BOARD_PATH_CAP];
    Sint64 mtime_ns;
} BoardEntry;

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
    int next_overlay_group;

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
    bool scrub_from_bar;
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
    double scrub_start_time;
    float scrub_start_mx;
    bool scrub_exact_sent;

    /* Drag-to-overlay gesture and opacity sliders. */
    MediaItem *overlay_source;
    MediaItem *overlay_target;
    bool overlay_cancelled;
    bool overlay_slider_drag;
    int overlay_slider_group;
    int overlay_slider_index;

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

    /* Board storage and dropdown state */
    char board_dir[BOARD_PATH_CAP];
    BoardEntry *boards;
    int board_count;
    int board_cap;
    bool board_menu_open;
    int board_menu_scroll;
    bool board_rename_active;
    bool board_delete_active;
    char board_dialog_path[BOARD_PATH_CAP];
    char rename_text[BOARD_NAME_CAP];
    int rename_cursor;

    /* Board file currently open (empty only during a board transition) */
    char board_path[BOARD_PATH_CAP];

    /* Autosave: signature of the last persisted board state. */
    uint64_t autosave_signature;
    uint64_t autosave_due_ns;
    bool autosave_pending;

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

    /* New-version check. The worker writes the result fields under update_mu;
       update_available/update_popup_open are main-thread only. */
    SDL_Thread *update_thread;
    SDL_Mutex *update_mu;
    bool update_started;
    bool update_result_ready;
    bool update_result_available;
    bool update_consumed;
    bool update_available;
    bool update_popup_open;
    char update_version[32];
    char update_url[512];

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

/* Starts a one-shot background check for a newer GitHub release. Safe to call
   once after app_init; failures are silent so offline starts are unaffected. */
void app_check_for_updates(App *a);

/* Board files store media by path (plus layout, sync, mute/loop and time),
   not embedded data. Saves to path; returns false and leaves the board
   untouched on I/O failure. */
bool app_save_board(App *a, const char *path);
bool app_load_board(App *a, const char *path);
void app_board_label(const char *path, char *out, size_t outlen);
bool app_board_path_equal(const char *a, const char *b);

/* Boards live as .fafan files in the app's saves folder. The dropdown lists
   them newest first, and a read refreshes the file's last-saved time. */
void app_refresh_boards(App *a);
bool app_open_latest_board(App *a);
void app_save_board_current(App *a);
void app_save_board_as_new(App *a);
void app_new_board(App *a);

/* Dropdown geometry shared by input hit testing and drawing. */
void app_board_button_rect(const App *a, SDL_FRect *out);
void app_board_menu_rect(const App *a, SDL_FRect *out);
bool app_board_menu_row_rect(const App *a, int index, SDL_FRect *out);
int app_board_menu_visible_rows(const App *a);
void app_board_row_action_rects(const SDL_FRect *row, SDL_FRect *rename_btn,
                                SDL_FRect *delete_btn);

/* Rename / delete confirmation dialogs. */
void app_board_dialog_rect(const App *a, SDL_FRect *out);
void app_board_dialog_input_rect(const App *a, SDL_FRect *out);
void app_board_dialog_ok_rect(const App *a, SDL_FRect *out);
void app_board_dialog_cancel_rect(const App *a, SDL_FRect *out);

#endif
