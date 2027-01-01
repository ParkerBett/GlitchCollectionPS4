#include "media.h"
#include "ui.h"
#include "player.h"
#include "gfx.h"
#include "diag.h"

#include <SDL2/SDL.h>
#include <SDL2/SDL_image.h>

#include <stdio.h>
#include <string.h>
#include <stdbool.h>

#ifdef __PS4__
#include <orbis/Sysmodule.h>
#include <stddef.h>

extern int ps4_heap_init(void);
extern void ps4_heap_get_stats(size_t *arena_size, size_t *in_use, size_t *peak, int *kind);
#endif

typedef enum {
    STATE_SHOWS,
    STATE_EPISODES,
    STATE_PLAYING
} AppState;

static const SDL_Color COL_BG        = { 16, 16, 22, 255 };
static const SDL_Color COL_PANEL     = { 28, 28, 38, 255 };
static const SDL_Color COL_PANEL2    = { 40, 40, 55, 255 };
static const SDL_Color COL_ACCENT    = { 230, 77, 115, 255 };
static const SDL_Color COL_WHITE     = { 255, 255, 255, 255 };
static const SDL_Color COL_GREY      = { 180, 180, 190, 255 };
static const SDL_Color COL_DIM       = { 120, 120, 130, 255 };
static const SDL_Color COL_RED       = { 255, 110, 110, 255 };
static const SDL_Color COL_BLACK     = { 0, 0, 0, 255 };
static const SDL_Color COL_BAR_BG    = { 70, 70, 80, 255 };

typedef struct {
    SDL_Window *window;
    SDL_Renderer *renderer;
    UI ui;

    AppState state;
    int show_index;
    int episode_index; /* 0-based */

    GfxTexture *show_cover;
    char show_cover_path[512];

    GfxTexture *episode_thumb;
    char episode_thumb_path[512];

    Player player;

    bool running;
} App;

static void set_texture(GfxTexture **slot, char *slot_path, size_t slot_path_size,
                        SDL_Renderer *renderer, const char *new_path) {
    if (!slot || !slot_path) return;
    /* Avoid retrying the same path every frame when load fails (expensive). */
    if (strncmp(slot_path, new_path, slot_path_size) == 0) return;

    if (*slot) {
        gfx_texture_destroy(*slot);
        *slot = NULL;
    }
    strncpy(slot_path, new_path, slot_path_size - 1);
    slot_path[slot_path_size - 1] = '\0';

    *slot = ui_load_texture(renderer, new_path);
    /* On failure keep slot NULL but keep path set so we don't spam retries/logs. */
}

static void load_show_cover(App *app) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/main.jpg", THUMBS_ROOT, SHOWS[app->show_index].folder);
    set_texture(&app->show_cover, app->show_cover_path, sizeof(app->show_cover_path), app->renderer, path);
}

static void load_episode_thumb(App *app) {
    char path[512];
    char fallback[512];
    snprintf(path, sizeof(path), "%s/%s/%d.jpg", THUMBS_ROOT, SHOWS[app->show_index].folder, app->episode_index + 1);
    snprintf(fallback, sizeof(fallback), "%s/%s/main.jpg", THUMBS_ROOT, SHOWS[app->show_index].folder);

    /* If we already tried this path (or fell back to main.jpg), don't retry every frame. */
    if (strncmp(app->episode_thumb_path, path, sizeof(app->episode_thumb_path)) == 0 ||
        strncmp(app->episode_thumb_path, fallback, sizeof(app->episode_thumb_path)) == 0) {
        return;
    }

    if (app->episode_thumb) {
        gfx_texture_destroy(app->episode_thumb);
        app->episode_thumb = NULL;
    }
    strncpy(app->episode_thumb_path, path, sizeof(app->episode_thumb_path) - 1);
    app->episode_thumb_path[sizeof(app->episode_thumb_path) - 1] = '\0';
    app->episode_thumb = ui_load_texture(app->renderer, path);
    if (!app->episode_thumb) {
        /* Fallback to show cover (try once). */
        strncpy(app->episode_thumb_path, fallback, sizeof(app->episode_thumb_path) - 1);
        app->episode_thumb_path[sizeof(app->episode_thumb_path) - 1] = '\0';
        app->episode_thumb = ui_load_texture(app->renderer, fallback);
    }
}

