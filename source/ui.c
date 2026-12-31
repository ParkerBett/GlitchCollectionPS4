#include "ui.h"

#include <SDL2/SDL_image.h>
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>

#include <stdio.h>
#include <string.h>
#include <ctype.h>

/*
 * Minimal UI helper.
 *
 * SDL2_ttf is not available in the current OpenOrbis toolchain install, so we
 * render text with a tiny built-in 5x7 bitmap font. This keeps the app
 * dependency-light while preserving the menu/player UI.
 */

static const char *glyph_5x7(char c) {
    /* Each glyph is 7 rows of 5 bits (bit 4 = leftmost). */
    switch (toupper((unsigned char)c)) {
        case 'A': return "\x0E\x11\x11\x1F\x11\x11\x11";
        case 'B': return "\x1E\x11\x11\x1E\x11\x11\x1E";
        case 'C': return "\x0E\x11\x10\x10\x10\x11\x0E";
        case 'D': return "\x1E\x11\x11\x11\x11\x11\x1E";
        case 'E': return "\x1F\x10\x10\x1E\x10\x10\x1F";
        case 'F': return "\x1F\x10\x10\x1E\x10\x10\x10";
        case 'G': return "\x0E\x11\x10\x17\x11\x11\x0F";
        case 'H': return "\x11\x11\x11\x1F\x11\x11\x11";
        case 'I': return "\x0E\x04\x04\x04\x04\x04\x0E";
        case 'J': return "\x01\x01\x01\x01\x11\x11\x0E";
        case 'K': return "\x11\x12\x14\x18\x14\x12\x11";
        case 'L': return "\x10\x10\x10\x10\x10\x10\x1F";
        case 'M': return "\x11\x1B\x15\x15\x11\x11\x11";
        case 'N': return "\x11\x19\x15\x13\x11\x11\x11";
        case 'O': return "\x0E\x11\x11\x11\x11\x11\x0E";
        case 'P': return "\x1E\x11\x11\x1E\x10\x10\x10";
        case 'Q': return "\x0E\x11\x11\x11\x15\x12\x0D";
        case 'R': return "\x1E\x11\x11\x1E\x14\x12\x11";
        case 'S': return "\x0F\x10\x10\x0E\x01\x01\x1E";
        case 'T': return "\x1F\x04\x04\x04\x04\x04\x04";
        case 'U': return "\x11\x11\x11\x11\x11\x11\x0E";
        case 'V': return "\x11\x11\x11\x11\x11\x0A\x04";
        case 'W': return "\x11\x11\x11\x15\x15\x1B\x11";
        case 'X': return "\x11\x11\x0A\x04\x0A\x11\x11";
        case 'Y': return "\x11\x11\x0A\x04\x04\x04\x04";
        case 'Z': return "\x1F\x01\x02\x04\x08\x10\x1F";
        case '0': return "\x0E\x11\x13\x15\x19\x11\x0E";
        case '1': return "\x04\x0C\x04\x04\x04\x04\x0E";
        case '2': return "\x0E\x11\x01\x02\x04\x08\x1F";
        case '3': return "\x1E\x01\x01\x0E\x01\x01\x1E";
        case '4': return "\x02\x06\x0A\x12\x1F\x02\x02";
        case '5': return "\x1F\x10\x1E\x01\x01\x11\x0E";
        case '6': return "\x06\x08\x10\x1E\x11\x11\x0E";
        case '7': return "\x1F\x01\x02\x04\x08\x08\x08";
        case '8': return "\x0E\x11\x11\x0E\x11\x11\x0E";
        case '9': return "\x0E\x11\x11\x0F\x01\x02\x0C";
        case ':': return "\x00\x04\x00\x00\x00\x04\x00";
        case '/': return "\x01\x01\x02\x04\x08\x10\x10";
        case '-': return "\x00\x00\x00\x1F\x00\x00\x00";
        case '+': return "\x00\x04\x04\x1F\x04\x04\x00";
        case '.': return "\x00\x00\x00\x00\x00\x06\x06";
        case ',': return "\x00\x00\x00\x00\x04\x04\x08";
        case '(': return "\x02\x04\x08\x08\x08\x04\x02";
        case ')': return "\x08\x04\x02\x02\x02\x04\x08";
        case '\'':return "\x04\x04\x00\x00\x00\x00\x00";
        case '!': return "\x04\x04\x04\x04\x04\x00\x04";
        case '?': return "\x0E\x11\x01\x02\x04\x00\x04";
        case '_': return "\x00\x00\x00\x00\x00\x00\x1F";
        case ' ': default: return "\x00\x00\x00\x00\x00\x00\x00";
    }
}

