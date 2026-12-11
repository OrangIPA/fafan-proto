#include "app.h"
#include "app_internal.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const SDL_Color COL_BG = {17, 17, 21, 255};
static const SDL_Color COL_TEXT = {235, 235, 242, 255};
static const SDL_Color COL_MUTED = {148, 148, 164, 255};
static const SDL_Color COL_DIM = {96, 96, 112, 255};
static const SDL_Color COL_ACCENT = {110, 168, 254, 255};
static const SDL_Color COL_TEAL = {94, 214, 194, 255};
static const SDL_Color COL_PANEL = {26, 26, 32, 242};
static const SDL_Color COL_PANEL_BORDER = {56, 56, 68, 255};
static const SDL_Color COL_CHIP = {255, 255, 255, 18};
static const SDL_Color COL_TRACK = {255, 255, 255, 38};
static const SDL_Color COL_ERROR = {255, 96, 96, 255};

static void fill_rect(SDL_Renderer *ren, SDL_FRect r, SDL_Color c)
{
    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    SDL_RenderFillRect(ren, &r);
}

static void stroke_rect(SDL_Renderer *ren, SDL_FRect r, SDL_Color c, float t)
{
    fill_rect(ren, (SDL_FRect){r.x, r.y, r.w, t}, c);
    fill_rect(ren, (SDL_FRect){r.x, r.y + r.h - t, r.w, t}, c);
    fill_rect(ren, (SDL_FRect){r.x, r.y + t, t, r.h - t * 2.0f}, c);
    fill_rect(ren, (SDL_FRect){r.x + r.w - t, r.y + t, t, r.h - t * 2.0f}, c);
}

static SDL_Color with_alpha(SDL_Color c, int alpha)
{
    c.a = (Uint8)fafan_clampi(alpha, 0, 255);
    return c;
}

static void draw_text(SDL_Renderer *ren, const Font *font, const char *text, float x,
                      float y, SDL_Color color)
{
    font_draw(ren, font, text, x, y, color);
}

static void draw_text_centered(SDL_Renderer *ren, const Font *font, const char *text,
                               float cx, float y, SDL_Color color)
{
    float w = (float)font_width(font, text);
    font_draw(ren, font, text, cx - w * 0.5f, y, color);
}

static void draw_text_right(SDL_Renderer *ren, const Font *font, const char *text,
                            float right, float y, SDL_Color color)
{
    float w = (float)font_width(font, text);
    font_draw(ren, font, text, right - w, y, color);
}