static void unload_textures(App *app) {
    if (app->show_cover) { gfx_texture_destroy(app->show_cover); app->show_cover = NULL; }
    if (app->episode_thumb) { gfx_texture_destroy(app->episode_thumb); app->episode_thumb = NULL; }
    app->show_cover_path[0] = '\0';
    app->episode_thumb_path[0] = '\0';
}

static void start_episode(App *app) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/%d.mp4", VIDEOS_ROOT, SHOWS[app->show_index].folder, app->episode_index + 1);

    /* Free menu textures to save memory during playback. */
    if (app->episode_thumb) { gfx_texture_destroy(app->episode_thumb); app->episode_thumb = NULL; app->episode_thumb_path[0] = '\0'; }
    if (app->show_cover) { gfx_texture_destroy(app->show_cover); app->show_cover = NULL; app->show_cover_path[0] = '\0'; }

    if (app->player.active) player_close(&app->player);

    if (player_open(&app->player, app->renderer, path) == 0) {
        app->state = STATE_PLAYING;
    } else {
        /* player_open sets error; stay in episode list but show error in player state */
        app->state = STATE_PLAYING; /* show error screen */
    }
}

static void stop_episode(App *app) {
    player_close(&app->player);
    app->state = STATE_EPISODES;
    load_show_cover(app);
    load_episode_thumb(app);
}

static void nav_up(App *app) {
    if (app->state == STATE_SHOWS) {
        app->show_index = (app->show_index + SHOW_COUNT - 1) % SHOW_COUNT;
        load_show_cover(app);
    } else if (app->state == STATE_EPISODES) {
        int count = SHOWS[app->show_index].episode_count;
        app->episode_index = (app->episode_index + count - 1) % count;
        load_episode_thumb(app);
    }
}

static void nav_down(App *app) {
    if (app->state == STATE_SHOWS) {
        app->show_index = (app->show_index + 1) % SHOW_COUNT;
        load_show_cover(app);
    } else if (app->state == STATE_EPISODES) {
        int count = SHOWS[app->show_index].episode_count;
        app->episode_index = (app->episode_index + 1) % count;
        load_episode_thumb(app);
    }
}

static void nav_select(App *app) {
    if (app->state == STATE_SHOWS) {
        app->state = STATE_EPISODES;
        app->episode_index = 0;
        load_episode_thumb(app);
    } else if (app->state == STATE_EPISODES) {
        start_episode(app);
    }
}

static void nav_back(App *app) {
    if (app->state == STATE_EPISODES) {
        app->state = STATE_SHOWS;
        load_show_cover(app);
    } else if (app->state == STATE_PLAYING) {
        stop_episode(app);
    }
}

static Uint32 g_last_nav_ms = 0;
static bool nav_debounce(Uint32 ms) {
    Uint32 now = SDL_GetTicks();
    if (now - g_last_nav_ms < ms) return false;
    g_last_nav_ms = now;
    return true;
}

