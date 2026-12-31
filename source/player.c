#include "player.h"

#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>

/*
 * FFmpeg-based player (PS4 OpenOrbis + SDL2).
 * - Demux/decode MP4 (H.264/AAC typical)
 * - Video -> RGBA SDL_Texture (swscale)
 * - Audio -> S16 stereo queued to SDL audio (swresample)
 * - PTS-paced video, simple keyframe seeking (like 3DS version)
 */

static double now_ms(void) {
#if SDL_VERSION_ATLEAST(2, 0, 18)
    return (double)SDL_GetTicks64();
#else
    return (double)SDL_GetTicks();
#endif
}

static void set_error(Player *p, const char *msg) {
    if (!p) return;
    snprintf(p->error, sizeof(p->error), "%s", msg ? msg : "Unknown error");
    p->failed = true;
    printf("[PLAYER] %s\n", p->error);
}

static void clear_queue(Player *p) {
    if (p->audio_device) {
        SDL_ClearQueuedAudio(p->audio_device);
    }
}

static void close_audio(Player *p) {
    if (p->audio_device) {
        SDL_ClearQueuedAudio(p->audio_device);
        SDL_CloseAudioDevice(p->audio_device);
        p->audio_device = 0;
    }
    if (p->audio_buf) {
        av_free(p->audio_buf);
        p->audio_buf = NULL;
        p->audio_buf_size = 0;
    }
}

static int open_codec_context(AVFormatContext *fmt, enum AVMediaType type, int *out_stream_index, AVCodecContext **out_dec) {
    int idx = av_find_best_stream(fmt, type, -1, -1, NULL, 0);
    if (idx < 0) return idx;

    AVStream *st = fmt->streams[idx];
    const AVCodec *dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return AVERROR_DECODER_NOT_FOUND;

    AVCodecContext *ctx = avcodec_alloc_context3(dec);
    if (!ctx) return AVERROR(ENOMEM);

    int ret = avcodec_parameters_to_context(ctx, st->codecpar);
    if (ret < 0) { avcodec_free_context(&ctx); return ret; }

    /*
     * PS4 has a much tighter memory budget than a desktop.  FFmpeg's
     * automatic thread count can make dav1d retain too many reference and
     * output frames, causing an allocation failure after only a few frames.
     * Keep the decoder pool deliberately small instead of using every CPU
     * reported by the platform.
     */
    ctx->thread_count = 2;
    ctx->thread_type = FF_THREAD_FRAME;

    /*
     * The bundled dav1d wrapper exposes these options.  Explicit values keep
     * its internal worker pool bounded; disabling film grain also avoids a
     * costly per-pixel post-process on the PS4.
     */
    if (ctx->codec_id == AV_CODEC_ID_AV1 && ctx->priv_data) {
        av_opt_set_int(ctx->priv_data, "framethreads", 2, 0);
        av_opt_set_int(ctx->priv_data, "tilethreads", 1, 0);
        av_opt_set_int(ctx->priv_data, "filmgrain", 0, 0);
    }

    ret = avcodec_open2(ctx, dec, NULL);
    if (ret < 0) { avcodec_free_context(&ctx); return ret; }

    *out_stream_index = idx;
    *out_dec = ctx;
    return 0;
}