static void truncate_text(const Font *font, const char *src, float max_w,
                          char *dst, size_t dstlen)
{
    if (!dst || dstlen == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    int max_chars = (int)(max_w / (float)font->cell_w);
    int len = (int)strlen(src);
    if (max_chars <= 0) {
        dst[0] = '\0';
        return;
    }
    if (len <= max_chars) {
        fafan_strlcpy(dst, src, dstlen);
        return;
    }
    if (max_chars <= 3) {
        fafan_strlcpy(dst, "...", dstlen);
        return;
    }
    int keep = max_chars - 3;
    if (keep > (int)dstlen - 4) {
        keep = (int)dstlen - 4;
    }
    memcpy(dst, src, (size_t)keep);
    dst[keep] = '\0';
    fafan_strlcpy(dst + keep, "...", dstlen - (size_t)keep);
}

static void draw_triangle(SDL_Renderer *ren, float x, float y, float w, float h,
                          SDL_Color color)
{
    SDL_Vertex v[3];
    SDL_FColor fc = {(float)color.r / 255.0f, (float)color.g / 255.0f,
                     (float)color.b / 255.0f, (float)color.a / 255.0f};
    v[0].position = (SDL_FPoint){x, y};
    v[0].color = fc;
    v[0].tex_coord = (SDL_FPoint){0, 0};
    v[1].position = (SDL_FPoint){x, y + h};
    v[1].color = fc;
    v[1].tex_coord = (SDL_FPoint){0, 0};
    v[2].position = (SDL_FPoint){x + w, y + h * 0.5f};
    v[2].color = fc;
    v[2].tex_coord = (SDL_FPoint){0, 0};
    SDL_RenderGeometry(ren, NULL, v, 3, NULL, 0);
}

static void draw_dashed_rect(SDL_Renderer *ren, SDL_FRect r, SDL_Color color,
                             float dash, float gap, float thickness)
{
    SDL_SetRenderDrawColor(ren, color.r, color.g, color.b, color.a);
    for (float x = r.x; x < r.x + r.w; x += dash + gap) {
        float w = fminf(dash, r.x + r.w - x);
        if (w > 0) {
            SDL_RenderFillRect(ren, &(SDL_FRect){x, r.y, w, thickness});
            SDL_RenderFillRect(ren, &(SDL_FRect){x, r.y + r.h - thickness, w, thickness});
        }
    }
    for (float y = r.y; y < r.y + r.h; y += dash + gap) {
        float h = fminf(dash, r.y + r.h - y);
        if (h > 0) {
            SDL_RenderFillRect(ren, &(SDL_FRect){r.x, y, thickness, h});
            SDL_RenderFillRect(ren, &(SDL_FRect){r.x + r.w - thickness, y, thickness, h});
        }
    }
}

static void draw_panel(SDL_Renderer *ren, SDL_FRect r, SDL_Color bg, SDL_Color border)
{
    fill_rect(ren, r, bg);
    stroke_rect(ren, r, border, 1.0f);
}

static void draw_grid(App *a)
{
    float spacing = 64.0f;
    while (spacing * a->zoom < 26.0f && spacing < 65536.0f) {
        spacing *= 4.0f;
    }
    float step = spacing * a->zoom;
    if (step < 10.0f) {
        return;
    }
    float ox = fmodf(a->pan_x, step);
    if (ox < 0.0f) {
        ox += step;
    }
    float oy = fmodf(a->pan_y, step);
    if (oy < 0.0f) {
        oy += step;
    }
    SDL_SetRenderDrawColor(a->renderer, 58, 58, 72, 150);
    for (float x = ox; x < (float)a->win_w; x += step) {
        for (float y = oy; y < (float)a->win_h; y += step) {
            SDL_RenderFillRect(a->renderer, &(SDL_FRect){x, y, 2.0f, 2.0f});
        }
    }
}

static void render_sync_badge(App *a, MediaItem *m, SDL_FRect r)
{
    int group = m->sync_group;
    if (group <= 0 || app_group_size(a, group) < 2 || r.w < 90.0f) {
        return;
    }
    SDL_Color gc = app_group_color(group);
    const char *label = "SYNC";
    float tw = (float)font_width(a->font_ui, label);
    float by = r.y - 28.0f;
    if (by < 50.0f) {
        by = r.y + 8.0f;
    }
    SDL_FRect badge = {r.x - 1.0f, by, tw + 14.0f, 24.0f};
    fill_rect(a->renderer, badge, gc);
    draw_text(a->renderer, a->font_ui, label, badge.x + 7.0f, badge.y + 4.0f,
              (SDL_Color){20, 20, 24, 255});
}

static void draw_chip(App *a, SDL_FRect r, const char *label, bool active,
                      SDL_Color active_color)
{
    SDL_Color bg = active ? with_alpha(active_color, 46) : COL_CHIP;
    SDL_Color border = active ? active_color : with_alpha(COL_TEXT, 40);
    fill_rect(a->renderer, r, bg);
    stroke_rect(a->renderer, r, border, 1.0f);
    float tw = (float)font_width(a->font_ui, label);
    draw_text(a->renderer, a->font_ui, label, r.x + (r.w - tw) * 0.5f, r.y + 3.0f,
              active ? active_color : COL_MUTED);
}

/* Persistent mute badge: a small speaker icon with a red slash when audio is
   muted (or no output device is available). It floats over the picture, so it
   gets a solid backing for contrast. */
static void draw_mute_badge(App *a, SDL_FRect r, bool active)
{
    fill_rect(a->renderer, r, (SDL_Color){12, 12, 16, 215});
    stroke_rect(a->renderer, r, active ? COL_ACCENT : with_alpha(COL_TEXT, 55), 1.0f);

    SDL_Color c = active ? COL_TEXT : COL_MUTED;
    fill_rect(a->renderer, (SDL_FRect){r.x + 5.0f, r.y + 8.0f, 3.0f, 6.0f}, c);
    draw_triangle(a->renderer, r.x + 8.0f, r.y + 5.0f, 6.0f, 12.0f, c);

    SDL_SetRenderDrawColor(a->renderer, c.r, c.g, c.b, c.a);
    if (active) {
        SDL_RenderLine(a->renderer, r.x + 16.0f, r.y + 8.0f, r.x + 16.0f, r.y + 14.0f);
        SDL_RenderLine(a->renderer, r.x + 19.0f, r.y + 6.0f, r.x + 19.0f, r.y + 16.0f);
    } else {
        SDL_SetRenderDrawColor(a->renderer, COL_ERROR.r, COL_ERROR.g, COL_ERROR.b,
                               COL_ERROR.a);
        SDL_RenderLine(a->renderer, r.x + 15.0f, r.y + 6.0f, r.x + 20.0f, r.y + 16.0f);
    }
}

/* The time currently on screen, which can lag the transport target while a
   seek is in flight. The frame counter should describe the pixels. */
static double item_display_time(const MediaItem *m)
{
    if (m->tex_ready && m->shown_time >= 0.0) {
        return m->shown_time;
    }
    return m->time;
}

static void format_frame_count(char *buf, size_t buflen, const MediaItem *m, double t)
{
    if (!buf || buflen == 0) {
        return;
    }
    buf[0] = '\0';
    int total = app_frame_count(m);
    if (total <= 0) {
        return;
    }
    int frame = app_frame_index_at(m, t) + 1;
    int digits = total >= 10000 ? 5 : total >= 1000 ? 4 : total >= 100 ? 3 : 2;
    SDL_snprintf(buf, buflen, "F %0*d/%0*d", digits, frame, digits, total);
}

/* Draws per-frame boundaries and highlights the current frame. Use every
   boundary while it is legible; subsample only when the clip is too long for
   the bar. Second boundaries stay brighter so long clips keep a scale. */
static void render_frame_ruler(App *a, const MediaItem *m, SDL_FRect bar, bool tall)
{
    int total = app_frame_count(m);
    if (total <= 0 || bar.w < 18.0f) {
        return;
    }
    float cell = bar.w / (float)total;
    int current = app_frame_index_at(m, item_display_time(m));

    if (cell >= 1.5f) {
        fill_rect(a->renderer,
                  (SDL_FRect){bar.x + cell * (float)current, bar.y, fmaxf(cell, 1.0f),
                              bar.h},
                  with_alpha(COL_TEXT, tall ? 34 : 22));
    }

    int min_gap = tall ? 2 : 3;
    int stride = 1;
    if (cell < (float)min_gap) {
        stride = (int)ceilf((float)min_gap / cell);
    }
    if (stride < 1) {
        stride = 1;
    }
    int major = (int)lround(m->fps > 0.01 ? m->fps : 1.0);
    if (major < 1) {
        major = 1;
    }
    for (int i = stride; i < total; i += stride) {
        float x = bar.x + cell * (float)i;
        bool second = (i % major) == 0;
        SDL_Color tick = second ? with_alpha(COL_TEXT, tall ? 80 : 55)
                                : (SDL_Color){0, 0, 0, (Uint8)(tall ? 105 : 80)};
        float tick_h = (tall && !second) ? bar.h * 0.55f : bar.h;
        fill_rect(a->renderer, (SDL_FRect){floorf(x), bar.y, 1.0f, tick_h}, tick);
    }

    if (cell >= 1.5f) {
        stroke_rect(a->renderer,
                    (SDL_FRect){bar.x + cell * (float)current, bar.y, fmaxf(cell, 1.5f),
                                bar.h},
                    with_alpha(COL_TEXT, tall ? 185 : 110), 1.0f);
    }
}

static void render_scrub_bar(App *a, MediaItem *m, SDL_FRect bar, bool tall)
{
    if (!(m->duration > 0.0) || bar.w <= 0.0f) {
        return;
    }
    float progress = (float)(m->time / m->duration);
    progress = fafan_clampf(progress, 0.0f, 1.0f);
    fill_rect(a->renderer, bar, tall ? COL_TRACK : with_alpha(COL_TRACK, 30));
    if (progress > 0.0f) {
        fill_rect(a->renderer, (SDL_FRect){bar.x, bar.y, bar.w * progress, bar.h},
                  tall ? COL_TEAL : with_alpha(COL_TEAL, 210));
    }
    render_frame_ruler(a, m, bar, tall);
    stroke_rect(a->renderer, bar, with_alpha(COL_TEXT, tall ? 42 : 24), 1.0f);
}

static void render_video_hud(App *a, MediaItem *m, SDL_FRect r, bool hud_visible)
{
    if (!hud_visible) {
        SDL_FRect compact;
        app_item_hud_rects(a, m, NULL, NULL, NULL, &compact);
        render_scrub_bar(a, m, compact, false);
        return;
    }

    SDL_FRect strip = {r.x, r.y + r.h - HUD_STRIP_H, r.w, HUD_STRIP_H};
    fill_rect(a->renderer, strip, (SDL_Color){12, 12, 16, 205});

    SDL_FRect play, mute, loop, bar;
    app_item_hud_rects(a, m, &play, &mute, &loop, &bar);
    fill_rect(a->renderer, play, COL_CHIP);
    stroke_rect(a->renderer, play, with_alpha(COL_TEXT, 55), 1.0f);
    if (m->playing) {
        fill_rect(a->renderer, (SDL_FRect){play.x + 8.0f, play.y + 6.0f, 3.0f, 12.0f},
                  COL_TEXT);
        fill_rect(a->renderer, (SDL_FRect){play.x + 14.0f, play.y + 6.0f, 3.0f, 12.0f},
                  COL_TEXT);
    } else {
        draw_triangle(a->renderer, play.x + 8.0f, play.y + 6.0f, 10.0f, 12.0f, COL_TEXT);
    }

    if (r.w >= 230.0f) {
        char cur[32];
        char dur[32];
        char frames[32];
        char timebuf[96];
        double shown = item_display_time(m);
        fafan_format_time(shown, cur, sizeof(cur));
        dur[0] = '\0';
        frames[0] = '\0';
        if (m->duration > 0.0) {
            fafan_format_time(m->duration, dur, sizeof(dur));
        }
        format_frame_count(frames, sizeof(frames), m, shown);

        if (frames[0]) {
            if (r.w >= 560.0f && dur[0]) {
                SDL_snprintf(timebuf, sizeof(timebuf), "%s / %s   %s", cur, dur, frames);
            } else if (r.w >= 430.0f) {
                SDL_snprintf(timebuf, sizeof(timebuf), "%s   %s", cur, frames);
            } else if (r.w >= 280.0f) {
                SDL_snprintf(timebuf, sizeof(timebuf), "%s", frames);
            } else {
                int total = app_frame_count(m);
                int frame = app_frame_index_at(m, shown) + 1;
                SDL_snprintf(timebuf, sizeof(timebuf), "%d/%d", frame, total);
            }
        } else if (m->duration > 0.0 && dur[0]) {
            if (r.w > 420.0f) {
                SDL_snprintf(timebuf, sizeof(timebuf), "%s / %s", cur, dur);
            } else {
                SDL_snprintf(timebuf, sizeof(timebuf), "%s", cur);
            }
        } else {
            SDL_snprintf(timebuf, sizeof(timebuf), "%s", cur);
        }
        draw_text(a->renderer, a->font_ui, timebuf, play.x + play.w + 9.0f,
                  strip.y + 9.0f, COL_TEXT);
    }

    if (loop.w > 0.0f) {
        draw_chip(a, loop, "L", m->loop, COL_TEAL);
    }
    if (mute.w > 0.0f) {
        draw_chip(a, mute, "M", !m->muted && m->audio_ready, COL_ACCENT);
    }

    if (m->decode_failed) {
        const char *msg = "decode error";
        draw_text(a->renderer, a->font_ui, msg, r.x + 10.0f, r.y + 10.0f, COL_ERROR);
    }

    if (m->duration > 0.0) {
        render_scrub_bar(a, m, bar, true);
    }
}

/* Video titles sit just below the picture, not over it. They are drawn in a
   layer below all media items, so another item may cover a title but a title
   can never cover footage. */
static void render_video_title(App *a, const MediaItem *m, SDL_FRect r)
{
    if (!m->is_video || !m->name[0] || a->zoom <= 0.06f) {
        return;
    }
    const float pad = 6.0f;
    if (r.w < 80.0f) {
        return;
    }
    char label[256];
    truncate_text(a->font_ui, m->name, r.w - pad * 2.0f, label, sizeof(label));
    if (!label[0]) {
        return;
    }
    float tw = (float)font_width(a->font_ui, label);
    SDL_FRect bg = {r.x, r.y + r.h + 9.0f, fminf(tw + pad * 2.0f, r.w), 22.0f};
    if (bg.y > (float)a->win_h || bg.x > (float)a->win_w ||
        bg.x + bg.w < 0.0f) {
        return;
    }
    fill_rect(a->renderer, bg, (SDL_Color){12, 12, 16, 200});
    draw_text(a->renderer, a->font_ui, label, bg.x + pad, bg.y + 3.0f, COL_MUTED);
}

static void render_item(App *a, MediaItem *m)
{
    SDL_FRect r;
    app_item_screen_rect(a, m, &r);
    if (r.x > (float)a->win_w || r.y > (float)a->win_h || r.x + r.w < 0.0f ||
        r.y + r.h < 0.0f) {
        return;
    }

    bool hovered = (m == a->hover);
    bool selected = m->selected;

    if (r.w > 40.0f && r.h > 40.0f) {
        fill_rect(a->renderer, (SDL_FRect){r.x + 7.0f, r.y + 7.0f, r.w, r.h},
                  (SDL_Color){0, 0, 0, 70});
        fill_rect(a->renderer, (SDL_FRect){r.x + 3.0f, r.y + 3.0f, r.w, r.h},
                  (SDL_Color){0, 0, 0, 55});
    }

    if (m->texture) {
        SDL_RenderTexture(a->renderer, m->texture, NULL, &r);
    } else {
        fill_rect(a->renderer, r, (SDL_Color){31, 31, 38, 255});
        SDL_Color border = m->decode_failed ? COL_ERROR : COL_PANEL_BORDER;
        stroke_rect(a->renderer, r, border, 2.0f);

        char namebuf[128];
        truncate_text(a->font_ui, m->name, r.w - 24.0f, namebuf, sizeof(namebuf));
        draw_text(a->renderer, a->font_ui, namebuf, r.x + 12.0f, r.y + 12.0f, COL_TEXT);

        float cy = r.y + r.h * 0.5f - 10.0f;
        if (m->decode_failed) {
            draw_text_centered(a->renderer, a->font_ui, "could not decode", r.x + r.w * 0.5f,
                               cy - 10.0f, COL_ERROR);
            char ebuf[128];
            truncate_text(a->font_small, m->error, r.w - 24.0f, ebuf, sizeof(ebuf));
            draw_text_centered(a->renderer, a->font_small, ebuf, r.x + r.w * 0.5f,
                               cy + 14.0f, COL_MUTED);
        } else {
            int dots = (int)((a->now_ns / SDL_NS_PER_MS / 300) % 4);
            char load[64];
            SDL_snprintf(load, sizeof(load), "decoding%.*s", dots, "...");
            draw_text_centered(a->renderer, a->font_ui, load, r.x + r.w * 0.5f, cy,
                               COL_MUTED);
        }
    }

    if (hovered && !selected) {
        stroke_rect(a->renderer, (SDL_FRect){r.x - 1.0f, r.y - 1.0f, r.w + 2.0f,
                                             r.h + 2.0f},
                    with_alpha(COL_TEXT, 110), 1.0f);
    }
    if (selected) {
        stroke_rect(a->renderer, (SDL_FRect){r.x - 2.0f, r.y - 2.0f, r.w + 4.0f,
                                             r.h + 4.0f},
                    COL_ACCENT, 2.0f);
    }
    if (m->sync_group > 0 && app_group_size(a, m->sync_group) >= 2) {
        SDL_Color gc = app_group_color(m->sync_group);
        stroke_rect(a->renderer, (SDL_FRect){r.x - 5.0f, r.y - 5.0f, r.w + 10.0f,
                                             r.h + 10.0f},
                    gc, 3.0f);
    }

    if (m->is_video) {
        bool hud_visible = app_item_hud_visible(a, m);
        render_video_hud(a, m, r, hud_visible);

        /* A stable mute target. The hover HUD can vanish when the pointer
           leaves the item or the item is small; this badge stays put. */
        SDL_FRect audio_badge;
        if (app_item_audio_badge_rect(a, m, &audio_badge)) {
            draw_mute_badge(a, audio_badge, !m->muted && m->audio_ready);
        }

        if (hovered && m->duration > 0.0) {
            SDL_FRect play, mute, loop, bar;
            app_item_hud_rects(a, m, &play, &mute, &loop, &bar);
            SDL_FRect bar_hit = {bar.x - 2.0f, bar.y - 6.0f, bar.w + 4.0f, bar.h + 10.0f};
            if (bar.w > 0.0f && a->mouse_x >= bar_hit.x && a->mouse_x <= bar_hit.x + bar_hit.w &&
                a->mouse_y >= bar_hit.y && a->mouse_y <= bar_hit.y + bar_hit.h) {
                float frac = (a->mouse_x - r.x) / fmaxf(r.w, 1.0f);
                frac = fafan_clampf(frac, 0.0f, 1.0f);
                double t = app_scrub_target(m, frac);
                char tb[32];
                char fb[32];
                char label[96];
                fafan_format_time(t, tb, sizeof(tb));
                format_frame_count(fb, sizeof(fb), m, t);
                if (fb[0]) {
                    SDL_snprintf(label, sizeof(label), "%s  %s", tb, fb);
                } else {
                    SDL_snprintf(label, sizeof(label), "%s", tb);
                }
                const char *tip_label = (r.w < 280.0f && fb[0]) ? fb : label;
                float tw = (float)font_width(a->font_ui, tip_label);
                SDL_FRect tip = {a->mouse_x - (tw + 16.0f) * 0.5f, bar.y - 30.0f,
                                 tw + 16.0f, 24.0f};
                tip.x = fafan_clampf(tip.x, r.x, r.x + r.w - tip.w);
                fill_rect(a->renderer, tip, (SDL_Color){12, 12, 16, 235});
                stroke_rect(a->renderer, tip, with_alpha(COL_TEXT, 50), 1.0f);
                draw_text(a->renderer, a->font_ui, tip_label, tip.x + 8.0f, tip.y + 4.0f,
                          COL_TEXT);

                float cursor_x = a->mouse_x;
                int total = app_frame_count(m);
                if (total > 0) {
                    int frame = app_frame_index_at(m, t);
                    cursor_x = bar.x + bar.w * ((float)frame + 0.5f) / (float)total;
                }
                fill_rect(a->renderer,
                          (SDL_FRect){cursor_x - 1.0f, bar.y - 16.0f, 2.0f, bar.h + 16.0f},
                          COL_ACCENT);
            }
        }
    }
}

static void render_overlay_group(App *a, int group)
{
    int count = app_overlay_members(a, group, NULL, 0);
    if (count < 2) {
        return;
    }
    MediaItem **members =
        (MediaItem **)SDL_malloc((size_t)count * sizeof(MediaItem *));
    float *weights = (float *)SDL_malloc((size_t)count * sizeof(float));
    if (!members || !weights) {
        SDL_free(members);
        SDL_free(weights);
        return;
    }
    app_overlay_members(a, group, members, count);
    app_overlay_opacities(a, group, weights, count);

    MediaItem *top = members[count - 1];
    SDL_FRect r;
    app_item_screen_rect(a, top, &r);
    if (r.x > (float)a->win_w || r.y > (float)a->win_h ||
        r.x + r.w < 0.0f || r.y + r.h < 0.0f) {
        SDL_free(members);
        SDL_free(weights);
        return;
    }

    bool hovered = false;
    bool selected = false;
    for (int i = 0; i < count; i++) {
        hovered = hovered || a->hover == members[i];
        selected = selected || members[i]->selected;
    }

    if (r.w > 40.0f && r.h > 40.0f) {
        fill_rect(a->renderer, (SDL_FRect){r.x + 7.0f, r.y + 7.0f, r.w, r.h},
                  (SDL_Color){0, 0, 0, 70});
        fill_rect(a->renderer, (SDL_FRect){r.x + 3.0f, r.y + 3.0f, r.w, r.h},
                  (SDL_Color){0, 0, 0, 55});
    }

    float cumulative = 0.0f;
    bool drew = false;
    for (int i = 0; i < count; i++) {
        MediaItem *m = members[i];
        cumulative += weights[i];
        float alpha = cumulative > 1e-6f ? weights[i] / cumulative : 0.0f;
        if (!m->texture) {
            continue;
        }
        SDL_SetTextureBlendMode(m->texture, SDL_BLENDMODE_BLEND);
        SDL_SetTextureAlphaMod(
            m->texture, (Uint8)lroundf(fafan_clampf(alpha, 0.0f, 1.0f) * 255.0f));
        SDL_RenderTexture(a->renderer, m->texture, NULL, &r);
        SDL_SetTextureAlphaMod(m->texture, 255);
        drew = true;
    }

    if (!drew) {
        fill_rect(a->renderer, r, (SDL_Color){31, 31, 38, 255});
        stroke_rect(a->renderer, r, COL_PANEL_BORDER, 2.0f);
        char namebuf[128];
        truncate_text(a->font_ui, top->name, r.w - 24.0f, namebuf, sizeof(namebuf));
        draw_text(a->renderer, a->font_ui, namebuf, r.x + 12.0f, r.y + 12.0f,
                  COL_TEXT);
    }

    if (hovered && !selected) {
        stroke_rect(a->renderer,
                    (SDL_FRect){r.x - 1.0f, r.y - 1.0f, r.w + 2.0f, r.h + 2.0f},
                    with_alpha(COL_TEXT, 110), 1.0f);
    }
    if (selected) {
        stroke_rect(a->renderer,
                    (SDL_FRect){r.x - 2.0f, r.y - 2.0f, r.w + 4.0f, r.h + 4.0f},
                    COL_ACCENT, 2.0f);
    }
    if (top->sync_group > 0 && app_group_size(a, top->sync_group) >= 2) {
        SDL_Color gc = app_group_color(top->sync_group);
        stroke_rect(a->renderer,
                    (SDL_FRect){r.x - 5.0f, r.y - 5.0f, r.w + 10.0f, r.h + 10.0f},
                    gc, 3.0f);
    }

    if (top->is_video) {
        bool hud_visible = app_item_hud_visible(a, top);
        render_video_hud(a, top, r, hud_visible);
        SDL_FRect audio_badge;
        if (app_item_audio_badge_rect(a, top, &audio_badge)) {
            draw_mute_badge(a, audio_badge, !top->muted && top->audio_ready);
        }
    }

    SDL_free(members);
    SDL_free(weights);
}

static void render_overlay_panels(App *a)
{
    for (int i = a->item_count - 1; i >= 0; i--) {
        MediaItem *m = a->items[i];
        if (m->overlay_group <= 0 || !app_overlay_is_top_member(a, m)) {
            continue;
        }
        int group = m->overlay_group;
        int count = app_overlay_members(a, group, NULL, 0);
        if (count < 2) {
            continue;
        }
        if (m->overlay_collapsed) {
            SDL_FRect arrow;
            if (app_overlay_collapsed_rect(a, group, &arrow)) {
                fill_rect(a->renderer, arrow, (SDL_Color){20, 20, 26, 244});
                stroke_rect(a->renderer, arrow, with_alpha(COL_TEAL, 170), 1.0f);
                draw_text_centered(a->renderer, a->font_ui, ">",
                                   arrow.x + arrow.w * 0.5f, arrow.y + 3.0f,
                                   COL_TEAL);
            }
            continue;
        }
        SDL_FRect panel;
        if (!app_overlay_panel_rect(a, group, &panel)) {
            continue;
        }
        MediaItem **members =
            (MediaItem **)SDL_malloc((size_t)count * sizeof(MediaItem *));
        float *weights = (float *)SDL_malloc((size_t)count * sizeof(float));
        if (!members || !weights) {
            SDL_free(members);
            SDL_free(weights);
            continue;
        }
        app_overlay_members(a, group, members, count);
        app_overlay_opacities(a, group, weights, count);

        fill_rect(a->renderer, panel, (SDL_Color){20, 20, 26, 244});
        stroke_rect(a->renderer, panel, with_alpha(COL_TEAL, 170), 1.0f);

        SDL_FRect collapse;
        if (app_overlay_collapse_rect(a, group, &collapse)) {
            fill_rect(a->renderer, collapse, with_alpha(COL_TEAL, 18));
            stroke_rect(a->renderer, collapse, with_alpha(COL_TEAL, 110), 1.0f);
            draw_text_centered(a->renderer, a->font_ui, "<",
                               collapse.x + collapse.w * 0.5f, collapse.y,
                               COL_TEAL);
        }

        char title[32];
        SDL_snprintf(title, sizeof(title), "OVERLAY %d", count);
        draw_text(a->renderer, a->font_ui, title, panel.x + 28.0f,
                  panel.y + 4.0f, COL_TEAL);

        SDL_FRect close;
        if (app_overlay_close_rect(a, group, &close)) {
            fill_rect(a->renderer, close, with_alpha(COL_TEAL, 24));
            stroke_rect(a->renderer, close, with_alpha(COL_TEAL, 130), 1.0f);
            draw_text_centered(a->renderer, a->font_small, "UNOVERLAY",
                               close.x + close.w * 0.5f, close.y + 4.0f,
                               COL_TEAL);
        }

        for (int k = 0; k < count; k++) {
            SDL_FRect row, track;
            if (!app_overlay_slider_rect(a, group, k, &row, &track)) {
                continue;
            }
            bool active = a->overlay_slider_drag &&
                          a->overlay_slider_group == group &&
                          a->overlay_slider_index == k;
            if (active) {
                fill_rect(a->renderer,
                          (SDL_FRect){row.x - 4.0f, row.y, row.w + 8.0f, row.h},
                          with_alpha(COL_TEAL, 22));
            }

            char label[128];
            truncate_text(a->font_small, members[k]->name, 94.0f, label,
                          sizeof(label));
            draw_text(a->renderer, a->font_small, label, row.x,
                      row.y + 9.0f, COL_MUTED);

            SDL_FRect mute;
            if (app_overlay_mute_rect(a, group, k, &mute)) {
                draw_chip(a, mute, "M",
                          members[k]->has_audio && !members[k]->muted &&
                              members[k]->audio_ready,
                          COL_ACCENT);
            }

            fill_rect(a->renderer, track, COL_TRACK);
            float p = fafan_clampf(weights[k], 0.0f, 1.0f);
            fill_rect(a->renderer,
                      (SDL_FRect){track.x, track.y, track.w * p, track.h},
                      COL_TEAL);
            float knob_x = track.x + track.w * p;
            fill_rect(a->renderer,
                      (SDL_FRect){knob_x - 2.0f, track.y - 5.0f, 4.0f,
                                  track.h + 10.0f},
                      COL_TEXT);

            char pct[16];
            SDL_snprintf(pct, sizeof(pct), "%d%%",
                         (int)lroundf(p * 100.0f));
            draw_text_right(a->renderer, a->font_ui, pct,
                            row.x + row.w, row.y + 4.0f,
                            active ? COL_TEXT : COL_MUTED);
        }
        SDL_free(members);
        SDL_free(weights);
    }
}

static void render_overlay_prompt(App *a)
{
    if (a->drag != DRAG_MOVE || !a->overlay_source || !a->overlay_target ||
        a->overlay_cancelled) {
        return;
    }
    MediaItem *target = a->overlay_target;
    SDL_FRect tr;
    app_item_screen_rect(a, target, &tr);

    stroke_rect(a->renderer,
                (SDL_FRect){tr.x - 3.0f, tr.y - 3.0f, tr.w + 6.0f, tr.h + 6.0f},
                COL_TEAL, 3.0f);

    const char *msg = "OVERLAY";
    const char *hint = "release left click / right click cancels";
    float tw = (float)font_width(a->font_ui, msg);
    float hw = (float)font_width(a->font_small, hint);
    float w = fmaxf(fmaxf(tw, hw) + 36.0f, 240.0f);
    float h = 50.0f;
    float x = tr.x + tr.w * 0.5f - w * 0.5f;
    float y = tr.y - h - 14.0f;
    if (y < 48.0f) {
        y = tr.y + 14.0f;
    }
    x = fafan_clampf(x, 8.0f, fmaxf(8.0f, (float)a->win_w - w - 8.0f));
    y = fafan_clampf(y, 48.0f, fmaxf(48.0f, (float)a->win_h - 40.0f - h));

    fill_rect(a->renderer, (SDL_FRect){x, y, w, h},
              (SDL_Color){20, 20, 26, 246});
    stroke_rect(a->renderer, (SDL_FRect){x, y, w, h}, COL_TEAL, 2.0f);
    draw_text_centered(a->renderer, a->font_ui, msg, x + w * 0.5f, y + 8.0f,
                       COL_TEAL);
    draw_text_centered(a->renderer, a->font_small, hint, x + w * 0.5f,
                       y + 30.0f, COL_MUTED);
}

static void render_empty_state(App *a)
{
    if (a->item_count > 0) {
        return;
    }
    float bw = fminf(600.0f, (float)a->win_w - 80.0f);
    float bh = fminf(270.0f, (float)a->win_h - 160.0f);
    SDL_FRect box = {(float)a->win_w * 0.5f - bw * 0.5f,
                     (float)a->win_h * 0.5f - bh * 0.5f - 10.0f, bw, bh};
    SDL_Color border = a->drop_active ? COL_TEAL : with_alpha(COL_TEXT, 60);
    draw_dashed_rect(a->renderer, box, border, 12.0f, 8.0f, 2.0f);

    float cx = box.x + box.w * 0.5f;
    SDL_Color plus = a->drop_active ? COL_TEAL : with_alpha(COL_TEXT, 120);
    fill_rect(a->renderer, (SDL_FRect){cx - 23.0f, box.y + 40.0f, 46.0f, 6.0f}, plus);
    fill_rect(a->renderer, (SDL_FRect){cx - 3.0f, box.y + 20.0f, 6.0f, 46.0f}, plus);

    draw_text_centered(a->renderer, a->font_big, "Drop images & videos here", cx,
                       box.y + 88.0f, COL_TEXT);
    draw_text_centered(a->renderer, a->font_ui, "or press O to open files", cx,
                       box.y + 124.0f, COL_MUTED);
    draw_text_centered(a->renderer, a->font_ui, "MP4  MKV  MOV  WEBM  GIF  PNG  JPG  WEBP  EXR",
                       cx, box.y + box.h - 72.0f, COL_DIM);
    draw_text_centered(a->renderer, a->font_ui,
                       "Select 2+ videos and press S to sync their time", cx,
                       box.y + box.h - 44.0f, COL_DIM);
}

static MediaItem *review_video(const App *a)
{
    if (a->hover && a->hover->is_video) {
        return a->hover;
    }
    if (a->anchor && a->anchor->is_video && a->anchor->selected) {
        return a->anchor;
    }
    MediaItem *only = NULL;
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->is_video && m->selected) {
            if (only) {
                return NULL;
            }
            only = m;
        }
    }
    return only;
}

