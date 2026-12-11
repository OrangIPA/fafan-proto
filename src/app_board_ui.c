#include "app_internal.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

void app_board_button_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    float x = 336.0f;
    float w = fminf(360.0f, (float)a->win_w - x - 180.0f);
    if (w < 120.0f) {
        w = (float)a->win_w - x - 16.0f;
    }
    if (w < 80.0f) {
        x = fmaxf(16.0f, (float)a->win_w - 96.0f);
        w = 80.0f;
    }
    if (w > (float)a->win_w - x - 16.0f) {
        w = (float)a->win_w - x - 16.0f;
    }
    if (w < 20.0f) {
        w = 20.0f;
    }
    *out = (SDL_FRect){x, 9.0f, w, 26.0f};
}

int app_board_menu_visible_rows(const App *a)
{
    if (!a || a->board_count <= 0) {
        return 0;
    }
    SDL_FRect button;
    app_board_button_rect(a, &button);
    float top = button.y + button.h + 4.0f + BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
                BOARD_MENU_PAD;
    float avail = (float)a->win_h - top - 40.0f;
    int rows = (int)(avail / BOARD_MENU_ROW_H);
    if (rows < 1) {
        rows = 1;
    }
    if (rows > 12) {
        rows = 12;
    }
    if (rows > a->board_count) {
        rows = a->board_count;
    }
    return rows;
}

void app_board_menu_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect button;
    app_board_button_rect(a, &button);
    int rows = app_board_menu_visible_rows(a);
    float w = fmaxf(button.w, 500.0f);
    if (w > (float)a->win_w - 32.0f) {
        w = (float)a->win_w - 32.0f;
    }
    if (w < 80.0f) {
        w = 80.0f;
    }
    float x = button.x;
    if (x + w > (float)a->win_w - 16.0f) {
        x = (float)a->win_w - 16.0f - w;
    }
    if (x < 16.0f) {
        x = 16.0f;
    }
    float h = BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
              (float)rows * BOARD_MENU_ROW_H + BOARD_MENU_PAD;
    *out = (SDL_FRect){x, button.y + button.h + 4.0f, w, h};
}

bool app_board_menu_row_rect(const App *a, int index, SDL_FRect *out)
{
    if (!a || !out || index < 0 || index >= a->board_count) {
        return false;
    }
    int visible = index - a->board_menu_scroll;
    int rows = app_board_menu_visible_rows(a);
    if (visible < 0 || visible >= rows) {
        return false;
    }
    SDL_FRect menu;
    app_board_menu_rect(a, &menu);
    float y = menu.y + BOARD_MENU_PAD + BOARD_NEW_ROW_H + 1.0f +
              (float)visible * BOARD_MENU_ROW_H;
    *out = (SDL_FRect){menu.x + 6.0f, y, menu.w - 12.0f, BOARD_MENU_ROW_H};
    return true;
}

void app_board_row_action_rects(const SDL_FRect *row, SDL_FRect *rename_btn,
                                  SDL_FRect *delete_btn)
{
    if (!row) {
        return;
    }
    float y = row->y + (row->h - BOARD_ACTION_H) * 0.5f;
    float x = row->x + row->w - 6.0f - BOARD_ACTION_W;
    if (delete_btn) {
        *delete_btn = (SDL_FRect){x, y, BOARD_ACTION_W, BOARD_ACTION_H};
    }
    x -= BOARD_ACTION_GAP + BOARD_ACTION_W;
    if (rename_btn) {
        *rename_btn = (SDL_FRect){x, y, BOARD_ACTION_W, BOARD_ACTION_H};
    }
}

void app_board_dialog_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    float w = fminf(620.0f, (float)a->win_w - 40.0f);
    if (w < 300.0f) {
        w = (float)a->win_w - 20.0f;
    }
    if (w < 180.0f) {
        w = 180.0f;
    }
    float h = fminf(190.0f, (float)a->win_h - 40.0f);
    if (h < 140.0f) {
        h = 140.0f;
    }
    *out = (SDL_FRect){(float)a->win_w * 0.5f - w * 0.5f,
                       (float)a->win_h * 0.5f - h * 0.5f, w, h};
}

void app_board_dialog_input_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect dialog;
    app_board_dialog_rect(a, &dialog);
    *out = (SDL_FRect){dialog.x + 20.0f, dialog.y + 70.0f, dialog.w - 40.0f, 34.0f};
}

void app_board_dialog_ok_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect dialog;
    app_board_dialog_rect(a, &dialog);
    float w = 110.0f;
    float h = 32.0f;
    *out = (SDL_FRect){dialog.x + dialog.w - 20.0f - w,
                       dialog.y + dialog.h - 20.0f - h, w, h};
}

void app_board_dialog_cancel_rect(const App *a, SDL_FRect *out)
{
    if (!out) {
        return;
    }
    SDL_FRect ok;
    app_board_dialog_ok_rect(a, &ok);
    float w = 110.0f;
    *out = (SDL_FRect){ok.x - 8.0f - w, ok.y, w, ok.h};
}

