#include "diag.h"

#include <SDL2/SDL.h>
#include <stdio.h>

static const char *volatile s_stage[DIAG_THREADS] = { "start", "-", "-", "-" };
static volatile unsigned s_beat;

void diag_stage(int thread, const char *stage) { s_stage[thread] = stage; }
void diag_heartbeat(void) { s_beat++; }

static int watchdog(void *arg) {
    (void)arg;
    unsigned last = 0;
    int stalled = 0;
    for (;;) {
        SDL_Delay(1000);
        const unsigned beat = s_beat;
        stalled = beat == last ? stalled + 1 : 0;
        last = beat;
        /* Report after 3 s, then every 5 s while still stuck. */
        if (stalled >= 3 && (stalled - 3) % 5 == 0) {
            printf("[HANG] %d s | main: %s | demux: %s | video: %s | audio: %s\n",
                   stalled, s_stage[DIAG_MAIN], s_stage[DIAG_DEMUX],
                   s_stage[DIAG_VIDEO], s_stage[DIAG_AUDIO]);
        }
    }
    return 0;
}

void diag_start(void) {
    SDL_Thread *t = SDL_CreateThread(watchdog, "watchdog", NULL);
    if (t) SDL_DetachThread(t);
}