static bool point_in_rect(float x, float y, const SDL_FRect *r)
{
    return x >= r->x && y >= r->y && x <= r->x + r->w && y <= r->y + r->h;
}

static void draw_board_action(App *a, SDL_FRect r, const char *label, SDL_Color color,
                                bool hovered)
{
    fill_rect(a->renderer, r, hovered ? with_alpha(color, 55) : COL_CHIP);
    stroke_rect(a->renderer, r, hovered ? color : with_alpha(color, 90), 1.0f);
    float tw = (float)font_width(a->font_ui, label);
    draw_text(a->renderer, a->font_ui, label, r.x + (r.w - tw) * 0.5f,
              r.y + (r.h - 16.0f) * 0.5f, hovered ? color : with_alpha(color, 200));
}

static void render_board_ui(App *a)
{
    if (!a->board_dir[0]) {
        return;
    }
    SDL_FRect button;
    app_board_button_rect(a, &button);
    if (button.w < 20.0f) {
        return;
    }

    bool open = a->board_menu_open;
    fill_rect(a->renderer, button, with_alpha(COL_TEXT, 16));
    stroke_rect(a->renderer, button, open ? COL_ACCENT : with_alpha(COL_TEXT, 55), 1.0f);

    char label[BOARD_NAME_CAP];
    if (a->board_path[0]) {
        app_board_label(a->board_path, label, sizeof(label));
    } else {
        fafan_strlcpy(label, "board", sizeof(label));
    }
    char shown[BOARD_NAME_CAP];
    truncate_text(a->font_ui, label, button.w - 30.0f, shown, sizeof(shown));
    draw_text(a->renderer, a->font_ui, shown, button.x + 8.0f, button.y + 5.0f, COL_TEXT);

    SDL_Color chevron = open ? COL_ACCENT : COL_MUTED;
    SDL_SetRenderDrawColor(a->renderer, chevron.r, chevron.g, chevron.b, chevron.a);
    float cx = button.x + button.w - 15.0f;
    float cy = button.y + 12.0f;
    SDL_RenderLine(a->renderer, cx - 4.0f, cy, cx, cy + 4.0f);
    SDL_RenderLine(a->renderer, cx, cy + 4.0f, cx + 4.0f, cy);

    if (!open) {
        return;
    }

    SDL_FRect menu;
    app_board_menu_rect(a, &menu);
    fill_rect(a->renderer, (SDL_FRect){menu.x + 4.0f, menu.y + 6.0f, menu.w, menu.h},
              (SDL_Color){0, 0, 0, 80});
    draw_panel(a->renderer, menu, (SDL_Color){24, 24, 30, 250}, COL_PANEL_BORDER);

    SDL_FRect new_row = {menu.x + 6.0f, menu.y + BOARD_MENU_PAD, menu.w - 12.0f,
                         BOARD_NEW_ROW_H};
    bool new_hover = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &new_row);
    if (new_hover) {
        fill_rect(a->renderer, new_row, with_alpha(COL_ACCENT, 30));
    }
    draw_text(a->renderer, a->font_ui, "+ New board", new_row.x + 8.0f,
              new_row.y + 7.0f, COL_ACCENT);

    float list_top = menu.y + BOARD_MENU_PAD + BOARD_NEW_ROW_H;
    fill_rect(a->renderer, (SDL_FRect){menu.x + 6.0f, list_top, menu.w - 12.0f, 1.0f},
              COL_PANEL_BORDER);
    list_top += 1.0f;

    int rows = app_board_menu_visible_rows(a);
    for (int i = a->board_menu_scroll; i < a->board_count && i < a->board_menu_scroll + rows;
         i++) {
        SDL_FRect row;
        if (!app_board_menu_row_rect(a, i, &row)) {
            continue;
        }
        bool current = a->board_path[0] &&
                       app_board_path_equal(a->boards[i].path, a->board_path);
        bool hovered = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &row);
        if (current) {
            fill_rect(a->renderer, row, with_alpha(COL_ACCENT, 26));
            fill_rect(a->renderer, (SDL_FRect){row.x, row.y, 3.0f, row.h}, COL_ACCENT);
        } else if (hovered) {
            fill_rect(a->renderer, row, with_alpha(COL_TEXT, 12));
        }
        SDL_FRect rename_btn, delete_btn;
        app_board_row_action_rects(&row, &rename_btn, &delete_btn);
        float name_w = rename_btn.x - row.x - 8.0f;
        if (name_w > 0.0f) {
            char name[BOARD_NAME_CAP];
            truncate_text(a->font_ui, a->boards[i].name, name_w, name, sizeof(name));
            draw_text(a->renderer, a->font_ui, name, row.x + 10.0f, row.y + 4.0f,
                      current ? COL_ACCENT : COL_TEXT);
        }
        bool rename_hovered = a->mouse_inside &&
                              point_in_rect(a->mouse_x, a->mouse_y, &rename_btn);
        bool delete_hovered = a->mouse_inside &&
                              point_in_rect(a->mouse_x, a->mouse_y, &delete_btn);
        draw_board_action(a, rename_btn, "Ren", COL_ACCENT, rename_hovered);
        draw_board_action(a, delete_btn, "Del", COL_ERROR, delete_hovered);
    }

    if (rows > 0 && a->board_count > rows) {
        float track_x = menu.x + menu.w - 5.0f;
        float track_h = (float)rows * BOARD_MENU_ROW_H;
        fill_rect(a->renderer, (SDL_FRect){track_x, list_top, 2.0f, track_h},
                  with_alpha(COL_TEXT, 28));
        float thumb_h = track_h * (float)rows / (float)a->board_count;
        int max_scroll = a->board_count - rows;
        float t = max_scroll > 0 ? (float)a->board_menu_scroll / (float)max_scroll : 0.0f;
        fill_rect(a->renderer,
                  (SDL_FRect){track_x, list_top + (track_h - thumb_h) * t, 2.0f, thumb_h},
                  with_alpha(COL_ACCENT, 190));
    }
}