static void handle_input(App *app, SDL_Event *e) {
    if (e->type == SDL_QUIT) {
        app->running = false;
        return;
    }

    if (e->type == SDL_CONTROLLERDEVICEADDED) {
        SDL_GameController *gc = SDL_GameControllerOpen(e->cdevice.which);
        if (gc) printf("[INPUT] Controller connected: %s\n", SDL_GameControllerName(gc));
        return;
    }
    if (e->type == SDL_JOYDEVICEADDED) {
        /* Fallback for platforms where pad is not exposed as GameController. */
        if (!SDL_IsGameController(e->jdevice.which)) {
            SDL_Joystick *js = SDL_JoystickOpen(e->jdevice.which);
            if (js) printf("[INPUT] Joystick opened: %s\n", SDL_JoystickName(js));
        }
        return;
    }

    /* Keyboard support (useful for PC testing). */
    if (e->type == SDL_KEYDOWN) {
        SDL_Keycode k = e->key.keysym.sym;
        if (k == SDLK_ESCAPE) { app->running = false; return; }

        if (app->state == STATE_PLAYING) {
            if (k == SDLK_x || k == SDLK_SPACE || k == SDLK_RETURN) player_toggle_pause(&app->player);
            else if (k == SDLK_c || k == SDLK_BACKSPACE) stop_episode(app);
            else if (k == SDLK_LEFT) player_seek(&app->player, -10.0);
            else if (k == SDLK_RIGHT) player_seek(&app->player, 10.0);
            return;
        }

        if (k == SDLK_UP) nav_up(app);
        else if (k == SDLK_DOWN) nav_down(app);
        else if (k == SDLK_RETURN || k == SDLK_x) nav_select(app);
        else if (k == SDLK_BACKSPACE || k == SDLK_c) nav_back(app);
        return;
    }

    if (e->type == SDL_CONTROLLERBUTTONDOWN) {
        SDL_GameControllerButton b = (SDL_GameControllerButton)e->cbutton.button;

        if (b == SDL_CONTROLLER_BUTTON_START || b == SDL_CONTROLLER_BUTTON_BACK) {
            app->running = false;
            return;
        }

        if (app->state == STATE_PLAYING) {
            if (b == SDL_CONTROLLER_BUTTON_A) player_toggle_pause(&app->player);
            else if (b == SDL_CONTROLLER_BUTTON_B) stop_episode(app);
            else if (b == SDL_CONTROLLER_BUTTON_DPAD_LEFT || b == SDL_CONTROLLER_BUTTON_LEFTSHOULDER) player_seek(&app->player, -10.0);
            else if (b == SDL_CONTROLLER_BUTTON_DPAD_RIGHT || b == SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) player_seek(&app->player, 10.0);
            return;
        }

        if (b == SDL_CONTROLLER_BUTTON_DPAD_UP) { if (nav_debounce(150)) nav_up(app); }
        else if (b == SDL_CONTROLLER_BUTTON_DPAD_DOWN) { if (nav_debounce(150)) nav_down(app); }
        else if (b == SDL_CONTROLLER_BUTTON_A) nav_select(app);
        else if (b == SDL_CONTROLLER_BUTTON_B) nav_back(app);
        return;
    }

    if (e->type == SDL_CONTROLLERAXISMOTION) {
        const int v = e->caxis.value;
        if (v > -16000 && v < 16000) return;
        if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
            if (app->state != STATE_PLAYING && nav_debounce(180)) { if (v < 0) nav_up(app); else nav_down(app); }
        } else if (e->caxis.axis == SDL_CONTROLLER_AXIS_LEFTX && app->state == STATE_PLAYING) {
            if (nav_debounce(180)) player_seek(&app->player, v < 0 ? -10.0 : 10.0);
        }
        return;
    }

    /* The controller events above already cover these devices. */
    if ((e->type == SDL_JOYHATMOTION && SDL_GameControllerFromInstanceID(e->jhat.which)) ||
        (e->type == SDL_JOYBUTTONDOWN && SDL_GameControllerFromInstanceID(e->jbutton.which)) ||
        (e->type == SDL_JOYAXISMOTION && SDL_GameControllerFromInstanceID(e->jaxis.which))) {
        return;
    }

    /* Joystick fallback (reliable on PS4/OpenOrbis; samples use joystick events). */
    if (e->type == SDL_JOYHATMOTION) {
        Uint8 v = e->jhat.value;
        if (v == SDL_HAT_UP) { if (nav_debounce(150)) nav_up(app); }
        else if (v == SDL_HAT_DOWN) { if (nav_debounce(150)) nav_down(app); }
        else if (app->state == STATE_PLAYING && v == SDL_HAT_LEFT) { if (nav_debounce(150)) player_seek(&app->player, -10.0); }
        else if (app->state == STATE_PLAYING && v == SDL_HAT_RIGHT) { if (nav_debounce(150)) player_seek(&app->player, 10.0); }
        return;
    }

    if (e->type == SDL_JOYBUTTONDOWN) {
        Uint8 b = e->jbutton.button;
        /* OpenOrbis SDL2 DS4 mapping (from samples): 0=X,1=O,2=Square,3=Triangle,4=L1,5=R1,9=Options,13=Up,14=Down,15=Left,16=Right */
        if (b == 9 /*OPTIONS*/ || b == 10 /*PS/share fallback*/) { app->running = false; return; }

        if (app->state == STATE_PLAYING) {
            if (b == 0) { if (nav_debounce(150)) player_toggle_pause(&app->player); }
            else if (b == 1) { if (nav_debounce(150)) stop_episode(app); }
            else if (b == 4 || b == 15) { if (nav_debounce(150)) player_seek(&app->player, -10.0); }
            else if (b == 5 || b == 16) { if (nav_debounce(150)) player_seek(&app->player, 10.0); }
            else if (b == 13) { /* no-op */ }
            else if (b == 14) { /* no-op */ }
            return;
        }

        if (b == 0) { if (nav_debounce(150)) nav_select(app); }
        else if (b == 1) { if (nav_debounce(150)) nav_back(app); }
        else if (b == 13) { if (nav_debounce(150)) nav_up(app); }
        else if (b == 14) { if (nav_debounce(150)) nav_down(app); }
        return;
    }

    /* Left stick / d-pad axis fallback (axis 1 = vertical, axis 0 = horizontal). */
    if (e->type == SDL_JOYAXISMOTION) {
        if (e->jaxis.axis == 1) {
            int v = e->jaxis.value;
            if (v < -16000) { if (nav_debounce(180)) nav_up(app); }
            else if (v > 16000) { if (nav_debounce(180)) nav_down(app); }
        } else if (e->jaxis.axis == 0 && app->state == STATE_PLAYING) {
            int v = e->jaxis.value;
            if (v < -16000) { if (nav_debounce(180)) player_seek(&app->player, -10.0); }
            else if (v > 16000) { if (nav_debounce(180)) player_seek(&app->player, 10.0); }
        }
        return;
    }
}

