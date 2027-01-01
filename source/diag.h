#ifndef DIAG_H
#define DIAG_H

/* Hang diagnosis: each thread notes what it is doing; a watchdog prints it. */
enum { DIAG_MAIN, DIAG_DEMUX, DIAG_VIDEO, DIAG_AUDIO, DIAG_THREADS };

void diag_start(void);
void diag_stage(int thread, const char *stage); /* stage must be a literal */
void diag_heartbeat(void);                      /* once per main loop */

#endif
