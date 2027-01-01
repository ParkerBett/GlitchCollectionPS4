# PS4 GPU renderer migration

## Goal

Replace the PS4 SDL software-renderer path with a native Piglet OpenGL ES 2.0 renderer while keeping SDL for application events, controller input, audio, and timing. Keep the existing SDL renderer for non-PS4 builds.

This is a renderer migration, not an SDL renderer-flag change. The OpenOrbis SDL2 build currently used by this project does not expose an accelerated renderer.

## Reference implementation

The PS4 Ship of Harkinian port uses this split:

- SDL2 is built with the dummy video driver and remains responsible for events, timing, and controller APIs.
- Piglet provides EGL 1.4 and OpenGL ES 2.0.
- The app owns EGL display, surface, and context creation outside SDL.
- Rendering uses GLES 2.0-compatible GLSL ES 1.00 shaders.

Reference: https://github.com/alechurri/shipofharkinian-ps4/blob/main/docs/TECHNICAL.md

OpenOrbis also includes a Piglet sample:
https://github.com/OpenOrbis/OpenOrbis-PS4-Toolchain/tree/master/samples/piglet/piglet

## Runtime requirements

The app needs a matching pair of Sony runtime modules:

- `libScePigletv2VSH.sprx`
- `libScePrecompiledShaders.sprx`

These are not redistributable project dependencies. Do not add copies of these Sony binaries to this repository or its packages. The renderer should load the pair from the app's `sce_module` directory or a supported console module directory and report a clear startup error if either module is unavailable.

The modules must match. The precompiled shader table is a required runtime dependency and must expose the shader entries used by the renderer.

## Integration plan

1. Add a PS4-only Piglet/EGL bootstrap. Load `libScePigletv2VSH.sprx` and `libScePrecompiledShaders.sprx`, configure Piglet, create an EGL window surface and GLES2 context, and log the GL vendor/renderer/version.
2. Keep SDL's existing renderer path for PC builds. On PS4, SDL must not be relied on for drawing.
3. Add a small renderer abstraction for rectangles, text glyphs, images, and video frames. Retail Piglet uses PSSL binaries from the precompiled shader table; load the `texmap/v_2.vert` and `texmap/f_2.frag` entries with `glShaderBinary` rather than compiling GLSL source at runtime. Avoid VAOs, GLES3-only calls, and unsupported framebuffer operations.
4. Upload decoded image surfaces to GL textures. Upload video frames to a persistent GL texture rather than creating SDL streaming textures.
5. Route menu and player drawing through the renderer abstraction and swap the Piglet EGL surface once per frame.
6. Preserve the existing input and audio paths initially. Audio scheduling and decoder throughput remain separate follow-up work.

## Memory and performance cautions

Piglet configuration consumes PS4 graphics memory. The current configuration uses 128 MiB system shared, 512 MiB video shared, 236 MiB flexible memory, and 4 MiB command buffers. This follows the configuration reported as working on real PS4 hardware by the Ship of Harkinian PS4 port.

**The heap must also be separated from Piglet's flexible-memory pool.** OpenOrbis musl obtains anonymous `mmap()` allocations from the application's small flexible-memory pool by default. Piglet uses that same pool for textures and render targets, so merely copying Piglet's configuration is not sufficient: `eglGetDisplay()` can still fail with "Out of memory". The PS4-only `source/ps4_heap.c` overrides anonymous read/write `mmap()` allocations and serves them from a dedicated 1 GiB system-flexible-memory arena, with a direct-memory fallback. It is initialized before SDL. This keeps ordinary C/FFmpeg allocations out of the flexible-memory pool Piglet needs. The arena strategy is based on the hardware notes and heap implementation used by the Ship of Harkinian PS4 port.

The larger 250 MiB system-shared allocation in the OpenOrbis sample is not used. Revisit allocations if FFmpeg/dav1d later encounters memory pressure. A 1920x1080 RGBA video frame is approximately 8 MiB before extra copies.

Use swap interval 0 initially. Piglet ports have reported problematic or excessive blocking with interval 1 on some firmware/configuration combinations. Frame pacing can be added separately once rendering is stable.

## Acceptance checks

- Startup log identifies Piglet as the GL renderer and reports an OpenGL ES 2.0 context.
- No SDL software-renderer fallback is used on PS4.
- Both menus, artwork, and the video frame render correctly.
- Controller navigation and exit remain functional.
- PC builds continue using the existing SDL renderer.
- No Sony runtime modules are bundled or redistributed.

## Video playback

`source/player.c` runs demux, audio decode and video decode/convert on separate
threads. Audio is the master clock, and late video frames are dropped. Only the
main thread makes GL calls.

The console log prints a `[PERF]` line every two seconds during playback: shown
and decoded frame rates, dropped frames, time per frame for decode wait, colour
conversion and upload, and queued audio. Use it to find the bottleneck before
tuning `VIDEO_DECODE_THREADS`.
