#ifndef FAFAN_FONT_H
#define FAFAN_FONT_H

#include <SDL3/SDL.h>
#include <stdbool.h>

typedef struct Font {
    SDL_Texture *texture;
    int scale;      /* bitmap scale factor (1 = 6x8 cell) */
    int cell_w;     /* 6 * scale */
    int cell_h;     /* 8 * scale */
} Font;

/* Creates a monospace bitmap font atlas. scale 2 => 16px tall text. */
Font *font_create(SDL_Renderer *renderer, int scale);
void font_destroy(Font *font);

int font_width(const Font *font, const char *text);
int font_height(const Font *font);

/* Draws text with its top-left corner at (x, y), in renderer units.
   Only printable ASCII is supported; other bytes draw as '?'. */
void font_draw(SDL_Renderer *renderer, const Font *font, const char *text,
               float x, float y, SDL_Color color);
void font_draw_alpha(SDL_Renderer *renderer, const Font *font, const char *text,
                     float x, float y, SDL_Color color, Uint8 alpha);

void font_drawf(SDL_Renderer *renderer, const Font *font, float x, float y,
                SDL_Color color, const char *fmt, ...);

#endif
