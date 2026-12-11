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

/* Overlay groups (videos stacked with softmaxed opacity). */
int app_overlay_members(const App *a, int group, MediaItem **out, int max);
MediaItem *app_overlay_top_member(const App *a, int group);
bool app_overlay_is_top_member(const App *a, const MediaItem *item);
int app_overlay_opacities(const App *a, int group, float *out, int max);
void app_overlay_sync_rect(App *a, int group);
void app_overlay_normalize(App *a);
bool app_overlay_apply(App *a, MediaItem *source, MediaItem *target);
void app_overlay_begin_drag(App *a, MediaItem *source);
void app_overlay_update_drag(App *a);
void app_overlay_cancel_drag(App *a);
void app_overlay_clear_drag(App *a);
void app_unoverlay_selected(App *a);
bool app_overlay_panel_rect(const App *a, int group, SDL_FRect *out);
bool app_overlay_close_rect(const App *a, int group, SDL_FRect *out);
bool app_overlay_slider_rect(const App *a, int group, int index,
                             SDL_FRect *row, SDL_FRect *track);
bool app_overlay_mute_rect(const App *a, int group, int index, SDL_FRect *out);
bool app_overlay_collapsed_rect(const App *a, int group, SDL_FRect *out);
bool app_overlay_collapse_rect(const App *a, int group, SDL_FRect *out);
void app_overlay_toggle_collapsed(App *a, int group);
bool app_overlay_slider_begin(App *a, float x, float y);
void app_overlay_slider_drag_to(App *a, float x);
void app_update_clocks(App *a);

/* Board storage. */
bool app_board_dir_init(App *a);
void app_autosave_update(App *a, bool force);
bool app_select_board(App *a, const char *path);
void app_clear_board(App *a);

/* New-version check and its popup / floating button. */
void app_update_poll(App *a);
void app_update_shutdown(App *a);
void app_update_button_rect(const App *a, SDL_FRect *out);
void app_update_button_label(const App *a, char *buf, size_t buflen);
void app_update_dialog_rect(const App *a, SDL_FRect *out);
void app_update_download_rect(const App *a, SDL_FRect *out);
void app_update_later_rect(const App *a, SDL_FRect *out);
void app_update_dialog_click(App *a, float mx, float my);
bool app_update_popup_key(App *a, SDL_Keycode key, bool repeat);
void app_update_open_release_page(App *a);
bool fafan_version_is_newer(const char *candidate, const char *current);

/* Board dropdown and dialog interaction. */
void app_board_menu_click(App *a, float mx, float my);
void app_board_dialog_click(App *a, float mx, float my);
void app_rename_insert(App *a, const char *text);
void app_rename_key(App *a, SDL_Keycode key, SDL_Keymod mod, bool repeat);
void app_delete_key(App *a, SDL_Keycode key, bool repeat);

#endif
