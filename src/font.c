#include "font.h"

#include "font5x7.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define ATLAS_COLS 16
#define ATLAS_ROWS 16

Font *font_create(SDL_Renderer *renderer, int scale)
{
    if (!renderer || scale < 1) {
        return NULL;
    }

    Font *font = (Font *)SDL_calloc(1, sizeof(Font));
    if (!font) {
        return NULL;
    }
    font->scale = scale;
    font->cell_w = 6 * scale;
    font->cell_h = 8 * scale;

    int w = ATLAS_COLS * font->cell_w;
    int h = ATLAS_ROWS * font->cell_h;
    SDL_Surface *surface = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_RGBA32);
    if (!surface) {
        SDL_free(font);
        return NULL;
    }
    SDL_FillSurfaceRect(surface, NULL, 0);

    Uint32 *pixels = (Uint32 *)surface->pixels;
    int pitch = surface->pitch / (int)sizeof(Uint32);
    for (int c = 0; c < 256; c++) {
        int gx = (c % ATLAS_COLS) * font->cell_w;
        int gy = (c / ATLAS_COLS) * font->cell_h;
        for (int col = 0; col < 5; col++) {
            unsigned char bits = FAFAN_FONT5X7[c * 5 + col];
            for (int row = 0; row < 8; row++) {
                if (!(bits & (1u << row))) {
                    continue;
                }
                for (int sy = 0; sy < scale; sy++) {
                    Uint32 *dst = pixels + (gy + row * scale + sy) * pitch + gx + col * scale;
                    for (int sx = 0; sx < scale; sx++) {
                        dst[sx] = 0xFFFFFFFFu;
                    }
                }
            }
        }
    }

    font->texture = SDL_CreateTextureFromSurface(renderer, surface);
    SDL_DestroySurface(surface);
    if (!font->texture) {
        SDL_free(font);
        return NULL;
    }
    SDL_SetTextureBlendMode(font->texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(font->texture, SDL_SCALEMODE_NEAREST);
    return font;
}

void font_destroy(Font *font)
{
    if (!font) {
        return;
    }
    SDL_DestroyTexture(font->texture);
    SDL_free(font);
}

int font_width(const Font *font, const char *text)
{
    if (!font || !text) {
        return 0;
    }
    return (int)strlen(text) * font->cell_w;
}

int font_height(const Font *font)
{
    return font ? font->cell_h : 0;
}

static void font_draw_internal(SDL_Renderer *renderer, const Font *font, const char *text,
                               float x, float y, SDL_Color color, Uint8 alpha)
{
    if (!renderer || !font || !text || !*text) {
        return;
    }

    x = SDL_floorf(x);
    y = SDL_floorf(y);
    SDL_SetTextureColorMod(font->texture, color.r, color.g, color.b);
    SDL_SetTextureAlphaMod(font->texture, (Uint8)((int)color.a * alpha / 255));

    float cx = x;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        int c = *p;
        if (c < 32 || c > 126) {
            c = '?';
        }
        SDL_FRect src = {
            (float)((c % ATLAS_COLS) * font->cell_w),
            (float)((c / ATLAS_COLS) * font->cell_h),
            (float)font->cell_w,
            (float)font->cell_h,
        };
        SDL_FRect dst = {cx, y, (float)font->cell_w, (float)font->cell_h};
        SDL_RenderTexture(renderer, font->texture, &src, &dst);
        cx += (float)font->cell_w;
    }

    SDL_SetTextureColorMod(font->texture, 255, 255, 255);
    SDL_SetTextureAlphaMod(font->texture, 255);
}

void font_draw(SDL_Renderer *renderer, const Font *font, const char *text,
               float x, float y, SDL_Color color)
{
    font_draw_internal(renderer, font, text, x, y, color, 255);
}

void font_draw_alpha(SDL_Renderer *renderer, const Font *font, const char *text,
                     float x, float y, SDL_Color color, Uint8 alpha)
{
    font_draw_internal(renderer, font, text, x, y, color, alpha);
}

void font_drawf(SDL_Renderer *renderer, const Font *font, float x, float y,
                SDL_Color color, const char *fmt, ...)
{
    char buffer[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buffer, sizeof(buffer), fmt, ap);
    va_end(ap);
    font_draw(renderer, font, buffer, x, y, color);
}
