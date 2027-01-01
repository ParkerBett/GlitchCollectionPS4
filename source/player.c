#include "player.h"
#include "gfx.h"
#include "diag.h"

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>

/*
 * PS4 SDL 2.0.9 bug: SDL_CondWait loses track of the mutex owner, after which
 * SDL never unlocks it and playback hangs. Use pthreads for locking instead.
 */
static pthread_mutex_t *lock_create(void) {
    pthread_mutex_t *m = malloc(sizeof(*m));
    if (m && pthread_mutex_init(m, NULL) != 0) { free(m); m = NULL; }
    return m;
}
static pthread_cond_t *cond_create(void) {
    pthread_cond_t *c = malloc(sizeof(*c));
    if (c && pthread_cond_init(c, NULL) != 0) { free(c); c = NULL; }
    return c;
}
#define SDL_mutex            pthread_mutex_t
#define SDL_cond             pthread_cond_t
#define SDL_CreateMutex()    lock_create()
#define SDL_CreateCond()     cond_create()
#define SDL_LockMutex(m)     pthread_mutex_lock(m)
#define SDL_UnlockMutex(m)   pthread_mutex_unlock(m)
#define SDL_CondWait(c, m)   pthread_cond_wait(c, m)
#define SDL_CondBroadcast(c) pthread_cond_broadcast(c)
#define SDL_DestroyMutex(m)  do { pthread_mutex_destroy(m); free(m); } while (0)
#define SDL_DestroyCond(c)   do { pthread_cond_destroy(c); free(c); } while (0)

/*
 * FFmpeg player.
 *
 *   demux thread  -> packet queues
 *   audio thread  -> decode, resample, SDL audio queue (the master clock)
 *   video thread  -> decode, convert to RGBA, small frame ring
 *   main thread   -> picks the frame that is due and uploads it (all GL calls)
 *
 * SDL's thread primitives are used throughout. Seeking stops the workers,
 * repositions the file and starts them again.
 */

#define VIDEO_DECODE_THREADS 6
#define FRAME_SLOTS          4
#define PKT_CAPACITY         4096
#define QUEUE_SOFT_BYTES     (32 * 1024 * 1024)
#define QUEUE_HARD_BYTES     (96 * 1024 * 1024)
#define AUDIO_TARGET_MS      500
#define LATE_MS              50.0
#define MAX_UNSHOWN_MS       250
#define RESYNC_MS            1000.0
#define THREAD_STACK         (2 * 1024 * 1024)

typedef struct {
    AVPacket *items[PKT_CAPACITY];
    int head, count;
} PacketQueue;

typedef struct {
    uint8_t *data;
    int capacity, width, height;
    double pts_ms;
} FrameSlot;

struct PlayerImpl {
    AVFormatContext *fmt;
    AVCodecContext *vdec, *adec;
    SwrContext *swr;
    struct SwsContext *sws;
    int video_stream, audio_stream;
    double origin_ms;          /* container start time */
    double skip_until_ms;      /* seek target; set while workers are stopped */

    SDL_mutex *lock;
    SDL_cond *cond;            /* broadcast on every state change */
    SDL_Thread *demux_thread, *video_thread, *audio_thread;

    /* Everything below is guarded by lock. */
    bool quit, demux_eof, video_done, audio_done;
    PacketQueue vq, aq;
    int queued_bytes;
    FrameSlot slots[FRAME_SLOTS];
    int slot_head, slot_count;

    SDL_AudioDeviceID audio_device;
    int out_rate, out_channels;
    double audio_end_ms;       /* timestamp at the end of the queued audio */
    bool audio_clocked;

    bool paused;
    bool started;              /* first frame is ready, clocks are running */
    bool need_preview;         /* show one frame even while paused */
    double wall_base_ms;       /* media time at wall_ticks */
    Uint32 wall_ticks;

    /* Textures are alternated so an upload never waits on the shown frame. */
    GfxTexture *textures[2];
    int next_texture;

    /* Statistics since the last report. */
    Uint64 decode_ticks, convert_ticks, upload_ticks;
    int decoded, converted, shown, dropped;
    Uint32 report_ticks;
};

