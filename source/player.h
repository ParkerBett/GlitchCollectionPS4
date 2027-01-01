#ifndef PLAYER_H
#define PLAYER_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include "gfx.h"

struct PlayerImpl; /* decoder, threads and queues: see player.c */

typedef struct Player {
    bool active;
    bool paused;
    bool eof;
    Uint32 eof_ticks; /* when the finished frame was reached */
    bool failed;
    char error[256];

    struct PlayerImpl *impl;
    SDL_Renderer *renderer;

    GfxTexture *texture; /* most recently uploaded frame */
    bool has_frame;
    int src_w;
    int src_h;
    double duration_ms;

    /* Rapid skip presses are bundled into one seek. */
    bool seek_pending;
    double seek_target;   /* seconds */
    Uint32 seek_requested;

    /* Debug, shown on the loading screen. */
    int decoded_video_frames;
    int decoded_audio_frames;
    char video_debug[128];
} Player;

int  player_open(Player *p, SDL_Renderer *renderer, const char *path);
void player_close(Player *p);
void player_toggle_pause(Player *p);
void player_seek(Player *p, double seconds_delta); /* relative seek */
void player_seek_to(Player *p, double seconds);     /* absolute seek */
int  player_update(Player *p); /* 1 = finished, 0 = keep going */
void player_render(Player *p, SDL_Renderer *renderer, SDL_Rect dst);

double player_elapsed_seconds(const Player *p);
double player_duration_seconds(const Player *p);

#endif
