#ifndef FAFAN_APP_INTERNAL_H
#define FAFAN_APP_INTERNAL_H

/* Declarations shared by the app_*.c translation units. Public app API lives
   in app.h; this header is private to the implementation. */

#include "app.h"
#include "util.h"

#define MAX_FILES_PER_BATCH 1024
#define HUD_MIN_W 120.0f
#define HUD_MIN_H 90.0f
#define ZOOM_MIN 0.05f
#define ZOOM_MAX 12.0f
#define BOARD_MAX_BYTES (16u * 1024u * 1024u)
#define BOARD_RENAME_MAX 32

bool app_point_in_rect(float x, float y, const SDL_FRect *r);
void app_update_window_title(App *a);

/* Loading and item list helpers. */
MediaItem *app_item_at(const App *a, float sx, float sy);
void app_append_item(App *a, MediaItem *m);
void app_flush_dialog_loads(App *a);
void app_flush_drop_batch(App *a);
void app_queue_drop(App *a, const char *path, float x, float y);

/* Audio device helpers. */
void app_bind_pending_audio(App *a);
bool app_open_audio(App *a, bool log_failure);
void app_play_test_tone(App *a);

/* Selection/playback helpers shared with input and the clock update. */
int app_collect_targets(App *a, MediaItem **out, int cap, bool expand_groups);
int app_collect_group_targets(App *a, MediaItem *item, MediaItem **out, int cap);
void app_prune_groups(App *a);
void app_set_targets_playing(App *a, MediaItem **targets, int n, bool playing);
void app_seek_group_to(App *a, MediaItem *item, double target, bool preview);
void app_seek_group_to_frame(App *a, MediaItem *item, double target);
void app_update_clocks(App *a);

/* Board storage. */
bool app_board_dir_init(App *a);
void app_autosave_update(App *a, bool force);
bool app_select_board(App *a, const char *path);
void app_clear_board(App *a);

/* Board dropdown and dialog interaction. */
void app_board_menu_click(App *a, float mx, float my);
void app_board_dialog_click(App *a, float mx, float my);
void app_rename_insert(App *a, const char *text);
void app_rename_key(App *a, SDL_Keycode key, SDL_Keymod mod, bool repeat);
void app_delete_key(App *a, SDL_Keycode key, bool repeat);

#endif