static void render_bars(App *a)
{
    SDL_FRect top = {0, 0, (float)a->win_w, 44.0f};
    fill_rect(a->renderer, top, COL_PANEL);
    fill_rect(a->renderer, (SDL_FRect){0, 43.0f, (float)a->win_w, 1.0f}, COL_PANEL_BORDER);

    fill_rect(a->renderer, (SDL_FRect){16.0f, 15.0f, 14.0f, 14.0f}, COL_TEAL);
    fill_rect(a->renderer, (SDL_FRect){20.0f, 19.0f, 6.0f, 6.0f}, COL_BG);
    draw_text(a->renderer, a->font_big, "fafan", 38.0f, 10.0f, COL_TEXT);
    draw_text(a->renderer, a->font_ui, "reference board", 38.0f + 5.0f * 18.0f + 12.0f,
              15.0f, COL_DIM);

    SDL_FRect board_button;
    app_board_button_rect(a, &board_button);
    float right_text_w = (float)a->win_w - 16.0f - (board_button.x + board_button.w + 20.0f);

    char right[512];
    if (a->hover) {
        MediaItem *m = a->hover;
        char meta[256];
        if (m->is_video) {
            char dur[32];
            int frames = app_frame_count(m);
            const char *audio_state;
            if (!m->has_audio) {
                audio_state = "no audio";
            } else if (!m->audio_ready) {
                audio_state = "no output";
            } else if (m->muted) {
                audio_state = "muted";
            } else {
                audio_state = "audio";
            }
            if (m->duration > 0.0) {
                fafan_format_time(m->duration, dur, sizeof(dur));
                if (frames > 0) {
                    SDL_snprintf(meta, sizeof(meta),
                                 "%dx%d  %.2f fps  %d frames  %s  %s%s", m->src_w,
                                 m->src_h, m->fps, frames, dur, audio_state,
                                 m->sync_group > 0 && app_group_size(a, m->sync_group) >= 2
                                     ? "  synced"
                                     : "");
                } else {
                    SDL_snprintf(meta, sizeof(meta), "%dx%d  %.2f fps  %s  %s%s",
                                 m->src_w, m->src_h, m->fps, dur, audio_state,
                                 m->sync_group > 0 && app_group_size(a, m->sync_group) >= 2
                                     ? "  synced"
                                     : "");
                }
            } else {
                SDL_snprintf(meta, sizeof(meta), "%dx%d  video  %s", m->src_w, m->src_h,
                             audio_state);
            }
            SDL_snprintf(right, sizeof(right), "%s   |   %s", m->name, meta);
        } else {
            SDL_snprintf(right, sizeof(right), "%s   |   %dx%d image", m->name, m->src_w,
                         m->src_h);
        }
        fafan_ascii_sanitize(right);
        if (right_text_w >= 40.0f) {
            char trunc[512];
            truncate_text(a->font_ui, right, right_text_w, trunc, sizeof(trunc));
            draw_text_right(a->renderer, a->font_ui, trunc, (float)a->win_w - 16.0f, 15.0f,
                            COL_MUTED);
        }
    } else {
        int sel = app_selected_count(a);
        if (sel > 0) {
            SDL_snprintf(right, sizeof(right), "%d item%s   |   %d selected", a->item_count,
                         a->item_count == 1 ? "" : "s", sel);
        } else {
            SDL_snprintf(right, sizeof(right), "%d item%s", a->item_count,
                         a->item_count == 1 ? "" : "s");
        }
        if (right_text_w >= 40.0f) {
            char trunc[512];
            truncate_text(a->font_ui, right, right_text_w, trunc, sizeof(trunc));
            draw_text_right(a->renderer, a->font_ui, trunc, (float)a->win_w - 16.0f, 15.0f,
                            COL_MUTED);
        }
    }

    SDL_FRect bottom = {0, (float)a->win_h - 30.0f, (float)a->win_w, 30.0f};
    fill_rect(a->renderer, bottom, COL_PANEL);
    fill_rect(a->renderer, (SDL_FRect){0, (float)a->win_h - 30.0f, (float)a->win_w, 1.0f},
              COL_PANEL_BORDER);

    const char *hint;
    if (a->item_count == 0) {
        hint = "Drag & drop media anywhere   |   O open   |   H help";
    } else if (app_selected_count(a) > 0) {
        hint = "Space play   |   , . frame step   |   S sync   |   F fit   |   H help";
    } else {
        hint = "Space play all   |   S sync videos   |   F fit   |   H help";
    }
    draw_text(a->renderer, a->font_ui, hint, 16.0f, (float)a->win_h - 22.0f, COL_MUTED);

    char zoombuf[64];
    SDL_snprintf(zoombuf, sizeof(zoombuf), "%d%%", (int)lroundf(a->zoom * 100.0f));
    float zoom_w = (float)font_width(a->font_ui, zoombuf);

    char framebuf[64];
    framebuf[0] = '\0';
    MediaItem *review = review_video(a);
    if (review) {
        int total = app_frame_count(review);
        if (total > 0) {
            int frame = app_frame_index_at(review, item_display_time(review)) + 1;
            SDL_snprintf(framebuf, sizeof(framebuf), "frame %d / %d", frame, total);
        }
    }
    if (framebuf[0]) {
        float frame_w = (float)font_width(a->font_ui, framebuf);
        float hint_end = 16.0f + (float)font_width(a->font_ui, hint) + 20.0f;
        float frame_right = (float)a->win_w - 16.0f - zoom_w - 20.0f;
        if (frame_right - frame_w > hint_end) {
            draw_text_right(a->renderer, a->font_ui, framebuf, frame_right,
                            (float)a->win_h - 22.0f, COL_MUTED);
        }
    }
    draw_text_right(a->renderer, a->font_ui, zoombuf, (float)a->win_w - 16.0f,
                    (float)a->win_h - 22.0f, COL_DIM);
}