static double ticks_to_ms(Uint64 t) {
    return (double)t * 1000.0 / (double)SDL_GetPerformanceFrequency();
}

static void set_error(Player *p, const char *msg) {
    snprintf(p->error, sizeof(p->error), "%s", msg ? msg : "Unknown error");
    p->failed = true;
    printf("[PLAYER] %s\n", p->error);
}

/* ---- packet queues (caller holds the lock) ---- */

static void queue_push(struct PlayerImpl *s, PacketQueue *q, AVPacket *pkt) {
    q->items[(q->head + q->count) % PKT_CAPACITY] = pkt;
    q->count++;
    s->queued_bytes += pkt->size;
}

static AVPacket *queue_pop(struct PlayerImpl *s, PacketQueue *q) {
    if (!q->count) return NULL;
    AVPacket *pkt = q->items[q->head];
    q->head = (q->head + 1) % PKT_CAPACITY;
    q->count--;
    s->queued_bytes -= pkt->size;
    return pkt;
}

static void queue_clear(struct PlayerImpl *s, PacketQueue *q) {
    AVPacket *pkt;
    while ((pkt = queue_pop(s, q)) != NULL) av_packet_free(&pkt);
}

static double stream_ms(const struct PlayerImpl *s, int stream, int64_t ts) {
    return (double)ts * av_q2d(s->fmt->streams[stream]->time_base) * 1000.0 - s->origin_ms;
}

/* ---- clock (caller holds the lock) ---- */

static double clock_ms(struct PlayerImpl *s) {
    if (!s->started) return s->wall_base_ms;
    const Uint32 now = SDL_GetTicks();
    if (s->audio_device && s->audio_clocked) {
        const Uint32 queued = SDL_GetQueuedAudioSize(s->audio_device);
        if (!s->audio_done || queued > 0) {
            const double bytes_per_ms = s->out_rate * s->out_channels * 2 / 1000.0;
            const double t = s->audio_end_ms - queued / bytes_per_ms;
            /* Remember it so the wall clock can take over when audio ends. */
            s->wall_base_ms = t;
            s->wall_ticks = now;
            return t;
        }
    }
    if (s->paused) return s->wall_base_ms;
    return s->wall_base_ms + (double)(now - s->wall_ticks);
}

/* ---- demux ---- */

static bool demux_must_wait(const struct PlayerImpl *s) {
    if (s->vq.count >= PKT_CAPACITY || s->aq.count >= PKT_CAPACITY) return true;
    if (s->queued_bytes >= QUEUE_HARD_BYTES) return true;
    /* Never stall on the soft limit while the audio decoder is starved. */
    return s->queued_bytes >= QUEUE_SOFT_BYTES && !(s->adec && s->aq.count == 0);
}

static int demux_main(void *arg) {
    struct PlayerImpl *s = arg;
    for (;;) {
        SDL_LockMutex(s->lock);
        diag_stage(DIAG_DEMUX, "waiting: queues full");
        while (!s->quit && demux_must_wait(s)) SDL_CondWait(s->cond, s->lock);
        const bool quit = s->quit;
        SDL_UnlockMutex(s->lock);
        if (quit) break;

        diag_stage(DIAG_DEMUX, "reading file");
        AVPacket *pkt = av_packet_alloc();
        const int ret = pkt ? av_read_frame(s->fmt, pkt) : AVERROR(ENOMEM);

        SDL_LockMutex(s->lock);
        if (ret < 0) {
            if (ret != AVERROR_EOF) printf("[PLAYER] Read stopped: %d\n", ret);
            s->demux_eof = true;
            av_packet_free(&pkt);
        } else if (pkt->stream_index == s->video_stream) {
            queue_push(s, &s->vq, pkt);
        } else if (s->adec && pkt->stream_index == s->audio_stream) {
            queue_push(s, &s->aq, pkt);
        } else {
            av_packet_free(&pkt);
        }
        SDL_CondBroadcast(s->cond);
        SDL_UnlockMutex(s->lock);
        if (ret < 0) break;
    }
    return 0;
}