static void queue_audio_frame(Player *p, AVFrame *frame) {
    if (!p->audio_device || !p->swr) return;
    SwrContext *swr = (SwrContext *)p->swr;

    int dst_nb_samples = (int)av_rescale_rnd(
        swr_get_delay(swr, frame->sample_rate) + frame->nb_samples,
        p->audio_sample_rate, frame->sample_rate, AV_ROUND_UP);
    if (dst_nb_samples < 256) dst_nb_samples = 256;

    int dst_channels = p->audio_channels;
    int dst_buf_size = av_samples_get_buffer_size(NULL, dst_channels, dst_nb_samples, AV_SAMPLE_FMT_S16, 1);
    if (dst_buf_size < 0) return;

    if (dst_buf_size > p->audio_buf_size) {
        uint8_t *nb = (uint8_t *)av_realloc(p->audio_buf, (size_t)dst_buf_size);
        if (!nb) return;
        p->audio_buf = nb;
        p->audio_buf_size = dst_buf_size;
    }

    uint8_t *out[1] = { p->audio_buf };
    int converted = swr_convert(swr, out, dst_nb_samples,
                                (const uint8_t **)frame->extended_data, frame->nb_samples);
    if (converted <= 0) return;

    int out_size = av_samples_get_buffer_size(NULL, dst_channels, converted, AV_SAMPLE_FMT_S16, 1);
    if (out_size <= 0) return;

    /* Don't block the decode loop; cap queued audio to ~2 seconds. */
    Uint32 queued = SDL_GetQueuedAudioSize(p->audio_device);
    Uint32 max_queue = (Uint32)(p->audio_sample_rate * p->audio_channels * 2) * 2;
    if (queued > max_queue) {
        return; /* drop this chunk; video decode must keep progressing */
    }
    SDL_QueueAudio(p->audio_device, p->audio_buf, (Uint32)out_size);
}

static void present_video_frame(Player *p, AVFrame *frame) {
    AVCodecContext *vdec = (AVCodecContext *)p->vdec;
    static int logged = 0;
    if (!vdec || !frame) return;
    p->decoded_video_frames++;

    /* Recreate texture if frame size changes (or texture missing). */
    if (!p->texture || p->src_w != frame->width || p->src_h != frame->height) {
        if (p->texture) {
            SDL_DestroyTexture(p->texture);
            p->texture = NULL;
        }
        /* ABGR8888 matches swscale AV_PIX_FMT_RGBA byte order on little-endian. */
        p->texture = SDL_CreateTexture(p->renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STREAMING,
                                       frame->width, frame->height);
        if (!p->texture) {
            p->texture = SDL_CreateTexture(p->renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                           frame->width, frame->height);
        }
        if (!p->texture) {
            if (!logged) { printf("[PLAYER] SDL_CreateTexture(video) failed: %s\n", SDL_GetError()); logged = 1; }
            snprintf(p->video_debug, sizeof(p->video_debug), "create tex fail: %s", SDL_GetError());
            /* last resort: no persistent texture; will use surface upload path below */
        } else {
            p->src_w = frame->width;
            p->src_h = frame->height;
        }
        if (p->sws) { sws_freeContext((struct SwsContext *)p->sws); p->sws = NULL; }
    }

    if (!p->sws) {
        p->sws = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
                                frame->width, frame->height, AV_PIX_FMT_RGBA,
                                SWS_BILINEAR, NULL, NULL, NULL);
        if (!p->sws) {
            if (!logged) { printf("[PLAYER] sws_getContext failed\n"); logged = 1; }
            return;
        }
    }

    /* Primary path: lock + swscale directly into texture. */
    if (p->texture) {
        uint8_t *pixels = NULL;
        int pitch = 0;
        if (SDL_LockTexture(p->texture, NULL, (void **)&pixels, &pitch) == 0) {
            uint8_t *dst[4] = { pixels, NULL, NULL, NULL };
            int dst_lines[4] = { pitch, 0, 0, 0 };
            sws_scale((struct SwsContext *)p->sws, (const uint8_t *const *)frame->data, frame->linesize,
                      0, frame->height, dst, dst_lines);
            SDL_UnlockTexture(p->texture);
            p->has_frame = true;
            p->src_w = frame->width;
            p->src_h = frame->height;
            snprintf(p->video_debug, sizeof(p->video_debug), "lock ok %dx%d fmt=%d", frame->width, frame->height, (int)frame->format);
            return;
        }
        if (!logged) { printf("[PLAYER] SDL_LockTexture failed (%s), trying UpdateTexture\n", SDL_GetError()); logged = 1; }

        int bufsize = av_image_get_buffer_size(AV_PIX_FMT_RGBA, frame->width, frame->height, 1);
        if (bufsize >= 0) {
            uint8_t *rgb = (uint8_t *)av_malloc((size_t)bufsize);
            if (rgb) {
                uint8_t *dst[4] = { rgb, NULL, NULL, NULL };
                int dst_lines[4] = { frame->width * 4, 0, 0, 0 };
                sws_scale((struct SwsContext *)p->sws, (const uint8_t *const *)frame->data, frame->linesize,
                          0, frame->height, dst, dst_lines);
                if (SDL_UpdateTexture(p->texture, NULL, rgb, frame->width * 4) == 0) {
                    p->has_frame = true;
                    p->src_w = frame->width;
                    p->src_h = frame->height;
                    snprintf(p->video_debug, sizeof(p->video_debug), "update ok %dx%d fmt=%d", frame->width, frame->height, (int)frame->format);
                    av_free(rgb);
                    return;
                }
                printf("[PLAYER] SDL_UpdateTexture failed: %s\n", SDL_GetError());
                snprintf(p->video_debug, sizeof(p->video_debug), "update fail: %s", SDL_GetError());
                av_free(rgb);
            }
        }
    }

    /* Last resort: convert to RGBA surface then create/replace texture from surface (slower, but compatible). */
    {
        SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, frame->width, frame->height, 32, SDL_PIXELFORMAT_RGBA32);
        if (!surf) return;
        uint8_t *dst[4] = { (uint8_t *)surf->pixels, NULL, NULL, NULL };
        int dst_lines[4] = { surf->pitch, 0, 0, 0 };
        sws_scale((struct SwsContext *)p->sws, (const uint8_t *const *)frame->data, frame->linesize,
                  0, frame->height, dst, dst_lines);
        SDL_Texture *nt = SDL_CreateTextureFromSurface(p->renderer, surf);
        SDL_FreeSurface(surf);
        if (!nt) {
            if (!logged) { printf("[PLAYER] SDL_CreateTextureFromSurface failed: %s\n", SDL_GetError()); logged = 1; }
            snprintf(p->video_debug, sizeof(p->video_debug), "tex fail: %s", SDL_GetError());
            return;
        }
        if (p->texture) SDL_DestroyTexture(p->texture);
        p->texture = nt;
        p->has_frame = true;
        p->src_w = frame->width;
        p->src_h = frame->height;
        snprintf(p->video_debug, sizeof(p->video_debug), "surface fallback ok");
    }
}