static void render_marquee(App *a)
{
    if (a->drag != DRAG_MARQUEE) {
        return;
    }
    SDL_FRect mr = {fminf(a->marquee_x0, a->marquee_x1),
                    fminf(a->marquee_y0, a->marquee_y1),
                    fabsf(a->marquee_x1 - a->marquee_x0),
                    fabsf(a->marquee_y1 - a->marquee_y0)};
    fill_rect(a->renderer, mr, (SDL_Color){110, 168, 254, 34});
    stroke_rect(a->renderer, mr, with_alpha(COL_ACCENT, 180), 1.0f);
}

static void render_drop_overlay(App *a)
{
    if (!a->drop_active) {
        return;
    }
    stroke_rect(a->renderer, (SDL_FRect){7.0f, 7.0f, (float)a->win_w - 14.0f,
                                         (float)a->win_h - 14.0f},
                COL_TEAL, 3.0f);
    const char *msg = "Release to add media to the board";
    float tw = (float)font_width(a->font_ui, msg);
    SDL_FRect pill = {(float)a->win_w * 0.5f - (tw + 40.0f) * 0.5f, 70.0f,
                      tw + 40.0f, 42.0f};
    fill_rect(a->renderer, pill, (SDL_Color){20, 20, 26, 240});
    stroke_rect(a->renderer, pill, COL_TEAL, 2.0f);
    draw_text(a->renderer, a->font_ui, msg, pill.x + 20.0f, pill.y + 12.0f, COL_TEXT);

    float x = fafan_clampf(a->drop_x, 20.0f, (float)a->win_w - 20.0f);
    float y = fafan_clampf(a->drop_y, 60.0f, (float)a->win_h - 40.0f);
    fill_rect(a->renderer, (SDL_FRect){x - 12.0f, y - 1.0f, 24.0f, 2.0f}, COL_TEAL);
    fill_rect(a->renderer, (SDL_FRect){x - 1.0f, y - 12.0f, 2.0f, 24.0f}, COL_TEAL);
}