bool ui_init(UI *ui, SDL_Renderer *renderer) {
    if (!ui) return false;
    memset(ui, 0, sizeof(*ui));
    ui->renderer = renderer;
    ui->font_scale = 3;
    ui->font_small_scale = 2;
    ui->font_large_scale = 5;

    if (!(IMG_Init(IMG_INIT_JPG | IMG_INIT_PNG) & (IMG_INIT_JPG | IMG_INIT_PNG))) {
        printf("[UI] IMG_Init warning: %s\n", IMG_GetError());
        /* Continue anyway; some builds still decode supported formats. */
    }
    return true;
}

void ui_destroy(UI *ui) {
    (void)ui;
    IMG_Quit();
}

static SDL_Surface *surface_from_frame(AVFrame *frame) {
    if (!frame || frame->width <= 0 || frame->height <= 0) return NULL;

    /* RGBA32 gives RGBA byte order in memory on both LE/BE. */
    SDL_Surface *surf = SDL_CreateRGBSurfaceWithFormat(0, frame->width, frame->height, 32, SDL_PIXELFORMAT_RGBA32);
    if (!surf) return NULL;

    struct SwsContext *sws = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
                                            frame->width, frame->height, AV_PIX_FMT_RGBA,
                                            SWS_BILINEAR, NULL, NULL, NULL);
    if (!sws) {
        SDL_FreeSurface(surf);
        return NULL;
    }

    uint8_t *dst[4] = { (uint8_t *)surf->pixels, NULL, NULL, NULL };
    int dst_lines[4] = { surf->pitch, 0, 0, 0 };
    sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height, dst, dst_lines);
    sws_freeContext(sws);
    return surf;
}

static SDL_Surface *load_image_ffmpeg(const char *path) {
    AVFormatContext *fmt = NULL;
    AVCodecContext *dec = NULL;
    AVFrame *frame = NULL;
    AVPacket *pkt = NULL;
    SDL_Surface *surf = NULL;
    int vstream = -1;
    int ret;

    if (avformat_open_input(&fmt, path, NULL, NULL) < 0) return NULL;
    if (avformat_find_stream_info(fmt, NULL) < 0) goto done;

    ret = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    if (ret < 0) goto done;
    vstream = ret;

    AVStream *st = fmt->streams[vstream];
    const AVCodec *codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!codec) goto done;

    dec = avcodec_alloc_context3(codec);
    if (!dec) goto done;
    if (avcodec_parameters_to_context(dec, st->codecpar) < 0) goto done;
    if (avcodec_open2(dec, codec, NULL) < 0) goto done;

    frame = av_frame_alloc();
    pkt = av_packet_alloc();
    if (!frame || !pkt) goto done;

    while (av_read_frame(fmt, pkt) >= 0) {
        if (pkt->stream_index != vstream) { av_packet_unref(pkt); continue; }
        ret = avcodec_send_packet(dec, pkt);
        av_packet_unref(pkt);
        if (ret < 0) continue;
        while (avcodec_receive_frame(dec, frame) == 0) {
            surf = surface_from_frame(frame);
            av_frame_unref(frame);
            if (surf) goto done;
        }
    }

    /* Flush */
    avcodec_send_packet(dec, NULL);
    while (avcodec_receive_frame(dec, frame) == 0) {
        surf = surface_from_frame(frame);
        av_frame_unref(frame);
        if (surf) break;
    }

done:
    if (pkt) av_packet_free(&pkt);
    if (frame) av_frame_free(&frame);
    if (dec) avcodec_free_context(&dec);
    if (fmt) avformat_close_input(&fmt);
    return surf;
}

SDL_Texture *ui_load_texture(SDL_Renderer *renderer, const char *path) {
    SDL_Surface *surf = IMG_Load(path);
    if (!surf) {
        /* Fallback: some SDL2_image builds lack JPG/PNG support. */
        surf = load_image_ffmpeg(path);
        if (!surf) {
            printf("[UI] IMG_Load failed '%s': %s (ffmpeg fallback also failed)\n", path, IMG_GetError());
            return NULL;
        }
    }
    SDL_Texture *tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_FreeSurface(surf);
    if (!tex) {
        printf("[UI] CreateTexture failed '%s': %s\n", path, SDL_GetError());
    }
    return tex;
}