int player_open(Player *p, SDL_Renderer *renderer, const char *path) {
    memset(p, 0, sizeof(*p));
    p->renderer = renderer;
    p->video_stream = -1;
    p->audio_stream = -1;
    p->audio_sample_rate = 48000;
    p->audio_channels = 2;
    if (path) {
        strncpy(p->path, path, sizeof(p->path) - 1);
        p->path[sizeof(p->path) - 1] = '\0';
    }

    av_log_set_level(AV_LOG_WARNING);

    AVFormatContext *fmt = NULL;
    if (avformat_open_input(&fmt, path, NULL, NULL) < 0) {
        set_error(p, "Could not open video file");
        return -1;
    }
    if (avformat_find_stream_info(fmt, NULL) < 0) {
        avformat_close_input(&fmt);
        set_error(p, "Could not read stream info");
        return -1;
    }
    p->fmt = fmt;
    if (fmt->duration > 0) p->duration_ms = (double)fmt->duration / (AV_TIME_BASE / 1000.0);

    /* Video */
    AVCodecContext *vdec = NULL;
    int vret = open_codec_context(fmt, AVMEDIA_TYPE_VIDEO, &p->video_stream, &vdec);
    if (vret < 0 || !vdec) {
        player_close(p);
        set_error(p, "No supported video stream found");
        return -1;
    }
    p->vdec = vdec;
    p->video_time_base = av_q2d(fmt->streams[p->video_stream]->time_base);

    /* Create texture up-front when dimensions are known; present_video_frame will recreate if needed. */
    if (vdec->width > 0 && vdec->height > 0) {
        p->texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                       vdec->width, vdec->height);
        if (!p->texture) {
            printf("[PLAYER] SDL_CreateTexture initial failed (%s); will retry on first frame\n", SDL_GetError());
        }
    }
    p->src_w = vdec->width;
    p->src_h = vdec->height;

    /* Audio (optional) */
    AVCodecContext *adec = NULL;
    int aret = open_codec_context(fmt, AVMEDIA_TYPE_AUDIO, &p->audio_stream, &adec);
    if (aret == 0 && adec) {
        p->adec = adec;
        p->audio_time_base = av_q2d(fmt->streams[p->audio_stream]->time_base);
        p->audio_sample_rate = adec->sample_rate > 0 ? adec->sample_rate : 48000;
        p->audio_channels = 2;

        SDL_AudioSpec want, have;
        SDL_zero(want);
        want.freq = p->audio_sample_rate;
        want.format = AUDIO_S16SYS;
        want.channels = (Uint8)p->audio_channels;
        want.samples = 1024;
        want.callback = NULL; /* queue mode */

        p->audio_device = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        if (p->audio_device == 0) {
            printf("[PLAYER] Audio device open failed: %s (continuing without audio)\n", SDL_GetError());
            avcodec_free_context(&adec);
            p->adec = NULL;
            p->audio_stream = -1;
        } else {
            p->audio_sample_rate = have.freq;
            p->audio_channels = have.channels > 0 ? have.channels : 2;
            SwrContext *swr = swr_alloc();
            if (swr) {
                int64_t out_layout = av_get_default_channel_layout(p->audio_channels);
                int64_t in_layout = (adec->channel_layout != 0)
                    ? (int64_t)adec->channel_layout
                    : av_get_default_channel_layout(adec->channels > 0 ? adec->channels : 2);
                av_opt_set_int(swr, "in_channel_layout", in_layout, 0);
                av_opt_set_int(swr, "out_channel_layout", out_layout, 0);
                av_opt_set_int(swr, "in_sample_rate", adec->sample_rate, 0);
                av_opt_set_int(swr, "out_sample_rate", p->audio_sample_rate, 0);
                av_opt_set_sample_fmt(swr, "in_sample_fmt", adec->sample_fmt, 0);
                av_opt_set_sample_fmt(swr, "out_sample_fmt", AV_SAMPLE_FMT_S16, 0);
                int swr_ok = swr_init(swr);
                if (swr_ok < 0) {
                    swr_free(&swr);
                    printf("[PLAYER] swr_init failed (continuing without audio)\n");
                    close_audio(p);
                    avcodec_free_context(&adec);
                    p->adec = NULL;
                    p->audio_stream = -1;
                } else {
                    p->swr = swr;
                }
            } else {
                close_audio(p);
                avcodec_free_context(&adec);
                p->adec = NULL;
                p->audio_stream = -1;
            }
        }
    } else {
        printf("[PLAYER] No audio stream (continuing without audio)\n");
    }

    p->packet = av_packet_alloc();
    p->vframe = av_frame_alloc();
    p->aframe = av_frame_alloc();
    if (!p->packet || !p->vframe || !p->aframe) {
        player_close(p);
        set_error(p, "Out of memory allocating frames");
        return -1;
    }

    p->start_ms = now_ms();
    p->current_pts_ms = 0.0;
    p->paused = false;
    p->eof = false;
    p->failed = false;
    p->active = true;
    p->decoded_video_frames = 0;
    p->decoded_audio_frames = 0;
    snprintf(p->video_debug, sizeof(p->video_debug), "no frame yet");

    if (p->audio_device) SDL_PauseAudioDevice(p->audio_device, 0);

    printf("[PLAYER] Opened: %s (%dx%d, %.2fs)\n", path, p->src_w, p->src_h, p->duration_ms / 1000.0);
    return 0;
}