static void render_toast(App *a)
{
    if (a->update_popup_open) {
        return;
    }
    if (!a->toast[0] || a->now_ns >= a->toast_until_ns) {
        return;
    }
    uint64_t left = a->toast_until_ns - a->now_ns;
    int alpha = 255;
    if (left < fafan_seconds_to_ns(0.6)) {
        alpha = (int)(255.0 * (double)left / (double)fafan_seconds_to_ns(0.6));
    }
    char text[512];
    truncate_text(a->font_ui, a->toast, (float)a->win_w - 120.0f, text, sizeof(text));
    float tw = (float)font_width(a->font_ui, text);
    float toast_y = (float)a->win_h - 78.0f;
    if (a->update_available && !a->update_popup_open) {
        /* Keep the update button in the bottom-right corner clear. */
        toast_y -= 42.0f;
    }
    SDL_FRect box = {(float)a->win_w * 0.5f - (tw + 36.0f) * 0.5f, toast_y,
                     tw + 36.0f, 36.0f};
    fill_rect(a->renderer, box, with_alpha((SDL_Color){22, 22, 28, 242}, alpha));
    stroke_rect(a->renderer, box, with_alpha(COL_PANEL_BORDER, alpha), 1.0f);
    font_draw_alpha(a->renderer, a->font_ui, text, box.x + 18.0f, box.y + 10.0f, COL_TEXT,
                    (Uint8)alpha);
}

