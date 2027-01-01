# Glitch Collection (PS4 Homebrew)

A PlayStation 4 homebrew application for watching shows produced by **Glitch Productions**, recreated from the Nintendo 3DS version of Glitch Collection.

Videos and artwork are bundled into the package under `/app0/assets`.

## Features

- Browse shows and episodes (3DS-style flow adapted for PS4).
- Display show and episode artwork.
- Play MP4 episodes with audio.
- Pause/resume playback.
- Seek forwards/backwards by 10 seconds.
- Progress bar and elapsed/total time display.
- DualShock 4 controller support (keyboard supported for PC testing builds).

## Included Shows

- **The Amazing Digital Circus** (9 episodes)
- **Murder Drones** (8 episodes)

## Controls (DualShock 4)

### Menus

| Control | Action |
|---|---|
| D-Pad Up/Down (or Left Stick) | Navigate |
| X (Cross) | Select / Play |
| O (Circle) | Back |
| OPTIONS | Exit app |

### Video Player

| Control | Action |
|---|---|
| X (Cross) | Pause / Resume |
| D-Pad Left / L1 | Seek backward 10 seconds |
| D-Pad Right / R1 | Seek forward 10 seconds |
| O (Circle) | Back to episode list |
| OPTIONS | Exit app |

Notes:
- Seeking is keyframe-based (like the 3DS version), so playback may resume slightly before the selected position.
- Episodes do **not** auto-play the next episode when finished.

## Project Layout

```text
GlitchCollectionPS4/
├── assets/
│   ├── images/
│   │   ├── logo glitch_prod.png
│   │   └── thumbnails/
│   │       ├── amazing_digital_circus/
│   │       │   ├── main.jpg
│   │       │   └── 1.jpg ... 9.jpg
│   │       └── murder_drones/
│   │           ├── main.jpg
│   │           └── 1.jpg ... 8.jpg
│   └── videos/
│       ├── amazing_digital_circus/
│       │   └── 1.mp4 ... 9.mp4
│       └── murder_drones/
│           └── 1.mp4 ... 8.mp4
├── include/                  (optional/local headers)
├── sce_sys/
│   ├── icon0.png             (app icon - placeholder copied from 3DS project)
│   ├── pic0.png              (banner/background - placeholder)
│   └── param.sfo             (required for PKG build; generate with OpenOrbis)
├── source/
│   ├── main.c                (app loop, menus, input, rendering)
│   ├── media.h               (show catalog / asset paths)
│   ├── player.c/.h           (FFmpeg decode + SDL audio/video playback)
│   └── ui.c/.h               (SDL2 rendering/text helpers)
├── Makefile
└── README.md
```

## Asset Conventions

- Show cover: `assets/images/thumbnails/<show>/main.jpg`
- Episode thumbnail: `assets/images/thumbnails/<show>/<episode>.jpg`
- Episode video: `assets/videos/<show>/<episode>.mp4`

Current show folder names:
- `amazing_digital_circus`
- `murder_drones`

## Requirements

- **OpenOrbis PS4 Toolchain** installed and `OO_PS4_TOOLCHAIN` set in your environment.
- OpenOrbis port libraries available in the toolchain (typical):
  - SDL2 / SDL2_image
  - FFmpeg libraries (`avformat`, `avcodec`, `avutil`, `swscale`, `swresample`)
  - zlib / bzip2
- Bundled `library/include` + `library/lib` contain the PS4 static FFmpeg port, `libdav1d`, and `sce_module/libc.prx` + `sce_module/libSceFios2.prx`.
- A PS4 running homebrew-enabled firmware (e.g. GoldHEN) for installation/testing.\n- For PS4 GPU rendering, the console must have a matching `libScePigletv2VSH.sprx` and `libSceShaccVSH.sprx` runtime pair available under `/data/self/system/common/lib`. These Sony modules are not included in this repository or package.

## Building

From an environment configured for OpenOrbis (Linux/WSL/MSYS2 depending on your setup):

```bash
make clean
make eboot
```

