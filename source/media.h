#ifndef MEDIA_H
#define MEDIA_H

#define APP_TITLE "Glitch Collection"
#define SCREEN_W 1920
#define SCREEN_H 1080

#define ASSETS_ROOT "/app0/assets"
#define THUMBS_ROOT ASSETS_ROOT "/images/thumbnails"
#define VIDEOS_ROOT ASSETS_ROOT "/videos"

typedef struct {
    const char *name;
    const char *folder;
    int episode_count;
} Show;

static const Show SHOWS[] = {
    { "The Amazing Digital Circus", "amazing_digital_circus", 9 },
    { "Murder Drones",              "murder_drones",          8 },
};

#define SHOW_COUNT ((int)(sizeof(SHOWS) / sizeof(SHOWS[0])))

#endif