static void help_line2(App *a, float x, float y, const char *key, const char *desc,
                       float key_off)
{
    draw_text(a->renderer, a->font_ui, key, x, y, COL_TEXT);
    draw_text(a->renderer, a->font_ui, desc, x + key_off, y, COL_MUTED);
}

static void render_help(App *a)
{
    if (!a->show_help) {
        return;
    }
    fill_rect(a->renderer, (SDL_FRect){0, 0, (float)a->win_w, (float)a->win_h},
              (SDL_Color){0, 0, 0, 170});

    float pw = fminf(900.0f, (float)a->win_w - 40.0f);
    float ph = fminf(560.0f, (float)a->win_h - 40.0f);
    SDL_FRect panel = {(float)a->win_w * 0.5f - pw * 0.5f,
                       (float)a->win_h * 0.5f - ph * 0.5f, pw, ph};
    draw_panel(a->renderer, panel, (SDL_Color){22, 22, 28, 252}, COL_PANEL_BORDER);

    draw_text(a->renderer, a->font_big, "fafan controls", panel.x + 24.0f, panel.y + 20.0f,
              COL_TEAL);
    draw_text_right(a->renderer, a->font_ui, "H or Esc to close", panel.x + panel.w - 24.0f,
                    panel.y + 27.0f, COL_DIM);

    float col1 = panel.x + 26.0f;
    float col2 = panel.x + panel.w * 0.5f + 8.0f;
    float y = panel.y + 72.0f;
    const float lh = 20.0f;
    const float key_off = 176.0f;

    draw_text(a->renderer, a->font_ui, "MOUSE", col1, y, COL_ACCENT);
    y += lh + 2.0f;
    help_line2(a, col1, y, "drag item", "move selection", key_off);
    y += lh;
    help_line2(a, col1, y, "drag over", "do overlay + sync", key_off);
    y += lh;
    help_line2(a, col1, y, "drag empty", "box select", key_off);
    y += lh;
    help_line2(a, col1, y, "right + video", "scrub frames", key_off);
    y += lh;
    help_line2(a, col1, y, "middle / right", "pan (outside video)", key_off);
    y += lh;
    help_line2(a, col1, y, "scroll", "zoom (ctrl: resize)", key_off);
    y += lh;
    help_line2(a, col1, y, "double click", "play / pause", key_off);
    y += lh;
    help_line2(a, col1, y, "speaker badge", "mute / unmute clip", key_off);
    y += lh;
    help_line2(a, col1, y, "drag scrub bar", "absolute scrub", key_off);
    y += lh + 14.0f;

    draw_text(a->renderer, a->font_ui, "BOARD", col1, y, COL_ACCENT);
    y += lh + 2.0f;
    help_line2(a, col1, y, "F", "fit selection / all", key_off);
    y += lh;
    help_line2(a, col1, y, "0", "zoom to 100%", key_off);
    y += lh;
    help_line2(a, col1, y, "[  ]", "send back / front", key_off);
    y += lh;
    help_line2(a, col1, y, "ctrl + A", "select all", key_off);
    y += lh;
    help_line2(a, col1, y, "delete", "remove selected", key_off);
    y += lh;
    help_line2(a, col1, y, "ctrl + S", "save board", key_off);
    y += lh;
    help_line2(a, col1, y, "ctrl+shift+S", "save as new board", key_off);
    y += lh;
    help_line2(a, col1, y, "ctrl + N", "new empty board", key_off);
    y += lh;
    help_line2(a, col1, y, "O", "open media files", key_off);
    y += lh;
    help_line2(a, col1, y, "F11 / F12", "fullscreen / snapshot", key_off);
    y += lh;

    y = panel.y + 72.0f;
    draw_text(a->renderer, a->font_ui, "PLAYBACK", col2, y, COL_ACCENT);
    y += lh + 2.0f;
    help_line2(a, col2, y, "space", "play / pause", key_off);
    y += lh;
    help_line2(a, col2, y, "left / right", "seek 5 seconds", key_off);
    y += lh;
    help_line2(a, col2, y, "shift + arrows", "seek 1 second", key_off);
    y += lh;
    help_line2(a, col2, y, "alt + arrows", "step one frame", key_off);
    y += lh;
    help_line2(a, col2, y, ",  .", "step one frame", key_off);
    y += lh;
    help_line2(a, col2, y, "home / end", "start / end", key_off);
    y += lh;
    help_line2(a, col2, y, "scrub bar", "frame preview", key_off);
    y += lh;
    help_line2(a, col2, y, "T", "test audio output", key_off);
    y += lh + 14.0f;

    draw_text(a->renderer, a->font_ui, "TIME SYNC", col2, y, COL_ACCENT);
    y += lh + 2.0f;
    help_line2(a, col2, y, "S", "sync to anchor", key_off);
    y += lh;
    help_line2(a, col2, y, "shift + S", "sync to 0:00", key_off);
    y += lh;
    help_line2(a, col2, y, "U / shift+U", "unsync / unoverlay", key_off);
    y += lh;
    help_line2(a, col2, y, "L  /  M", "loop / mute", key_off);
    y += lh + 8.0f;
    draw_text(a->renderer, a->font_ui,
              "Last clicked video = anchor.", col2, y, COL_DIM);
    y += lh;
    draw_text(a->renderer, a->font_ui,
              "Synced clips share media time.", col2, y, COL_DIM);
    y += lh;
    draw_text(a->renderer, a->font_ui,
              "Only one clip's audio is unmuted.", col2, y, COL_DIM);
    y += lh;

    draw_text(a->renderer, a->font_small,
              "fafan " FAFAN_VERSION "  -  SDL3 + FFmpeg  -  drag & drop, compare, sync",
              panel.x + 24.0f, panel.y + panel.h - 24.0f, COL_DIM);

    char audio[256];
    if (a->audio_device) {
        const char *driver = SDL_GetCurrentAudioDriver();
        const char *device = SDL_GetAudioDeviceName(a->audio_device);
        SDL_snprintf(audio, sizeof(audio), "audio: %s  |  %s", driver ? driver : "?",
                     device ? device : "?");
    } else {
        SDL_snprintf(audio, sizeof(audio), "audio: no output device");
    }
    fafan_ascii_sanitize(audio);
    draw_text(a->renderer, a->font_small, audio, panel.x + 24.0f,
              panel.y + panel.h - 42.0f, COL_DIM);
}

static void draw_dialog_button(App *a, SDL_FRect r, const char *label, SDL_Color color,
                               bool filled, bool hovered)
{
    fill_rect(a->renderer, r, filled ? with_alpha(color, hovered ? 80 : 50) : COL_CHIP);
    stroke_rect(a->renderer, r, hovered ? color : with_alpha(color, filled ? 220 : 100),
                1.0f);
    float tw = (float)font_width(a->font_ui, label);
    draw_text(a->renderer, a->font_ui, label, r.x + (r.w - tw) * 0.5f,
              r.y + (r.h - 16.0f) * 0.5f, filled ? color : COL_MUTED);
}