static void render_header(App *app, const char *subtitle) {
    ui_draw_rect(&app->ui, 0, 0, SCREEN_W, 100, COL_PANEL);
    ui_draw_rect(&app->ui, 0, 98, SCREEN_W, 4, COL_ACCENT);
    ui_draw_text(&app->ui, app->ui.font_large_scale, APP_TITLE, 60, 22, COL_WHITE);
    if (subtitle && subtitle[0]) {
        ui_draw_text(&app->ui, app->ui.font_scale, subtitle, 760, 38, COL_GREY);
    }
}

static void render_menu_list(App *app, int x, int y, int w, int h, int count, int selected,
                             const char * const *labels, const char *title) {
    ui_draw_rect(&app->ui, x, y, w, h, COL_PANEL);
    ui_draw_rect_outline(&app->ui, x, y, w, h, 2, COL_PANEL2);
    ui_draw_text(&app->ui, app->ui.font_scale, title, x + 24, y + 18, COL_ACCENT);

    int list_y = y + 80;
    int row_h = 64;
    int visible = (h - 110) / row_h;
    if (visible < 1) visible = 1;

    int first = selected - visible / 2;
    if (first < 0) first = 0;
    if (first > count - visible) first = count - visible;
    if (first < 0) first = 0;

    for (int i = 0; i < visible && (first + i) < count; i++) {
        int idx = first + i;
        int ry = list_y + i * row_h;
        bool sel = (idx == selected);
        if (sel) {
            ui_draw_rect(&app->ui, x + 12, ry - 6, w - 24, row_h - 6, COL_ACCENT);
        }
        char line[256];
        snprintf(line, sizeof(line), "%s", labels[idx]);
        ui_draw_text(&app->ui, app->ui.font_scale, line, x + 30, ry + 10, sel ? COL_WHITE : COL_GREY);
    }

    /* Scroll indicator */
    if (count > visible) {
        char info[64];
        snprintf(info, sizeof(info), "%d / %d", selected + 1, count);
        ui_draw_text(&app->ui, app->ui.font_small_scale, info, x + w - 140, y + h - 44, COL_DIM);
    }
}

