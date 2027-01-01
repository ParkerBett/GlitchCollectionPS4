#ifndef GFX_H
#define GFX_H

#include <SDL2/SDL.h>
#include <stdbool.h>

typedef struct GfxTexture {
    SDL_Texture *sdl;
    unsigned int gl;
    int width;
    int height;
} GfxTexture;

bool gfx_init(int width, int height);
void gfx_shutdown(void);
bool gfx_is_hardware(void);
void gfx_begin_frame(SDL_Renderer *renderer, SDL_Color clear);
void gfx_present(SDL_Renderer *renderer);
void gfx_draw_rect(SDL_Renderer *renderer, int x, int y, int w, int h, SDL_Color color);
void gfx_draw_rect_outline(SDL_Renderer *renderer, int x, int y, int w, int h, int thickness, SDL_Color color);
GfxTexture *gfx_texture_from_surface(SDL_Renderer *renderer, SDL_Surface *surface);
GfxTexture *gfx_texture_create_streaming(SDL_Renderer *renderer, int width, int height);
bool gfx_texture_update_rgba(GfxTexture *texture, const void *pixels, int pitch);
void gfx_texture_destroy(GfxTexture *texture);
void gfx_texture_size(const GfxTexture *texture, int *width, int *height);
void gfx_texture_draw(SDL_Renderer *renderer, const GfxTexture *texture, SDL_Rect dst);

#endif
