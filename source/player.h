#ifndef PLAYER_H
#define PLAYER_H

#include <SDL2/SDL.h>
#include <stdbool.h>
#include "gfx.h"

typedef struct Player {
    bool active;
    bool paused;
    bool eof;
    bool failed;
    char error[256];

    /* FFmpeg internals kept as opaque pointers in the header. */
    void *fmt;      /* AVFormatContext* */
    void *vdec;     /* AVCodecContext* */
    void *adec;     /* AVCodecContext* */
    void *vframe;   /* AVFrame* */
    void *aframe;   /* AVFrame* */
    void *packet;   /* AVPacket* */
    void *sws;      /* SwsContext* */
    void *swr;      /* SwrContext* */

    int video_stream;
    int audio_stream;
    double video_time_base;
    double audio_time_base;

    GfxTexture *texture;
    unsigned char *video_buf;
    int video_buf_size;
    SDL_Renderer *renderer;
    int src_w;
    int src_h;

    /* Audio */
    unsigned int audio_device;
    int audio_sample_rate;
    int audio_channels;
    unsigned char *audio_buf;
    int audio_buf_size;

    /* Timing (ms) */
    double start_ms;
    double pause_started_ms;
    double current_pts_ms;
    double duration_ms;

    bool has_frame;
    char path[512];

    /* Debug */
    int decoded_video_frames;
    int decoded_audio_frames;
    char video_debug[128];
} Player;

int  player_open(Player *p, SDL_Renderer *renderer, const char *path);
void player_close(Player *p);
void player_toggle_pause(Player *p);
void player_seek(Player *p, double seconds_delta); /* relative seek */
void player_seek_to(Player *p, double seconds);     /* absolute seek */
int  player_update(Player *p); /* 1 = finished/should stop, 0 = keep going */
void player_render(Player *p, SDL_Renderer *renderer, SDL_Rect dst);

double player_elapsed_seconds(const Player *p);
double player_duration_seconds(const Player *p);

#endif