void player_close(Player *p) {
    if (!p) return;

    close_audio(p);

    if (p->texture) { SDL_DestroyTexture(p->texture); p->texture = NULL; }
    if (p->sws) { sws_freeContext((struct SwsContext *)p->sws); p->sws = NULL; }
    if (p->swr) { SwrContext *s = (SwrContext *)p->swr; swr_free(&s); p->swr = NULL; }

    if (p->vframe) { AVFrame *f = (AVFrame *)p->vframe; av_frame_free(&f); p->vframe = NULL; }
    if (p->aframe) { AVFrame *f = (AVFrame *)p->aframe; av_frame_free(&f); p->aframe = NULL; }
    if (p->packet) { AVPacket *pk = (AVPacket *)p->packet; av_packet_free(&pk); p->packet = NULL; }

    if (p->vdec) { AVCodecContext *c = (AVCodecContext *)p->vdec; avcodec_free_context(&c); p->vdec = NULL; }
    if (p->adec) { AVCodecContext *c = (AVCodecContext *)p->adec; avcodec_free_context(&c); p->adec = NULL; }

    if (p->fmt) { AVFormatContext *f = (AVFormatContext *)p->fmt; avformat_close_input(&f); p->fmt = NULL; }

    p->active = false;
}

void player_toggle_pause(Player *p) {
    if (!p || !p->active) return;
    p->paused = !p->paused;
    if (p->paused) {
        p->pause_started_ms = now_ms();
        if (p->audio_device) SDL_PauseAudioDevice(p->audio_device, 1);
    } else {
        double paused_dur = now_ms() - p->pause_started_ms;
        p->start_ms += paused_dur;
        if (p->audio_device) SDL_PauseAudioDevice(p->audio_device, 0);
    }
}