void app_board_menu_click(App *a, float mx, float my)
{
    SDL_FRect menu;
    app_board_menu_rect(a, &menu);
    SDL_FRect new_row = {menu.x + 6.0f, menu.y + BOARD_MENU_PAD, menu.w - 12.0f,
                         BOARD_NEW_ROW_H};
    if (app_point_in_rect(mx, my, &new_row)) {
        a->board_menu_open = false;
        app_new_board(a);
        return;
    }
    for (int i = 0; i < a->board_count; i++) {
        SDL_FRect row;
        if (!app_board_menu_row_rect(a, i, &row)) {
            continue;
        }
        SDL_FRect rename_btn, delete_btn;
        app_board_row_action_rects(&row, &rename_btn, &delete_btn);
        char path[BOARD_PATH_CAP];
        if (app_point_in_rect(mx, my, &delete_btn)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            a->board_rename_active = false;
            a->board_delete_active = true;
            fafan_strlcpy(a->board_dialog_path, path, sizeof(a->board_dialog_path));
            return;
        }
        if (app_point_in_rect(mx, my, &rename_btn)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            a->board_delete_active = false;
            a->board_rename_active = true;
            fafan_strlcpy(a->board_dialog_path, path, sizeof(a->board_dialog_path));
            app_board_label(path, a->rename_text, sizeof(a->rename_text));
            size_t len = strlen(a->rename_text);
            if (len > BOARD_RENAME_MAX) {
                a->rename_text[BOARD_RENAME_MAX] = '\0';
                len = BOARD_RENAME_MAX;
            }
            for (size_t k = 0; k < len; k++) {
                unsigned char c = (unsigned char)a->rename_text[k];
                if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
                    a->rename_text[k] = '-';
                }
            }
            a->rename_cursor = (int)len;
            SDL_StartTextInput(a->window);
            return;
        }
        if (app_point_in_rect(mx, my, &row)) {
            fafan_strlcpy(path, a->boards[i].path, sizeof(path));
            a->board_menu_open = false;
            app_select_board(a, path);
            return;
        }
    }
}

static void app_rename_cancel(App *a)
{
    a->board_rename_active = false;
    a->board_dialog_path[0] = '\0';
    a->rename_text[0] = '\0';
    a->rename_cursor = 0;
    if (a->window) {
        SDL_StopTextInput(a->window);
    }
}

static void app_delete_cancel(App *a)
{
    a->board_delete_active = false;
    a->board_dialog_path[0] = '\0';
}

static void app_rename_commit(App *a)
{
    if (!a->board_rename_active) {
        return;
    }
    char name[BOARD_NAME_CAP];
    fafan_strlcpy(name, a->rename_text, sizeof(name));

    char *start = name;
    while (*start == ' ') {
        start++;
    }
    size_t len = strlen(start);
    while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '.')) {
        start[--len] = '\0';
    }
    if (len > 6 && SDL_strcasecmp(start + len - 6, ".fafan") == 0) {
        len -= 6;
        while (len > 0 && (start[len - 1] == ' ' || start[len - 1] == '.')) {
            start[--len] = '\0';
        }
    }
    if (len == 0) {
        app_toast(a, "Board name cannot be empty");
        return;
    }

    char clean[BOARD_NAME_CAP];
    size_t out = 0;
    for (size_t i = 0; i < len && out + 1 < sizeof(clean); i++) {
        unsigned char c = (unsigned char)start[i];
        if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
            clean[out++] = '-';
        } else {
            clean[out++] = (char)c;
        }
    }
    clean[out] = '\0';
    while (out > 0 && (clean[out - 1] == ' ' || clean[out - 1] == '.')) {
        clean[--out] = '\0';
    }
    if (out == 0 || strcmp(clean, ".") == 0 || strcmp(clean, "..") == 0) {
        app_toast(a, "Board name cannot be empty");
        return;
    }

    char filename[BOARD_NAME_CAP + 16];
    SDL_snprintf(filename, sizeof(filename), "%s.fafan", clean);
    char new_path[BOARD_PATH_CAP];
    fafan_path_join(a->board_dir, filename, new_path, sizeof(new_path));
    if (app_board_path_equal(new_path, a->board_dialog_path)) {
        app_rename_cancel(a);
        return;
    }

    SDL_PathInfo info;
    if (SDL_GetPathInfo(new_path, &info)) {
        app_toast(a, "A board with that name already exists");
        return;
    }
    if (!SDL_RenamePath(a->board_dialog_path, new_path)) {
        app_toast(a, "Could not rename board: %s", SDL_GetError());
        return;
    }
    if (a->board_path[0] && app_board_path_equal(a->board_path, a->board_dialog_path)) {
        fafan_strlcpy(a->board_path, new_path, sizeof(a->board_path));
        app_update_window_title(a);
    }
    app_rename_cancel(a);
    app_refresh_boards(a);
    app_toast(a, "Renamed board to %s", clean);
}