This produces:
- `build/GlitchCollection.elf`
- `bin/eboot.bin`

### Building a PKG

The Makefile includes a best-effort `pkg` target, but it requires `sce_sys/param.sfo`.

Generate `param.sfo` with OpenOrbis `PkgTool.Core` (adjust paths for your platform):

```bash
PkgTool.Core sfo_new sce_sys/param.sfo
PkgTool.Core sfo_setentry sce_sys/param.sfo APP_TYPE --type Integer --maxsize 4 --value 1
PkgTool.Core sfo_setentry sce_sys/param.sfo APP_VER --type Utf8 --maxsize 8 --value "01.00"
PkgTool.Core sfo_setentry sce_sys/param.sfo ATTRIBUTE --type Integer --maxsize 4 --value 0
PkgTool.Core sfo_setentry sce_sys/param.sfo CATEGORY --type Utf8 --maxsize 4 --value "gd"
PkgTool.Core sfo_setentry sce_sys/param.sfo CONTENT_ID --type Utf8 --maxsize 48 --value "IV0000-GLTC00001_00-GLITCHCOLL000001"
PkgTool.Core sfo_setentry sce_sys/param.sfo DOWNLOAD_DATA_SIZE --type Integer --maxsize 4 --value 0
PkgTool.Core sfo_setentry sce_sys/param.sfo SYSTEM_VER --type Integer --maxsize 4 --value 0
PkgTool.Core sfo_setentry sce_sys/param.sfo TITLE --type Utf8 --maxsize 128 --value "Glitch Collection"
PkgTool.Core sfo_setentry sce_sys/param.sfo TITLE_ID --type Utf8 --maxsize 12 --value "GLTC00001"
PkgTool.Core sfo_setentry sce_sys/param.sfo VERSION --type Utf8 --maxsize 8 --value "01.00"
```

Then:

```bash
make pkg
```

> Note: OpenOrbis packaging tool names/flags can vary by release. If `make pkg` fails, use the generated `eboot.bin` and package manually with your OpenOrbis version's recommended workflow.

## Installing / Running

1. Copy the generated `.pkg` to a USB drive or send it over the network.
2. Install it using a PS4 package installer (e.g. GoldHEN Package Installer).
3. Launch **Glitch Collection** from the PS4 home screen.

## Technical Notes

- Written in C.
- UI/input: SDL2 + SDL2_image with a built-in 5x7 bitmap font (no TTF dependency).\n- PS4 rendering: Piglet EGL + OpenGL ES 2.0; desktop builds retain the SDL renderer.
- JPEG artwork falls back to FFmpeg decoding when PS4 SDL2_image lacks JPEG support.
- Video/audio decode: FFmpeg (`libavformat`, `libavcodec`, `libswscale`, `libswresample`).
- Bundled videos are AV1 + Opus MP4s. The PS4 FFmpeg port's built-in `av1` decoder is hardware-accelerated only, so `third_party/dav1d-1.5.2` is cross-compiled for PS4 (`libdav1d.a`) and `third_party/ffmpeg_patch/libdav1d.c` registers FFmpeg's `libdav1d` software decoder in the local `libavcodec.a` codec list.
- Video is decoded to a persistent RGBA texture and presented with aspect-ratio-preserving letterboxing. On PS4, the texture and all UI drawing are handled by Piglet GLES2; SDL remains responsible for audio, events, input and timing.
- Audio is decoded/resampled to S16 stereo and queued to SDL audio.
- The 3DS version is used as the behavioral reference (menu flow, controls, no auto-next, keyframe seeking).

## Limitations

- Only the two bundled Glitch Productions shows are included.
- No automatic next-episode playback.
- Seeking is keyframe-based (may jump to nearest previous keyframe).
- Bundled media makes the package large.
- Software AV1 decoding at 1080p30 may be CPU-intensive on PS4.

## Credits

- Original 3DS app: Glitch Collection (ParkerBett).
- PS4 homebrew port/recreation: this project.
- Shows/content belong to Glitch Productions (media is bundled for this app as provided by the project owner).