static void render_shows(App *app) {
    render_header(app, "Select a show");

    /* Left: show list */
    const char *labels[SHOW_COUNT];
    for (int i = 0; i < SHOW_COUNT; i++) labels[i] = SHOWS[i].name;
    render_menu_list(app, 60, 140, 760, 780, SHOW_COUNT, app->show_index, labels, "Shows");

    /* Right: artwork preview */
    int px = 880;
    int py = 140;
    int pw = 980;
    int ph = 780;
    ui_draw_rect(&app->ui, px, py, pw, ph, COL_PANEL);
    ui_draw_rect_outline(&app->ui, px, py, pw, ph, 2, COL_PANEL2);

    if (app->show_cover) {
        /* Fit image preserving aspect */
        int texW = 0, texH = 0;
        gfx_texture_size(app->show_cover, &texW, &texH);
        SDL_Rect dst = { px + 30, py + 30, pw - 60, 520 };
        if (texW > 0 && texH > 0) {
            float sa = (float)texW / (float)texH;
            float da = (float)dst.w / (float)dst.h;
            if (sa > da) { dst.h = (int)(dst.w / sa); dst.y = py + 30 + (520 - dst.h) / 2; }
            else { dst.w = (int)(dst.h * sa); dst.x = px + 30 + ((pw - 60) - dst.w) / 2; }
        }
        gfx_texture_draw(app->renderer, app->show_cover, dst);
    } else {
        ui_draw_text(&app->ui, app->ui.font_scale, "(cover image not found)", px + 60, py + 260, COL_DIM);
    }

    const Show *s = &SHOWS[app->show_index];
    ui_draw_text(&app->ui, app->ui.font_large_scale, s->name, px + 40, py + 590, COL_WHITE);
    char info[128];
    snprintf(info, sizeof(info), "%d episode%s", s->episode_count, s->episode_count == 1 ? "" : "s");
    ui_draw_text(&app->ui, app->ui.font_scale, info, px + 40, py + 660, COL_GREY);

    /* Controls hint */
    ui_draw_rect(&app->ui, 0, SCREEN_H - 70, SCREEN_W, 70, COL_PANEL);
    ui_draw_text(&app->ui, app->ui.font_small_scale, "D-Pad / Left Stick: Navigate    X: Select    OPTIONS: Exit", 60, SCREEN_H - 50, COL_GREY);
}

static void render_episodes(App *app) {
    const Show *s = &SHOWS[app->show_index];
    render_header(app, s->name);

    /* Build labels */
    const int max_eps = 64;
    const char *labels_buf[max_eps];
    char label_storage[64][64];
    int count = s->episode_count;
    if (count > max_eps) count = max_eps;
    for (int i = 0; i < count; i++) {
        snprintf(label_storage[i], sizeof(label_storage[i]), "Episode %d", i + 1);
        labels_buf[i] = label_storage[i];
    }

    render_menu_list(app, 60, 140, 760, 780, count, app->episode_index, labels_buf, "Episodes");

    /* Right: episode thumbnail */
    int px = 880, py = 140, pw = 980, ph = 780;
    ui_draw_rect(&app->ui, px, py, pw, ph, COL_PANEL);
    ui_draw_rect_outline(&app->ui, px, py, pw, ph, 2, COL_PANEL2);

    if (app->episode_thumb) {
        int texW = 0, texH = 0;
        gfx_texture_size(app->episode_thumb, &texW, &texH);
        SDL_Rect dst = { px + 30, py + 30, pw - 60, 520 };
        if (texW > 0 && texH > 0) {
            float sa = (float)texW / (float)texH;
            float da = (float)dst.w / (float)dst.h;
            if (sa > da) { dst.h = (int)(dst.w / sa); dst.y = py + 30 + (520 - dst.h) / 2; }
            else { dst.w = (int)(dst.h * sa); dst.x = px + 30 + ((pw - 60) - dst.w) / 2; }
        }
        gfx_texture_draw(app->renderer, app->episode_thumb, dst);
    } else {
        ui_draw_text(&app->ui, app->ui.font_scale, "(thumbnail not found)", px + 60, py + 260, COL_DIM);
    }

    char title[128];
    snprintf(title, sizeof(title), "Episode %d", app->episode_index + 1);
    ui_draw_text(&app->ui, app->ui.font_large_scale, title, px + 40, py + 590, COL_WHITE);
    ui_draw_text(&app->ui, app->ui.font_scale, s->name, px + 40, py + 660, COL_GREY);

    ui_draw_rect(&app->ui, 0, SCREEN_H - 70, SCREEN_W, 70, COL_PANEL);
    ui_draw_text(&app->ui, app->ui.font_small_scale, "D-Pad / Left Stick: Navigate    X: Play    O: Back    OPTIONS: Exit", 60, SCREEN_H - 50, COL_GREY);
}