static void draw_glyph(SDL_Renderer *r, char c, int x, int y, int scale, SDL_Color color) {
    const char *rows = glyph_5x7(c);
    SDL_SetRenderDrawColor(r, color.r, color.g, color.b, color.a);

    /*
     * Merge adjacent lit pixels on each font row into one rectangle.
     * The old implementation submitted up to 35 SDL draw calls per glyph,
     * which was particularly expensive on the PS4 renderer.
     */
    for (int ry = 0; ry < 7; ry++) {
        unsigned char bits = (unsigned char)rows[ry];
        int rx = 0;
        while (rx < 5) {
            if (!(bits & (1 << (4 - rx)))) {
                rx++;
                continue;
            }

            int run_start = rx;
            while (rx < 5 && (bits & (1 << (4 - rx)))) rx++;

            SDL_Rect px = {
                x + run_start * scale,
                y + ry * scale,
                (rx - run_start) * scale,
                scale
            };
            SDL_RenderFillRect(r, &px);
        }
    }
}

void ui_draw_text(UI *ui, int scale, const char *text, int x, int y, SDL_Color color) {
    if (!ui || !ui->renderer || !text || scale < 1) return;
    int cx = x;
    int cy = y;
    int advance = 6 * scale;
    int line_h = 8 * scale;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '\n') {
            cx = x;
            cy += line_h;
            continue;
        }
        draw_glyph(ui->renderer, (char)*p, cx, cy, scale, color);
        cx += advance;
    }
}

int ui_text_width(int scale, const char *text) {
    if (!text || scale < 1) return 0;
    int maxw = 0;
    int cur = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p == '\n') { if (cur > maxw) maxw = cur; cur = 0; continue; }
        cur += 6 * scale;
    }
    if (cur > maxw) maxw = cur;
    return maxw;
}

void ui_draw_text_centered(UI *ui, int scale, const char *text, int center_x, int y, SDL_Color color) {
    int w = ui_text_width(scale, text);
    ui_draw_text(ui, scale, text, center_x - w / 2, y, color);
}

void ui_draw_text_wrapped(UI *ui, int scale, const char *text, int x, int y, int wrap_w, SDL_Color color) {
    if (!ui || !text) return;
    if (wrap_w <= 0) { ui_draw_text(ui, scale, text, x, y, color); return; }

    int max_chars = wrap_w / (6 * scale);
    if (max_chars < 1) max_chars = 1;

    const char *p = text;
    char line[512];
    int ycur = y;
    int line_h = 8 * scale;

    while (*p) {
        while (*p == ' ') p++;
        if (!*p) break;

        int len = 0;
        int last_space = -1;
        while (p[len] && p[len] != '\n' && len < (int)sizeof(line) - 1 && len < max_chars) {
            if (p[len] == ' ') last_space = len;
            len++;
        }

        if (p[len] && p[len] != '\n' && len >= max_chars && last_space > 0) {
            len = last_space;
        }

        memcpy(line, p, (size_t)len);
        line[len] = '\0';
        ui_draw_text(ui, scale, line, x, ycur, color);
        ycur += line_h;

        p += len;
        if (*p == '\n') p++;
    }
}

void ui_draw_rect(UI *ui, int x, int y, int w, int h, SDL_Color color) {
    if (!ui || !ui->renderer) return;
    SDL_SetRenderDrawBlendMode(ui->renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ui->renderer, color.r, color.g, color.b, color.a);
    SDL_Rect r = { x, y, w, h };
    SDL_RenderFillRect(ui->renderer, &r);
}

void ui_draw_rect_outline(UI *ui, int x, int y, int w, int h, int thickness, SDL_Color color) {
    if (!ui || !ui->renderer) return;
    SDL_SetRenderDrawBlendMode(ui->renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(ui->renderer, color.r, color.g, color.b, color.a);
    for (int i = 0; i < thickness; i++) {
        SDL_Rect r = { x + i, y + i, w - i * 2, h - i * 2 };
        if (r.w <= 0 || r.h <= 0) break;
        SDL_RenderDrawRect(ui->renderer, &r);
    }
}