void player_seek_to(Player *p, double seconds) {
    if (!p || !p->active || !p->fmt) return;
    if (seconds < 0) seconds = 0;
    if (p->duration_ms > 0 && seconds > p->duration_ms / 1000.0) seconds = p->duration_ms / 1000.0;

    AVFormatContext *fmt = (AVFormatContext *)p->fmt;
    int64_t ts = (int64_t)(seconds * AV_TIME_BASE);
    int ret = av_seek_frame(fmt, -1, ts, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        printf("[PLAYER] Seek failed to %.2fs\n", seconds);
        return;
    }

    if (p->vdec) avcodec_flush_buffers((AVCodecContext *)p->vdec);
    if (p->adec) avcodec_flush_buffers((AVCodecContext *)p->adec);
    clear_queue(p);

    p->current_pts_ms = seconds * 1000.0;
    p->start_ms = now_ms() - p->current_pts_ms;
    p->eof = false;
    if (p->paused) {
        p->pause_started_ms = now_ms();
    }
}

void player_seek(Player *p, double seconds_delta) {
    double target = player_elapsed_seconds(p) + seconds_delta;
    player_seek_to(p, target);
}

double player_elapsed_seconds(const Player *p) {
    if (!p || !p->active) return 0.0;
    if (p->paused) return (p->pause_started_ms - p->start_ms) / 1000.0;
    if (p->has_frame) return p->current_pts_ms / 1000.0;
    return (now_ms() - p->start_ms) / 1000.0;
}

double player_duration_seconds(const Player *p) {
    if (!p) return 0.0;
    return p->duration_ms / 1000.0;
}