static void format_time(double seconds, char *out, size_t out_size) {
    if (seconds < 0) seconds = 0;
    int t = (int)seconds;
    int h = t / 3600;
    int m = (t % 3600) / 60;
    int sec = t % 60;
    if (h > 0) snprintf(out, out_size, "%d:%02d:%02d", h, m, sec);
    else snprintf(out, out_size, "%d:%02d", m, sec);
}

static void render_playing(App *app) {
    const Show *s = &SHOWS[app->show_index];

    /* Video area */
    SDL_Rect video_dst = { 0, 0, SCREEN_W, SCREEN_H - 140 };
    if (app->player.active && app->player.has_frame) {
        player_render(&app->player, app->renderer, video_dst);
    } else {
        ui_draw_rect(&app->ui, 0, 0, SCREEN_W, SCREEN_H - 140, COL_BLACK);
        if (app->player.failed) {
            ui_draw_text(&app->ui, app->ui.font_large_scale, "Playback Error", 120, 200, COL_RED);
            ui_draw_text_wrapped(&app->ui, app->ui.font_scale, app->player.error, 120, 280, 1600, COL_GREY);
        } else {
            ui_draw_text(&app->ui, app->ui.font_large_scale, "Loading video...", 120, 200, COL_WHITE);
            char dbg[256];
            snprintf(dbg, sizeof(dbg), "vframes=%d aframes=%d tex=%s %s",
                     app->player.decoded_video_frames,
                     app->player.decoded_audio_frames,
                     app->player.texture ? "yes" : "no",
                     app->player.video_debug[0] ? app->player.video_debug : "");
            ui_draw_text(&app->ui, app->ui.font_small_scale, dbg, 120, 280, COL_GREY);
        }
    }

    /* Bottom control bar */
    ui_draw_rect(&app->ui, 0, SCREEN_H - 140, SCREEN_W, 140, (SDL_Color){20, 20, 28, 230});

    char title[256];
    snprintf(title, sizeof(title), "%s  -  Episode %d", s->name, app->episode_index + 1);
    ui_draw_text(&app->ui, app->ui.font_scale, title, 60, SCREEN_H - 128, COL_WHITE);

    /* Status */
    const char *status = "Playing";
    SDL_Color status_col = COL_GREY;
    if (app->player.failed) { status = "Error"; status_col = COL_RED; }
    else if (app->player.eof) { status = "Finished"; status_col = COL_GREY; }
    else if (app->player.paused) { status = "Paused"; status_col = COL_ACCENT; }
    ui_draw_text(&app->ui, app->ui.font_small_scale, status, 60, SCREEN_H - 82, status_col);

    /* Progress bar */
    double elapsed = player_elapsed_seconds(&app->player);
    double total = player_duration_seconds(&app->player);
    float frac = (total > 0.0) ? (float)(elapsed / total) : 0.0f;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;

    int bar_x = 60;
    int bar_y = SCREEN_H - 45;
    int bar_w = SCREEN_W - 420;
    int bar_h = 10;
    ui_draw_rect(&app->ui, bar_x, bar_y, bar_w, bar_h, COL_BAR_BG);
    ui_draw_rect(&app->ui, bar_x, bar_y, (int)(bar_w * frac), bar_h, COL_ACCENT);

    char tcur[32], ttot[32], tbuf[80];
    format_time(elapsed, tcur, sizeof(tcur));
    if (total > 0.0) {
        format_time(total, ttot, sizeof(ttot));
        snprintf(tbuf, sizeof(tbuf), "%s / %s", tcur, ttot);
    } else {
        snprintf(tbuf, sizeof(tbuf), "%s", tcur);
    }
    ui_draw_text(&app->ui, app->ui.font_small_scale, tbuf, bar_x + bar_w + 20, SCREEN_H - 52, COL_WHITE);

    /* Controls hint */
    ui_draw_text(&app->ui, app->ui.font_small_scale, "X: Pause/Resume    D-Pad/L1/R1: Seek +/-10s    O: Back    OPTIONS: Exit",
                 420, SCREEN_H - 82, COL_DIM);
}

