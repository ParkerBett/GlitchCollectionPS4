#ifndef UI_H
#define UI_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include "gfx.h"

typedef struct {
    SDL_Renderer *renderer;
    int font_scale;
    int font_small_scale;
    int font_large_scale;
} UI;

bool ui_init(UI *ui, SDL_Renderer *renderer);
void ui_destroy(UI *ui);

GfxTexture *ui_load_texture(SDL_Renderer *renderer, const char *path);
void ui_draw_text(UI *ui, int scale, const char *text, int x, int y, SDL_Color color);
void ui_draw_text_centered(UI *ui, int scale, const char *text, int center_x, int y, SDL_Color color);
void ui_draw_text_wrapped(UI *ui, int scale, const char *text, int x, int y, int wrap_w, SDL_Color color);
int ui_text_width(int scale, const char *text);
void ui_draw_rect(UI *ui, int x, int y, int w, int h, SDL_Color color);
void ui_draw_rect_outline(UI *ui, int x, int y, int w, int h, int thickness, SDL_Color color);

#endif