/* Blocks for a packet. Returns NULL at end of stream or on quit. */
static AVPacket *next_packet(struct PlayerImpl *s, PacketQueue *q) {
    SDL_LockMutex(s->lock);
    while (!s->quit && !q->count && !s->demux_eof) SDL_CondWait(s->cond, s->lock);
    AVPacket *pkt = s->quit ? NULL : queue_pop(s, q);
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
    return pkt;
}

static bool should_quit(struct PlayerImpl *s) {
    SDL_LockMutex(s->lock);
    const bool quit = s->quit;
    SDL_UnlockMutex(s->lock);
    return quit;
}

/* ---- audio ---- */

static void queue_audio(struct PlayerImpl *s, AVFrame *frame, uint8_t **buf, int *capacity) {
    const int samples = (int)av_rescale_rnd(
        swr_get_delay(s->swr, frame->sample_rate) + frame->nb_samples,
        s->out_rate, frame->sample_rate, AV_ROUND_UP) + 32;
    const int needed = samples * s->out_channels * 2;
    if (needed > *capacity) {
        uint8_t *grown = av_realloc(*buf, (size_t)needed);
        if (!grown) return;
        *buf = grown;
        *capacity = needed;
    }
    uint8_t *out[1] = { *buf };
    const int got = swr_convert(s->swr, out, samples,
                                (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (got <= 0) return;

    SDL_LockMutex(s->lock);
    const double duration = got * 1000.0 / s->out_rate;
    const int64_t ts = frame->best_effort_timestamp;
    SDL_QueueAudio(s->audio_device, *buf, (Uint32)(got * s->out_channels * 2));
    s->audio_end_ms = ts != AV_NOPTS_VALUE
        ? stream_ms(s, s->audio_stream, ts) + frame->nb_samples * 1000.0 / frame->sample_rate
        : s->audio_end_ms + duration;
    s->audio_clocked = true;
    SDL_UnlockMutex(s->lock);
}

static int audio_main(void *arg) {
    struct PlayerImpl *s = arg;
    AVFrame *frame = av_frame_alloc();
    uint8_t *buf = NULL;
    int capacity = 0;
    const Uint32 target = (Uint32)(s->out_rate * s->out_channels * 2) / 1000 * AUDIO_TARGET_MS;

    while (frame && !should_quit(s)) {
        if (SDL_GetQueuedAudioSize(s->audio_device) >= target) {
            diag_stage(DIAG_AUDIO, "waiting: audio queue full");
            SDL_Delay(5);
            continue;
        }
        diag_stage(DIAG_AUDIO, "waiting: packet");
        AVPacket *pkt = next_packet(s, &s->aq);
        diag_stage(DIAG_AUDIO, "decoding");
        if (!pkt && should_quit(s)) break;
        const bool flushing = pkt == NULL;
        int sent;
        do {
            sent = avcodec_send_packet(s->adec, pkt);
            while (avcodec_receive_frame(s->adec, frame) == 0) {
                const int64_t ts = frame->best_effort_timestamp;
                if (ts == AV_NOPTS_VALUE || stream_ms(s, s->audio_stream, ts) +
                        frame->nb_samples * 1000.0 / frame->sample_rate > s->skip_until_ms)
                    queue_audio(s, frame, &buf, &capacity);
                av_frame_unref(frame);
            }
        } while (sent == AVERROR(EAGAIN) && !should_quit(s));
        av_packet_free(&pkt);
        if (flushing) break;
    }

    SDL_LockMutex(s->lock);
    s->audio_done = true;
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
    av_free(buf);
    av_frame_free(&frame);
    return 0;
}

/* ---- video ---- */

/*
 * If decoding has fallen far behind, jump to the newest queued keyframe that is
 * already due. Arbitrary compressed packets cannot be skipped safely.
 */
static void resync_to_keyframe(struct PlayerImpl *s) {
    bool flush = false;
    SDL_LockMutex(s->lock);
    if (s->started && s->vq.count > 1) {
        const double now = clock_ms(s);
        const AVPacket *front = s->vq.items[s->vq.head];
        if (front->dts != AV_NOPTS_VALUE &&
            stream_ms(s, s->video_stream, front->dts) < now - RESYNC_MS) {
            int target = 0;
            for (int i = 1; i < s->vq.count; i++) {
                const AVPacket *pkt = s->vq.items[(s->vq.head + i) % PKT_CAPACITY];
                if ((pkt->flags & AV_PKT_FLAG_KEY) && pkt->pts != AV_NOPTS_VALUE &&
                    stream_ms(s, s->video_stream, pkt->pts) <= now) target = i;
            }
            for (int i = 0; i < target; i++) {
                AVPacket *pkt = queue_pop(s, &s->vq);
                av_packet_free(&pkt);
                s->dropped++;
            }
            flush = target > 0;
        }
    }
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
    if (flush) avcodec_flush_buffers(s->vdec);
}

static void deliver_frame(struct PlayerImpl *s, AVFrame *frame, double pts_ms, Uint32 *last) {
    SDL_LockMutex(s->lock);
    s->decoded++;
    /* Skip conversion of late frames, but keep the picture moving. */
    if (s->started && pts_ms < clock_ms(s) - LATE_MS &&
        SDL_GetTicks() - *last < MAX_UNSHOWN_MS) {
        s->dropped++;
        SDL_UnlockMutex(s->lock);
        return;
    }
    diag_stage(DIAG_VIDEO, "waiting: frame slot");
    while (!s->quit && s->slot_count == FRAME_SLOTS) SDL_CondWait(s->cond, s->lock);
    if (s->quit) {
        SDL_UnlockMutex(s->lock);
        return;
    }
    /* Only this thread writes the tail slot, so convert without the lock. */
    FrameSlot *slot = &s->slots[(s->slot_head + s->slot_count) % FRAME_SLOTS];
    SDL_UnlockMutex(s->lock);

    diag_stage(DIAG_VIDEO, "converting");
    const Uint64 begin = SDL_GetPerformanceCounter();
    const int stride = frame->width * 4;
    const int needed = stride * frame->height + 64;
    if (needed > slot->capacity) {
        av_free(slot->data);
        slot->data = av_malloc((size_t)needed);
        slot->capacity = slot->data ? needed : 0;
        if (!slot->data) return;
    }
    s->sws = sws_getCachedContext(s->sws, frame->width, frame->height,
                                  (enum AVPixelFormat)frame->format,
                                  frame->width, frame->height, AV_PIX_FMT_RGBA,
                                  SWS_FAST_BILINEAR, NULL, NULL, NULL);
    if (!s->sws) return;
    uint8_t *dst[4] = { slot->data, NULL, NULL, NULL };
    int lines[4] = { stride, 0, 0, 0 };
    sws_scale(s->sws, (const uint8_t *const *)frame->data, frame->linesize,
              0, frame->height, dst, lines);

    SDL_LockMutex(s->lock);
    slot->width = frame->width;
    slot->height = frame->height;
    slot->pts_ms = pts_ms;
    s->slot_count++;
    s->converted++;
    s->convert_ticks += SDL_GetPerformanceCounter() - begin;
    *last = SDL_GetTicks();
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
}

static int video_main(void *arg) {
    struct PlayerImpl *s = arg;
    AVFrame *frame = av_frame_alloc();
    Uint32 last_delivered = SDL_GetTicks();
    double last_pts = 0.0;

    while (frame && !should_quit(s)) {
        resync_to_keyframe(s);
        diag_stage(DIAG_VIDEO, "waiting: packet");
        AVPacket *pkt = next_packet(s, &s->vq);
        if (!pkt && should_quit(s)) break;
        const bool flushing = pkt == NULL;
        int sent;
        /* A packet stays pending until the decoder accepts it. */
        do {
            diag_stage(DIAG_VIDEO, "decoding");
            Uint64 begin = SDL_GetPerformanceCounter();
            sent = avcodec_send_packet(s->vdec, pkt);
            Uint64 spent = SDL_GetPerformanceCounter() - begin;
            for (;;) {
                begin = SDL_GetPerformanceCounter();
                const int got = avcodec_receive_frame(s->vdec, frame);
                spent += SDL_GetPerformanceCounter() - begin;
                if (got < 0) break;
                const int64_t ts = frame->best_effort_timestamp;
                last_pts = ts != AV_NOPTS_VALUE ? stream_ms(s, s->video_stream, ts)
                                                : last_pts + 1000.0 / 30.0;
                /* After a seek, decode from the keyframe but show from the target. */
                if (last_pts >= s->skip_until_ms - 20.0)
                    deliver_frame(s, frame, last_pts, &last_delivered);
                av_frame_unref(frame);
            }
            SDL_LockMutex(s->lock);
            s->decode_ticks += spent;
            SDL_UnlockMutex(s->lock);
        } while (sent == AVERROR(EAGAIN) && !should_quit(s));
        if (sent < 0 && sent != AVERROR_EOF && sent != AVERROR(EAGAIN))
            printf("[PLAYER] Video packet rejected: %d\n", sent);
        av_packet_free(&pkt);
        if (flushing) break;
    }

    SDL_LockMutex(s->lock);
    s->video_done = true;
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
    av_frame_free(&frame);
    return 0;
}

/* ---- worker control ---- */

static void stop_workers(struct PlayerImpl *s) {
    SDL_LockMutex(s->lock);
    s->quit = true;
    SDL_CondBroadcast(s->cond);
    SDL_UnlockMutex(s->lock);
    if (s->demux_thread) SDL_WaitThread(s->demux_thread, NULL);
    if (s->video_thread) SDL_WaitThread(s->video_thread, NULL);
    if (s->audio_thread) SDL_WaitThread(s->audio_thread, NULL);
    s->demux_thread = s->video_thread = s->audio_thread = NULL;
}

/* Workers must be stopped. Playback resumes at media time position_ms. */
static bool start_workers(struct PlayerImpl *s, double position_ms) {
    queue_clear(s, &s->vq);
    queue_clear(s, &s->aq);
    s->slot_head = s->slot_count = 0;
    s->quit = s->demux_eof = s->video_done = false;
    s->audio_done = s->adec == NULL;
    s->audio_clocked = s->started = false;
    s->need_preview = true;
    s->audio_end_ms = s->wall_base_ms = s->skip_until_ms = position_ms;
    if (s->audio_device) {
        SDL_PauseAudioDevice(s->audio_device, 1);
        SDL_ClearQueuedAudio(s->audio_device);
    }
    s->demux_thread = SDL_CreateThreadWithStackSize(demux_main, "demux", THREAD_STACK, s);
    s->video_thread = SDL_CreateThreadWithStackSize(video_main, "video", THREAD_STACK, s);
    if (s->adec)
        s->audio_thread = SDL_CreateThreadWithStackSize(audio_main, "audio", THREAD_STACK, s);
    if (s->demux_thread && s->video_thread && (!s->adec || s->audio_thread)) return true;
    stop_workers(s);
    return false;
}

/* ---- opening and closing ---- */

static AVCodecContext *open_decoder(AVFormatContext *fmt, int stream, int threads) {
    const AVStream *st = fmt->streams[stream];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) return NULL;
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    if (!ctx) return NULL;
    if (avcodec_parameters_to_context(ctx, st->codecpar) < 0) {
        avcodec_free_context(&ctx);
        return NULL;
    }
    ctx->thread_count = threads;
    if (ctx->codec_id == AV_CODEC_ID_AV1 && ctx->priv_data) {
        /* The bundled wrapper uses max(framethreads, tilethreads) workers. */
        av_opt_set_int(ctx->priv_data, "framethreads", threads, 0);
        av_opt_set_int(ctx->priv_data, "tilethreads", 1, 0);
        av_opt_set_int(ctx->priv_data, "filmgrain", 0, 0);
    }
    if (avcodec_open2(ctx, codec, NULL) < 0) avcodec_free_context(&ctx);
    return ctx;
}

static void open_audio(struct PlayerImpl *s) {
    s->audio_stream = av_find_best_stream(s->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0);
    if (s->audio_stream < 0) return;
    s->adec = open_decoder(s->fmt, s->audio_stream, 1);
    if (!s->adec) return;

    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = s->adec->sample_rate > 0 ? s->adec->sample_rate : 48000;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    s->audio_device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (s->audio_device) {
        s->out_rate = have.freq;
        s->out_channels = have.channels;
        const int64_t in_layout = s->adec->channel_layout
            ? (int64_t)s->adec->channel_layout
            : av_get_default_channel_layout(s->adec->channels > 0 ? s->adec->channels : 2);
        s->swr = swr_alloc_set_opts(NULL,
            av_get_default_channel_layout(s->out_channels), AV_SAMPLE_FMT_S16, s->out_rate,
            in_layout, s->adec->sample_fmt, s->adec->sample_rate, 0, NULL);
        if (s->swr && swr_init(s->swr) >= 0) return;
        SDL_CloseAudioDevice(s->audio_device);
        s->audio_device = 0;
    }
    printf("[PLAYER] Audio unavailable: %s (continuing without audio)\n", SDL_GetError());
    swr_free(&s->swr);
    avcodec_free_context(&s->adec);
}

int player_open(Player *p, SDL_Renderer *renderer, const char *path) {
    memset(p, 0, sizeof(*p));
    p->renderer = renderer;
    av_log_set_level(AV_LOG_WARNING);

    struct PlayerImpl *s = calloc(1, sizeof(*s));
    if (!s) { set_error(p, "Out of memory"); return -1; }
    p->impl = s;
    s->lock = SDL_CreateMutex();
    s->cond = SDL_CreateCond();

    const char *error = NULL;
    if (!s->lock || !s->cond) error = "Could not create player synchronisation";
    else if (avformat_open_input(&s->fmt, path, NULL, NULL) < 0) error = "Could not open video file";
    else if (avformat_find_stream_info(s->fmt, NULL) < 0) error = "Could not read stream info";
    else if ((s->video_stream = av_find_best_stream(s->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0)) < 0 ||
             !(s->vdec = open_decoder(s->fmt, s->video_stream, VIDEO_DECODE_THREADS)))
        error = "No supported video stream found";

    if (!error) {
        if (s->fmt->duration > 0) p->duration_ms = s->fmt->duration / (AV_TIME_BASE / 1000.0);
        if (s->fmt->start_time != AV_NOPTS_VALUE) s->origin_ms = s->fmt->start_time / (AV_TIME_BASE / 1000.0);
        open_audio(s);
        s->report_ticks = SDL_GetTicks();
        if (!start_workers(s, 0.0)) error = "Could not start playback threads";
    }
    if (error) {
        player_close(p);
        set_error(p, error);
        return -1;
    }
    p->active = true;
    snprintf(p->video_debug, sizeof(p->video_debug), "no frame yet");
    printf("[PLAYER] Opened: %s (%dx%d, %.2fs, %d decode threads)\n", path,
           s->vdec->width, s->vdec->height, p->duration_ms / 1000.0, VIDEO_DECODE_THREADS);
    return 0;
}

void player_close(Player *p) {
    if (!p) return;
    struct PlayerImpl *s = p->impl;
    if (s) {
        if (s->lock && s->cond) stop_workers(s);
        queue_clear(s, &s->vq);
        queue_clear(s, &s->aq);
        if (s->audio_device) SDL_CloseAudioDevice(s->audio_device);
        for (int i = 0; i < FRAME_SLOTS; i++) av_free(s->slots[i].data);
        for (int i = 0; i < 2; i++) gfx_texture_destroy(s->textures[i]);
        sws_freeContext(s->sws);
        swr_free(&s->swr);
        avcodec_free_context(&s->vdec);
        avcodec_free_context(&s->adec);
        avformat_close_input(&s->fmt);
        if (s->cond) SDL_DestroyCond(s->cond);
        if (s->lock) SDL_DestroyMutex(s->lock);
        free(s);
    }
    p->impl = NULL;
    p->texture = NULL;
    p->has_frame = false;
    p->active = false;
}

/* ---- controls (main thread) ---- */

void player_toggle_pause(Player *p) {
    if (!p || !p->active || p->eof) return;
    struct PlayerImpl *s = p->impl;
    SDL_LockMutex(s->lock);
    s->wall_base_ms = clock_ms(s); /* freeze or resume from here */
    p->paused = s->paused = !p->paused;
    s->wall_ticks = SDL_GetTicks();
    if (s->audio_device && s->started) SDL_PauseAudioDevice(s->audio_device, p->paused);
    SDL_UnlockMutex(s->lock);
}

void player_seek_to(Player *p, double seconds) {
    if (!p || !p->active) return;
    struct PlayerImpl *s = p->impl;
    if (seconds < 0) seconds = 0;
    if (p->duration_ms > 0 && seconds > p->duration_ms / 1000.0) seconds = p->duration_ms / 1000.0;

    stop_workers(s);
    const int64_t ts = (int64_t)((seconds * 1000.0 + s->origin_ms) * (AV_TIME_BASE / 1000.0));
    if (av_seek_frame(s->fmt, -1, ts, AVSEEK_FLAG_BACKWARD) < 0) {
        printf("[PLAYER] Seek failed to %.2fs\n", seconds);
    }
    avcodec_flush_buffers(s->vdec);
    if (s->adec) avcodec_flush_buffers(s->adec);
    if (s->swr) swr_init(s->swr);
    p->eof = false;
    if (!start_workers(s, seconds * 1000.0)) set_error(p, "Could not restart playback threads");
}

/* Only records the target: player_update seeks once the presses stop. */
void player_seek(Player *p, double seconds_delta) {
    if (!p || !p->active || p->eof) return;
    double target = player_elapsed_seconds(p) + seconds_delta;
    const double last = p->duration_ms / 1000.0 - 3.0; /* leave something to play */
    if (last > 0 && target > last) target = last;
    if (target < 0) target = 0;
    p->seek_target = target;
    p->seek_requested = SDL_GetTicks();
    p->seek_pending = true;
    p->eof = false;
}

double player_elapsed_seconds(const Player *p) {
    if (!p || !p->active) return 0.0;
    if (p->seek_pending) return p->seek_target;
    struct PlayerImpl *s = p->impl;
    SDL_LockMutex(s->lock);
    double t = clock_ms(s);
    SDL_UnlockMutex(s->lock);
    if (p->duration_ms > 0 && t > p->duration_ms) t = p->duration_ms;
    return t > 0.0 ? t / 1000.0 : 0.0;
}

double player_duration_seconds(const Player *p) {
    return p ? p->duration_ms / 1000.0 : 0.0;
}

static void report_stats(struct PlayerImpl *s) {
    const Uint32 elapsed = SDL_GetTicks() - s->report_ticks;
    if (elapsed < 2000) return;
    const Uint32 queued = s->audio_device ? SDL_GetQueuedAudioSize(s->audio_device) : 0;
    printf("[PERF] shown %.1f fps, decoded %.1f fps, dropped %d | ms/frame: "
           "decode-wait %.1f, convert %.1f, upload %.1f | audio queued %.0f ms\n",
           s->shown * 1000.0 / elapsed, s->decoded * 1000.0 / elapsed, s->dropped,
           s->decoded ? ticks_to_ms(s->decode_ticks) / s->decoded : 0.0,
           s->converted ? ticks_to_ms(s->convert_ticks) / s->converted : 0.0,
           s->shown ? ticks_to_ms(s->upload_ticks) / s->shown : 0.0,
           s->audio_device ? queued * 1000.0 / (s->out_rate * s->out_channels * 2) : 0.0);
    s->decode_ticks = s->convert_ticks = s->upload_ticks = 0;
    s->decoded = s->converted = s->shown = s->dropped = 0;
    s->report_ticks = SDL_GetTicks();
}

static void upload_frame(Player *p, struct PlayerImpl *s, const FrameSlot *slot) {
    GfxTexture **tex = &s->textures[s->next_texture];
    if (*tex && ((*tex)->width != slot->width || (*tex)->height != slot->height)) {
        if (p->texture == *tex) p->texture = NULL;
        gfx_texture_destroy(*tex);
        *tex = NULL;
    }
    if (!*tex) *tex = gfx_texture_create_streaming(p->renderer, slot->width, slot->height);
    const Uint64 begin = SDL_GetPerformanceCounter();
    if (!*tex || !gfx_texture_update_rgba(*tex, slot->data, slot->width * 4)) {
        snprintf(p->video_debug, sizeof(p->video_debug), "GPU texture upload failed");
        return;
    }
    s->upload_ticks += SDL_GetPerformanceCounter() - begin;
    p->texture = *tex;
    p->src_w = slot->width;
    p->src_h = slot->height;
    p->has_frame = true;
    s->next_texture ^= 1;
    s->shown++;
}

int player_update(Player *p) {
    if (!p || !p->active || p->failed || p->eof) return 1;
    if (p->seek_pending) {
        if (SDL_GetTicks() - p->seek_requested < 300) return 0;
        p->seek_pending = false;
        player_seek_to(p, p->seek_target);
        if (p->failed) return 1;
    }
    struct PlayerImpl *s = p->impl;
    FrameSlot *due = NULL;

    SDL_LockMutex(s->lock);
    p->decoded_video_frames = s->decoded;
    p->decoded_audio_frames = s->audio_clocked ? 1 : 0;

    /* Start audio and video together once a picture is ready. */
    if (!s->started && (s->slot_count > 0 || s->video_done)) {
        s->started = true;
        s->wall_ticks = SDL_GetTicks();
        if (s->audio_device && !p->paused) SDL_PauseAudioDevice(s->audio_device, 0);
    }
    if (s->started && (!p->paused || s->need_preview)) {
        const double now = clock_ms(s);
        while (!s->need_preview && s->slot_count > 1 &&
               s->slots[(s->slot_head + 1) % FRAME_SLOTS].pts_ms <= now) {
            s->slot_head = (s->slot_head + 1) % FRAME_SLOTS;
            s->slot_count--;
            s->dropped++;
        }
        if (s->slot_count > 0 && (s->need_preview || s->slots[s->slot_head].pts_ms <= now + 5.0))
            due = &s->slots[s->slot_head];
        SDL_CondBroadcast(s->cond);
    }
    SDL_UnlockMutex(s->lock);

    if (due) {
        /* The producer cannot touch the head slot until it is released. */
        diag_stage(DIAG_MAIN, "texture upload");
        upload_frame(p, s, due);
        diag_stage(DIAG_MAIN, "player update");
        SDL_LockMutex(s->lock);
        s->slot_head = (s->slot_head + 1) % FRAME_SLOTS;
        s->slot_count--;
        s->need_preview = false;
        SDL_CondBroadcast(s->cond);
        SDL_UnlockMutex(s->lock);
    }

    SDL_LockMutex(s->lock);
    if (!p->paused) report_stats(s);
    /* The second test covers an audio queue that never quite drains. */
    const bool finished = s->demux_eof &&
        ((s->video_done && s->audio_done && !s->slot_count &&
          (!s->audio_device || SDL_GetQueuedAudioSize(s->audio_device) == 0)) ||
         (p->duration_ms > 0 && clock_ms(s) > p->duration_ms + 1000.0));
    SDL_UnlockMutex(s->lock);
    if (finished && !p->eof) {
        /* Freeze on the last frame and silence audio during the return delay. */
        SDL_LockMutex(s->lock);
        s->wall_base_ms = clock_ms(s);
        s->wall_ticks = SDL_GetTicks();
        s->paused = true;
        if (s->audio_device) SDL_PauseAudioDevice(s->audio_device, 1);
        SDL_UnlockMutex(s->lock);
        p->paused = true;
        p->eof = true;
        p->eof_ticks = SDL_GetTicks();
    }
    return finished;
}

void player_render(Player *p, SDL_Renderer *renderer, SDL_Rect dst) {
    if (!p || !p->texture || !p->has_frame) return;

    /* Letterbox to preserve aspect ratio. */
    float src_aspect = (p->src_h > 0) ? (float)p->src_w / (float)p->src_h : (16.0f / 9.0f);
    float dst_aspect = (dst.h > 0) ? (float)dst.w / (float)dst.h : src_aspect;

    SDL_Rect out = dst;
    if (src_aspect > dst_aspect) {
        out.h = (int)((float)dst.w / src_aspect);
        out.y = dst.y + (dst.h - out.h) / 2;
    } else {
        out.w = (int)((float)dst.h * src_aspect);
        out.x = dst.x + (dst.w - out.w) / 2;
    }
    gfx_texture_draw(renderer, p->texture, out);
}