static void render(App *app) {
    gfx_begin_frame(app->renderer, app->state == STATE_PLAYING ? COL_BLACK : COL_BG);

    switch (app->state) {
        case STATE_SHOWS:    render_shows(app); break;
        case STATE_EPISODES: render_episodes(app); break;
        case STATE_PLAYING:  render_playing(app); break;
    }

    diag_stage(DIAG_MAIN, "swap buffers");
    gfx_present(app->renderer);
}

#ifdef __PS4__
/*
 * These system libraries are imported by SDL but are not loaded for us in the
 * "gde" application category. Calling into one first crashes the app with
 * PRX_NOT_RESOLVED_FUNCTION, so load them before SDL_Init.
 */
static bool load_system_modules(void) {
    static const struct { uint32_t id; const char *name; } modules[] = {
        { ORBIS_SYSMODULE_INTERNAL_USER_SERVICE, "libSceUserService" },
        { ORBIS_SYSMODULE_INTERNAL_AUDIOOUT,     "libSceAudioOut" },
        { ORBIS_SYSMODULE_INTERNAL_PAD,          "libScePad" },
        { ORBIS_SYSMODULE_INTERNAL_VIDEO_OUT,    "libSceVideoOut" },
        { ORBIS_SYSMODULE_INTERNAL_NET,          "libSceNet" },
    };
    bool ok = true;
    for (size_t i = 0; i < sizeof(modules) / sizeof(modules[0]); ++i) {
        const uint32_t result = sceSysmoduleLoadModuleInternal(modules[i].id);
        printf("[SYS] Load %s: 0x%08x\n", modules[i].name, (unsigned int)result);
        if (result != 0) ok = false;
    }
    return ok;
}
#endif