int player_update(Player *p) {
    if (!p || !p->active || p->failed) return 1;
    if (p->paused) return 0;
    if (p->eof) {
        /* Drain audio then finish. */
        if (p->audio_device && SDL_GetQueuedAudioSize(p->audio_device) > 0) return 0;
        return 1;
    }

    AVFormatContext *fmt = (AVFormatContext *)p->fmt;
    AVCodecContext *vdec = (AVCodecContext *)p->vdec;
    AVCodecContext *adec = (AVCodecContext *)p->adec;
    AVPacket *pkt = (AVPacket *)p->packet;
    AVFrame *vframe = (AVFrame *)p->vframe;
    AVFrame *aframe = (AVFrame *)p->aframe;

    /* Read/decode some packets. Limit work per call to keep UI responsive. */
    int packets = 0;
    int max_packets = 12;
    bool got_video = false;

    while (packets < max_packets) {
        int ret = av_read_frame(fmt, pkt);
        if (ret < 0) {
            /* Flush decoders */
            if (vdec) {
                avcodec_send_packet(vdec, NULL);
                while (avcodec_receive_frame(vdec, vframe) == 0) {
                    present_video_frame(p, vframe);
                    av_frame_unref(vframe);
                }
            }
            if (adec) {
                avcodec_send_packet(adec, NULL);
                while (avcodec_receive_frame(adec, aframe) == 0) {
                    p->decoded_audio_frames++;
                    queue_audio_frame(p, aframe);
                    av_frame_unref(aframe);
                }
            }
            p->eof = true;
            return 0;
        }
        packets++;

        if (pkt->stream_index == p->video_stream && vdec) {
            int vret = avcodec_send_packet(vdec, pkt);
            if (vret < 0 && vret != AVERROR(EAGAIN)) {
                char errbuf[AV_ERROR_MAX_STRING_SIZE];
                av_strerror(vret, errbuf, sizeof(errbuf));
                snprintf(p->video_debug, sizeof(p->video_debug), "send fail: %s", errbuf);
                printf("[PLAYER] avcodec_send_packet(video) failed: %s\n", errbuf);
            }
            if (vret == 0) {
                while (avcodec_receive_frame(vdec, vframe) == 0) {
                    double pts_ms = 0.0;
                    if (vframe->best_effort_timestamp != AV_NOPTS_VALUE) {
                        pts_ms = vframe->best_effort_timestamp * p->video_time_base * 1000.0;
                    } else if (vframe->pts != AV_NOPTS_VALUE) {
                        pts_ms = vframe->pts * p->video_time_base * 1000.0;
                    } else {
                        pts_ms = p->current_pts_ms + (1000.0 / 30.0);
                    }
                    p->current_pts_ms = pts_ms;

                    /* Frame pacing: if this frame is in the future, present it and wait next tick. */
                    double wall_ms = now_ms() - p->start_ms;
                    present_video_frame(p, vframe);
                    av_frame_unref(vframe);
                    got_video = true;

                    if (pts_ms > wall_ms + 5.0) {
                        av_packet_unref(pkt);
                        /* Don't busy-loop; sleep a bit but keep responsive. */
                        double delay = pts_ms - wall_ms;
                        if (delay > 50.0) delay = 50.0;
                        if (delay > 0) SDL_Delay((Uint32)delay);
                        return 0;
                    }
                    /* If we're behind (seeked or slow decode), keep decoding to catch up. */
                    if (wall_ms - pts_ms > 500.0) {
                        continue;
                    }
                }
            }
        } else if (pkt->stream_index == p->audio_stream && adec && p->audio_device) {
            int aret = avcodec_send_packet(adec, pkt);
            if (aret == 0) {
                while (avcodec_receive_frame(adec, aframe) == 0) {
                    p->decoded_audio_frames++;
                    queue_audio_frame(p, aframe);
                    av_frame_unref(aframe);
                }
            }
        }

        av_packet_unref(pkt);
        if (got_video) break;
    }

    return 0;
}

void player_render(Player *p, SDL_Renderer *renderer, SDL_Rect dst) {
    if (!p || !p->texture || !p->has_frame) return;

    /* Letterbox to preserve aspect ratio. */
    float src_aspect = (p->src_h > 0) ? (float)p->src_w / (float)p->src_h : (16.0f / 9.0f);
    float dst_aspect = (dst.h > 0) ? (float)dst.w / (float)dst.h : src_aspect;

    SDL_Rect out = dst;
    if (src_aspect > dst_aspect) {
        /* wider than target */
        out.w = dst.w;
        out.h = (int)((float)dst.w / src_aspect);
        out.y = dst.y + (dst.h - out.h) / 2;
    } else {
        /* taller than target */
        out.h = dst.h;
        out.w = (int)((float)dst.h * src_aspect);
        out.x = dst.x + (dst.w - out.w) / 2;
    }

    SDL_RenderCopy(renderer, p->texture, NULL, &out);
}