void app_rename_insert(App *a, const char *text)
{
    if (!a->board_rename_active || !text) {
        return;
    }
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor < 0) {
        a->rename_cursor = 0;
    }
    if (a->rename_cursor > len) {
        a->rename_cursor = len;
    }
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        unsigned char c = *p;
        if (c < 32 || c > 126 || strchr("/\\:*?\"<>|", (char)c)) {
            continue;
        }
        if (len >= BOARD_RENAME_MAX) {
            break;
        }
        memmove(a->rename_text + a->rename_cursor + 1,
                a->rename_text + a->rename_cursor,
                (size_t)(len - a->rename_cursor + 1));
        a->rename_text[a->rename_cursor++] = (char)c;
        len++;
    }
}

static void app_rename_backspace(App *a)
{
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor <= 0 || a->rename_cursor > len) {
        return;
    }
    memmove(a->rename_text + a->rename_cursor - 1,
            a->rename_text + a->rename_cursor,
            (size_t)(len - a->rename_cursor + 1));
    a->rename_cursor--;
}

static void app_rename_delete(App *a)
{
    int len = (int)strlen(a->rename_text);
    if (a->rename_cursor < 0 || a->rename_cursor >= len) {
        return;
    }
    memmove(a->rename_text + a->rename_cursor,
            a->rename_text + a->rename_cursor + 1,
            (size_t)(len - a->rename_cursor));
}

static void app_delete_board(App *a)
{
    if (!a->board_delete_active || !a->board_dialog_path[0]) {
        return;
    }
    char path[BOARD_PATH_CAP];
    char label[BOARD_NAME_CAP];
    fafan_strlcpy(path, a->board_dialog_path, sizeof(path));
    app_board_label(path, label, sizeof(label));
    bool current = a->board_path[0] && app_board_path_equal(a->board_path, path);
    app_delete_cancel(a);
    if (!SDL_RemovePath(path)) {
        SDL_PathInfo info;
        if (SDL_GetPathInfo(path, &info)) {
            app_toast(a, "Could not delete board: %s", SDL_GetError());
            app_refresh_boards(a);
            return;
        }
    }
    if (current) {
        app_clear_board(a);
    }
    app_refresh_boards(a);
    if (!a->board_path[0]) {
        if (!app_open_latest_board(a)) {
            app_new_board(a);
        }
    }
    app_toast(a, "Deleted board: %s", label);
}

void app_board_dialog_click(App *a, float mx, float my)
{
    SDL_FRect ok, cancel;
    app_board_dialog_ok_rect(a, &ok);
    app_board_dialog_cancel_rect(a, &cancel);
    if (app_point_in_rect(mx, my, &cancel)) {
        if (a->board_rename_active) {
            app_rename_cancel(a);
        } else {
            app_delete_cancel(a);
        }
        return;
    }
    if (app_point_in_rect(mx, my, &ok)) {
        if (a->board_rename_active) {
            app_rename_commit(a);
        } else {
            app_delete_board(a);
        }
        return;
    }
    if (a->board_rename_active) {
        SDL_FRect input;
        app_board_dialog_input_rect(a, &input);
        if (app_point_in_rect(mx, my, &input)) {
            int len = (int)strlen(a->rename_text);
            int cursor = (int)((mx - (input.x + 8.0f)) / (float)a->font_ui->cell_w);
            a->rename_cursor = fafan_clampi(cursor, 0, len);
        }
    }
}

void app_rename_key(App *a, SDL_Keycode key, SDL_Keymod mod, bool repeat)
{
    (void)mod;
    switch (key) {
    case SDLK_RETURN:
    case SDLK_KP_ENTER:
        if (!repeat) {
            app_rename_commit(a);
        }
        break;
    case SDLK_ESCAPE:
        if (!repeat) {
            app_rename_cancel(a);
        }
        break;
    case SDLK_BACKSPACE:
        app_rename_backspace(a);
        break;
    case SDLK_DELETE:
        app_rename_delete(a);
        break;
    case SDLK_LEFT:
        if (a->rename_cursor > 0) {
            a->rename_cursor--;
        }
        break;
    case SDLK_RIGHT:
        if (a->rename_cursor < (int)strlen(a->rename_text)) {
            a->rename_cursor++;
        }
        break;
    case SDLK_HOME:
        a->rename_cursor = 0;
        break;
    case SDLK_END:
        a->rename_cursor = (int)strlen(a->rename_text);
        break;
    default:
        break;
    }
}

void app_delete_key(App *a, SDL_Keycode key, bool repeat)
{
    if ((key == SDLK_RETURN || key == SDLK_KP_ENTER) && !repeat) {
        app_delete_board(a);
    } else if (key == SDLK_ESCAPE && !repeat) {
        app_delete_cancel(a);
    }
}