int main(int argc, char *argv[]) {
    (void)argc; (void)argv;

#ifdef __PS4__
    /* Keep the last log lines if the app crashes. */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* Keep musl's anonymous mmap heap out of the small flexible-memory pool
       that Piglet needs for its textures and render targets. */
    if (!ps4_heap_init()) {
        printf("[MEM] Could not reserve a dedicated PS4 heap arena.\n");
        return 1;
    }
    size_t heap_size = 0, heap_used = 0, heap_peak = 0;
    int heap_kind = 0;
    ps4_heap_get_stats(&heap_size, &heap_used, &heap_peak, &heap_kind);
    printf("[MEM] Dedicated heap: %zu MiB (%s).\n", heap_size >> 20,
           heap_kind == 1 ? "system flexible memory" : "direct memory");

    if (!load_system_modules()) {
        printf("[SYS] A required system module could not be loaded.\n");
        return 1;
    }
#endif

    /*
     * Piglet owns the PS4 display and EGL window surface. Do not initialise
     * SDL's video backend or create an SDL window on PS4.
     */
#ifdef __PS4__
    const Uint32 sdl_flags = SDL_INIT_AUDIO | SDL_INIT_GAMECONTROLLER |
                             SDL_INIT_EVENTS | SDL_INIT_TIMER;
#else
    const Uint32 sdl_flags = SDL_INIT_VIDEO | SDL_INIT_AUDIO |
                             SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS |
                             SDL_INIT_TIMER;
#endif
    if (SDL_Init(sdl_flags) != 0) {
        printf("SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }

    App app;
    memset(&app, 0, sizeof(app));
    app.running = true;
    app.state = STATE_SHOWS;
    app.show_index = 0;
    app.episode_index = 0;

#ifndef __PS4__
    app.window = SDL_CreateWindow(APP_TITLE,
                                  SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                  SCREEN_W, SCREEN_H,
                                  SDL_WINDOW_SHOWN);
    if (!app.window) {
        printf("SDL_CreateWindow failed: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
#endif

#ifdef __PS4__
    if (!gfx_init(SCREEN_W, SCREEN_H)) {
        printf("[GFX] Piglet renderer initialization failed. Check the console log and install the matching runtime modules.\n");
        gfx_shutdown();
#ifndef __PS4__
        SDL_Quit();
#endif
        return 1;
    }
#else
    app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!app.renderer) {
        printf("SDL_CreateRenderer accelerated failed: %s\n", SDL_GetError());
        app.renderer = SDL_CreateRenderer(app.window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!app.renderer) {
        printf("SDL_CreateRenderer failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(app.window);
        SDL_Quit();
        return 1;
    }
#endif

    SDL_RendererInfo renderer_info;
    memset(&renderer_info, 0, sizeof(renderer_info));
    if (app.renderer && SDL_GetRendererInfo(app.renderer, &renderer_info) == 0) {
        printf("[RENDERER] %s flags=0x%08x max_texture=%dx%d\n",
               renderer_info.name ? renderer_info.name : "unknown",
               renderer_info.flags,
               renderer_info.max_texture_width,
               renderer_info.max_texture_height);
    } else if (app.renderer) {
        printf("[RENDERER] SDL_GetRendererInfo failed: %s\n", SDL_GetError());
    }

    if (!ui_init(&app.ui, app.renderer)) {
        printf("UI init failed (continuing without full UI)\n");
        /* continue; ui functions guard against missing font */
    }

    /* Open any already-connected controllers/joysticks. */
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) {
            SDL_GameController *gc = SDL_GameControllerOpen(i);
            if (gc) printf("[INPUT] Controller opened: %s\n", SDL_GameControllerName(gc));
        } else {
            SDL_Joystick *js = SDL_JoystickOpen(i);
            if (js) printf("[INPUT] Joystick opened: %s\n", SDL_JoystickName(js));
        }
    }

    load_show_cover(&app);

    diag_start();

    while (app.running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            handle_input(&app, &e);
        }

        /* Update player if active. */
        const Uint32 frame_start = SDL_GetTicks();
        diag_heartbeat();
        diag_stage(DIAG_MAIN, "player update");

        if (app.state == STATE_PLAYING && app.player.active && !app.player.failed) {
            player_update(&app.player);
            if (app.player.eof &&
                SDL_GetTicks() - app.player.eof_ticks >= 5000) {
                stop_episode(&app);
            }
        }

        /* Ensure cover/thumbnail loaded for menu states (also handles back from player). */
        if (app.state == STATE_SHOWS && !app.show_cover) load_show_cover(&app);
        if (app.state == STATE_EPISODES && !app.episode_thumb) load_episode_thumb(&app);

        diag_stage(DIAG_MAIN, "drawing");
        render(&app);
        diag_stage(DIAG_MAIN, "events");

        /* Swap interval is 0: never submit faster than the display refreshes. */
        const Uint32 spent = SDL_GetTicks() - frame_start;
        SDL_Delay(spent < 16 ? 16 - spent : 1);
    }

    player_close(&app.player);
    unload_textures(&app);
    ui_destroy(&app.ui);

    if (app.renderer) SDL_DestroyRenderer(app.renderer);
    gfx_shutdown();
    if (app.window) SDL_DestroyWindow(app.window);
    SDL_Quit();
    return 0;
}