static void render_board_dialogs(App *a)
{
    if (!a->board_rename_active && !a->board_delete_active) {
        return;
    }

    fill_rect(a->renderer, (SDL_FRect){0, 0, (float)a->win_w, (float)a->win_h},
              (SDL_Color){0, 0, 0, 170});

    SDL_FRect dialog;
    app_board_dialog_rect(a, &dialog);
    fill_rect(a->renderer, (SDL_FRect){dialog.x + 5.0f, dialog.y + 7.0f, dialog.w,
                                       dialog.h},
              (SDL_Color){0, 0, 0, 100});
    draw_panel(a->renderer, dialog, (SDL_Color){22, 22, 28, 252}, COL_PANEL_BORDER);

    const char *title = a->board_rename_active ? "Rename board" : "Delete board";
    draw_text(a->renderer, a->font_big, title, dialog.x + 20.0f, dialog.y + 14.0f,
              a->board_delete_active ? COL_ERROR : COL_ACCENT);

    if (a->board_rename_active) {
        draw_text(a->renderer, a->font_ui, "Board name", dialog.x + 20.0f,
                  dialog.y + 50.0f, COL_MUTED);

        SDL_FRect input;
        app_board_dialog_input_rect(a, &input);
        fill_rect(a->renderer, input, (SDL_Color){17, 17, 21, 255});
        stroke_rect(a->renderer, input, COL_ACCENT, 1.0f);
        draw_text(a->renderer, a->font_ui, a->rename_text, input.x + 8.0f,
                  input.y + (input.h - 16.0f) * 0.5f, COL_TEXT);

        float caret_x = input.x + 8.0f + (float)a->rename_cursor * (float)a->font_ui->cell_w;
        float caret_max = input.x + input.w - 8.0f;
        if (caret_x > caret_max) {
            caret_x = caret_max;
        }
        if (caret_x < input.x + 8.0f) {
            caret_x = input.x + 8.0f;
        }
        SDL_SetRenderDrawColor(a->renderer, COL_ACCENT.r, COL_ACCENT.g, COL_ACCENT.b,
                               COL_ACCENT.a);
        SDL_RenderLine(a->renderer, caret_x, input.y + 7.0f, caret_x,
                       input.y + input.h - 7.0f);

        draw_text(a->renderer, a->font_small, "Enter saves   Esc cancels",
                  dialog.x + 20.0f, dialog.y + 116.0f, COL_DIM);
    } else {
        char label[BOARD_NAME_CAP];
        app_board_label(a->board_dialog_path, label, sizeof(label));
        char msg[BOARD_NAME_CAP + 32];
        SDL_snprintf(msg, sizeof(msg), "Delete \"%s\"?", label);
        char shown[BOARD_NAME_CAP + 32];
        truncate_text(a->font_ui, msg, dialog.w - 40.0f, shown, sizeof(shown));
        draw_text(a->renderer, a->font_ui, shown, dialog.x + 20.0f, dialog.y + 76.0f,
                  COL_TEXT);
        draw_text(a->renderer, a->font_ui, "This cannot be undone.", dialog.x + 20.0f,
                  dialog.y + 106.0f, COL_MUTED);
    }

    SDL_FRect ok, cancel;
    app_board_dialog_ok_rect(a, &ok);
    app_board_dialog_cancel_rect(a, &cancel);
    bool ok_hovered = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &ok);
    bool cancel_hovered = a->mouse_inside &&
                          point_in_rect(a->mouse_x, a->mouse_y, &cancel);
    draw_dialog_button(a, cancel, "Cancel", COL_MUTED, false, cancel_hovered);
    draw_dialog_button(a, ok, a->board_rename_active ? "Save" : "Delete",
                       a->board_rename_active ? COL_ACCENT : COL_ERROR, true,
                       ok_hovered);
}

static void render_update_button(App *a)
{
    if (!a->update_available || a->update_popup_open) {
        return;
    }
    SDL_FRect button;
    app_update_button_rect(a, &button);
    if (button.w < 40.0f) {
        return;
    }
    bool hovered = a->mouse_inside && point_in_rect(a->mouse_x, a->mouse_y, &button);
    fill_rect(a->renderer, button,
              with_alpha(COL_ACCENT, hovered ? 62 : 34));
    stroke_rect(a->renderer, button,
                hovered ? COL_ACCENT : with_alpha(COL_ACCENT, 190), 1.0f);

    char label[64];
    app_update_button_label(a, label, sizeof(label));
    char shown[64];
    truncate_text(a->font_ui, label, button.w - 20.0f, shown, sizeof(shown));
    float tw = (float)font_width(a->font_ui, shown);
    draw_text(a->renderer, a->font_ui, shown,
              button.x + (button.w - tw) * 0.5f, button.y + 9.0f, COL_ACCENT);
}

static void render_update_dialog(App *a)
{
    if (!a->update_popup_open) {
        return;
    }

    fill_rect(a->renderer, (SDL_FRect){0, 0, (float)a->win_w, (float)a->win_h},
              (SDL_Color){0, 0, 0, 170});

    SDL_FRect dialog;
    app_update_dialog_rect(a, &dialog);
    fill_rect(a->renderer, (SDL_FRect){dialog.x + 5.0f, dialog.y + 7.0f, dialog.w,
                                       dialog.h},
              (SDL_Color){0, 0, 0, 100});
    draw_panel(a->renderer, dialog, (SDL_Color){22, 22, 28, 252}, COL_PANEL_BORDER);

    char title[64];
    truncate_text(a->font_big, "Update available", dialog.w - 40.0f, title,
                  sizeof(title));
    draw_text(a->renderer, a->font_big, title, dialog.x + 20.0f,
              dialog.y + 14.0f, COL_ACCENT);

    char line[128];
    SDL_snprintf(line, sizeof(line), "fafan %s is available.",
                 a->update_version[0] ? a->update_version : "new version");
    char shown[128];
    truncate_text(a->font_ui, line, dialog.w - 40.0f, shown, sizeof(shown));
    draw_text(a->renderer, a->font_ui, shown, dialog.x + 20.0f, dialog.y + 56.0f,
              COL_TEXT);

    draw_text(a->renderer, a->font_ui,
              "You are running fafan " FAFAN_VERSION ".",
              dialog.x + 20.0f, dialog.y + 84.0f, COL_MUTED);
    truncate_text(a->font_ui, "Download the latest build from GitHub.",
                  dialog.w - 40.0f, shown, sizeof(shown));
    draw_text(a->renderer, a->font_ui, shown, dialog.x + 20.0f, dialog.y + 112.0f,
              COL_DIM);
    truncate_text(a->font_small, "github.com/OrangIPA/fafan-proto",
                  dialog.w - 40.0f, shown, sizeof(shown));
    draw_text(a->renderer, a->font_small, shown, dialog.x + 20.0f,
              dialog.y + 140.0f, COL_DIM);

    SDL_FRect download, later;
    app_update_download_rect(a, &download);
    app_update_later_rect(a, &later);
    bool download_hovered = a->mouse_inside &&
                            point_in_rect(a->mouse_x, a->mouse_y, &download);
    bool later_hovered = a->mouse_inside &&
                         point_in_rect(a->mouse_x, a->mouse_y, &later);
    draw_dialog_button(a, later, "Later", COL_MUTED, false, later_hovered);
    draw_dialog_button(a, download, "Download", COL_ACCENT, true,
                       download_hovered);
}

void app_render(App *a)
{
    SDL_SetRenderDrawColor(a->renderer, COL_BG.r, COL_BG.g, COL_BG.b, 255);
    SDL_RenderClear(a->renderer);

    draw_grid(a);
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!app_overlay_is_top_member(a, m)) {
            continue;
        }
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        render_video_title(a, m, r);
    }
    render_overlay_panels(a);
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (m->overlay_group > 0) {
            if (app_overlay_is_top_member(a, m)) {
                render_overlay_group(a, m->overlay_group);
            }
            continue;
        }
        render_item(a, m);
    }
    for (int i = 0; i < a->item_count; i++) {
        MediaItem *m = a->items[i];
        if (!app_overlay_is_top_member(a, m)) {
            continue;
        }
        SDL_FRect r;
        app_item_screen_rect(a, m, &r);
        if (m->sync_group > 0) {
            render_sync_badge(a, m, r);
        }
    }
    render_overlay_prompt(a);

    render_empty_state(a);
    render_marquee(a);
    render_drop_overlay(a);
    render_bars(a);
    render_board_ui(a);
    render_update_button(a);
    render_help(a);
    render_board_dialogs(a);
    render_update_dialog(a);
    render_toast(a);

    if (a->screenshot_pending) {
        a->screenshot_pending = false;
        if (app_save_screenshot(a, a->screenshot_path)) {
            app_toast(a, "Saved %s", a->screenshot_path);
        } else {
            app_toast(a, "Snapshot failed: %s", SDL_GetError());
        }
    }
}
