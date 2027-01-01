#ifdef __PS4__
#ifndef __PIGLET__
#define __PIGLET__ 1
#endif
#endif

#include "gfx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef __PS4__
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <orbis/libkernel.h>
#include <orbis/Pigletv2VSH.h>

typedef struct {
    const char *ident;
    unsigned char hash[16];
    uint64_t len;
    unsigned char *code;
} OrbisShaderBlob;

/* Exported by libScePrecompiledShaders, linked by the Makefile. */
extern OrbisShaderBlob scePrecompiledShaderEntries[];

static EGLDisplay s_display = EGL_NO_DISPLAY;
static EGLSurface s_surface = EGL_NO_SURFACE;
static EGLContext s_context = EGL_NO_CONTEXT;
static bool s_egl_initialized;
static bool s_gl_ready;
static GLuint s_program;
static GLuint s_vbo;
#define MAX_COLOURS 32
static GLuint s_colour_tex[MAX_COLOURS];
static uint32_t s_colour_key[MAX_COLOURS];
static int s_colour_count, s_colour_next;
static GLint s_position;
static GLint s_sampler;
static GLint s_model;
static GLint s_projection;
static GLint s_texture_space;
static GLint s_opacity;
static int s_width, s_height;

static int load_module(const char *path) {
    int start_result = 0;
    int handle = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, &start_result);
    if (handle < 0) printf("[GFX] Could not load %s: 0x%08x (start 0x%08x)\n", path,
                           (unsigned int)handle, (unsigned int)start_result);
    else printf("[GFX] Loaded %s (start 0x%08x)\n", path, (unsigned int)start_result);
    return handle;
}

static bool load_piglet_modules(void) {
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    char module_dir[256] = {0};
    if (sandbox && sandbox[0]) {
        snprintf(module_dir, sizeof(module_dir), "/%s/common/lib", sandbox);
    }

    /* This is the module layout used by the official OpenOrbis Piglet sample. */
    const char *dirs[] = { module_dir, "/app0/sce_module", "/data/self/system/common/lib" };
    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        if (!dirs[i][0]) continue;
        char piglet[320], shaders[320];
        snprintf(piglet, sizeof(piglet), "%s/libScePigletv2VSH.sprx", dirs[i]);
        snprintf(shaders, sizeof(shaders), "%s/libScePrecompiledShaders.sprx", dirs[i]);
        printf("[GFX] Trying Piglet runtime directory: %s\n", dirs[i]);

        int p = load_module(piglet);
        if (p < 0) continue;
        int s = load_module(shaders);
        if (s >= 0) {
            printf("[GFX] Piglet runtime modules loaded.\n");
            return true;
        }

        int stop_result = 0;
        sceKernelStopUnloadModule(p, 0, NULL, 0, NULL, &stop_result);
    }

    printf("[GFX] Required Piglet runtime modules unavailable.\n");
    return false;
}

static const OrbisShaderBlob *find_precompiled_shader(const char *name) {
    if (!name) return NULL;
    for (const OrbisShaderBlob *entry = scePrecompiledShaderEntries;
         entry->ident != NULL; ++entry) {
        if (strcmp(entry->ident, name) == 0) return entry;
    }
    return NULL;
}

static bool create_program(void) {
    /*
     * Retail Piglet uses PSSL binaries from the precompiled shader table.
     * These WebKit texture shaders are the pair used by OpenOrbis's sample.
     */
    const OrbisShaderBlob *vertex = find_precompiled_shader("texmap/v_2.vert");
    const OrbisShaderBlob *fragment = find_precompiled_shader("texmap/f_2.frag");
    if (!vertex || !fragment || !vertex->code || !fragment->code ||
        vertex->len == 0 || fragment->len == 0 ||
        vertex->len > INT32_MAX || fragment->len > INT32_MAX) {
        printf("[GFX] Required precompiled texmap shaders were not found.\n");
        return false;
    }

    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    if (!vs || !fs) {
        printf("[GFX] glCreateShader failed (0x%x).\n", glGetError());
        if (vs) glDeleteShader(vs);
        if (fs) glDeleteShader(fs);
        return false;
    }

    glShaderBinary(1, &vs, 0, vertex->code, (GLsizei)vertex->len);
    GLenum error = glGetError();
    if (error != GL_NO_ERROR) {
        printf("[GFX] Vertex PSSL load failed: 0x%x\n", error);
        glDeleteShader(vs); glDeleteShader(fs);
        return false;
    }
    glShaderBinary(1, &fs, 0, fragment->code, (GLsizei)fragment->len);
    error = glGetError();
    if (error != GL_NO_ERROR) {
        printf("[GFX] Fragment PSSL load failed: 0x%x\n", error);
        glDeleteShader(vs); glDeleteShader(fs);
        return false;
    }

    s_program = glCreateProgram();
    if (!s_program) {
        printf("[GFX] glCreateProgram failed (0x%x).\n", glGetError());
        glDeleteShader(vs); glDeleteShader(fs);
        return false;
    }
    glAttachShader(s_program, vs);
    glAttachShader(s_program, fs);
    glLinkProgram(s_program);
    error = glGetError();
    glDeleteShader(vs);
    glDeleteShader(fs);
    if (error != GL_NO_ERROR) {
        printf("[GFX] PSSL program link failed: 0x%x\n", error);
        glDeleteProgram(s_program);
        s_program = 0;
        return false;
    }

    s_position = glGetAttribLocation(s_program, "a_vertex");
    s_model = glGetUniformLocation(s_program, "u_modelViewMatrix");
    s_projection = glGetUniformLocation(s_program, "u_projectionMatrix");
    s_texture_space = glGetUniformLocation(s_program, "u_textureSpaceMatrix");
    s_sampler = glGetUniformLocation(s_program, "s_sampler");
    s_opacity = glGetUniformLocation(s_program, "u_opacity");
    if (s_position < 0 || s_model < 0 || s_projection < 0 ||
        s_texture_space < 0 || s_sampler < 0 || s_opacity < 0) {
        printf("[GFX] Precompiled texmap shader interface is incomplete.\n");
        glDeleteProgram(s_program);
        s_program = 0;
        return false;
    }

    /* The quad never changes: upload it once. */
    static const GLfloat vertices[] = {
        0,0, 0,0,
        1,0, 1,0,
        0,1, 0,1,
        1,1, 1,1
    };
    glGenBuffers(1, &s_vbo);
    if (!s_vbo) {
        printf("[GFX] Failed to create the vertex buffer.\n");
        return false;
    }
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    return glGetError() == GL_NO_ERROR;
}

static GLuint colour_texture(SDL_Color c) {
    const uint32_t key = (uint32_t)c.r << 24 | (uint32_t)c.g << 16 | (uint32_t)c.b << 8 | c.a;
    for (int i = 0; i < s_colour_count; i++)
        if (s_colour_key[i] == key) return s_colour_tex[i];

    int slot;
    if (s_colour_count < MAX_COLOURS) {
        slot = s_colour_count++;
    } else {
        slot = s_colour_next;
        s_colour_next = (s_colour_next + 1) % MAX_COLOURS;
        glDeleteTextures(1, &s_colour_tex[slot]);
    }
    const GLubyte pixel[4] = {c.r, c.g, c.b, c.a};
    glGenTextures(1, &s_colour_tex[slot]);
    glBindTexture(GL_TEXTURE_2D, s_colour_tex[slot]);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    s_colour_key[slot] = key;
    return s_colour_tex[slot];
}

bool gfx_init(int width, int height) {
    s_width = width;
    s_height = height;
    if (!load_piglet_modules()) return false;

    /*
     * Use the smaller allocation validated by the Ship of Harkinian PS4 port.
     * The OpenOrbis sample's 250 MiB system pool exhausts the direct-memory
     * budget available to this application category on real hardware.
     */
    OrbisPglConfig cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.size = sizeof(cfg);
    cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT |
                ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
    cfg.processOrder = 1;
    cfg.systemSharedMemorySize = 128ull * 1024ull * 1024ull;
    cfg.videoSharedMemorySize = 512ull * 1024ull * 1024ull;
    cfg.maxMappedFlexibleMemory = 236ull * 1024ull * 1024ull;
    cfg.drawCommandBufferSize = 4u << 20;
    cfg.lcueResourceBufferSize = 1u << 20;
    cfg.dbgPosCmd_0x40 = width;
    cfg.dbgPosCmd_0x44 = height;
    cfg.dbgPosCmd_0x48 = 0;
    cfg.dbgPosCmd_0x4C = 0;
    cfg.unk_0x5C = 2;

    if (!scePigletSetConfigurationVSH(&cfg)) {
        printf("[GFX] scePigletSetConfigurationVSH failed.\n");
        return false;
    }
    s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (s_display == EGL_NO_DISPLAY) {
        printf("[GFX] eglGetDisplay failed: 0x%x\n", eglGetError());
        return false;
    }

    EGLint major = 0, minor = 0;
    if (!eglInitialize(s_display, &major, &minor)) {
        printf("[GFX] eglInitialize failed: 0x%x\n", eglGetError());
        return false;
    }
    s_egl_initialized = true;
    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        printf("[GFX] eglBindAPI failed: 0x%x\n", eglGetError());
        return false;
    }
    if (!eglSwapInterval(s_display, 0)) {
        printf("[GFX] eglSwapInterval failed: 0x%x\n", eglGetError());
        return false;
    }

    const EGLint attrs[] = {
        EGL_RED_SIZE,8, EGL_GREEN_SIZE,8, EGL_BLUE_SIZE,8, EGL_ALPHA_SIZE,8,
        EGL_DEPTH_SIZE,0, EGL_STENCIL_SIZE,0, EGL_SAMPLE_BUFFERS,0, EGL_SAMPLES,0,
        EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE,EGL_WINDOW_BIT, EGL_NONE
    };
    EGLConfig config;
    EGLint count = 0;
    if (!eglChooseConfig(s_display, attrs, &config, 1, &count) || count < 1) {
        printf("[GFX] eglChooseConfig failed: 0x%x (configs=%d)\n", eglGetError(), count);
        return false;
    }

    OrbisPglWindow window = {0, (uint32_t)width, (uint32_t)height};
    const EGLint win_attrs[] = { EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE };
    s_surface = eglCreateWindowSurface(s_display, config, &window, win_attrs);
    if (s_surface == EGL_NO_SURFACE) {
        printf("[GFX] eglCreateWindowSurface failed: 0x%x\n", eglGetError());
        return false;
    }
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    s_context = eglCreateContext(s_display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (s_context == EGL_NO_CONTEXT) {
        printf("[GFX] eglCreateContext failed: 0x%x\n", eglGetError());
        return false;
    }
    if (!eglMakeCurrent(s_display, s_surface, s_surface, s_context)) {
        printf("[GFX] eglMakeCurrent failed: 0x%x\n", eglGetError());
        return false;
    }
    s_gl_ready = true;

    printf("[GFX] EGL %d.%d, GL=%s, renderer=%s\n", major, minor,
           (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER));
    if (!create_program()) return false;

    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return glGetError() == GL_NO_ERROR;
}

bool gfx_is_hardware(void) { return true; }

void gfx_shutdown(void) {
    /* GL calls are only legal after a context was made current. */
    if (s_gl_ready) {
        if (s_vbo) glDeleteBuffers(1, &s_vbo);
        if (s_colour_count) glDeleteTextures(s_colour_count, s_colour_tex);
        s_colour_count = s_colour_next = 0;
        if (s_program) glDeleteProgram(s_program);
        s_vbo = s_program = 0;
    }
    if (s_egl_initialized) {
        eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (s_surface != EGL_NO_SURFACE) eglDestroySurface(s_display, s_surface);
        if (s_context != EGL_NO_CONTEXT) eglDestroyContext(s_display, s_context);
        eglTerminate(s_display);
    }
    s_gl_ready = false;
    s_egl_initialized = false;
    s_surface = EGL_NO_SURFACE;
    s_context = EGL_NO_CONTEXT;
    s_display = EGL_NO_DISPLAY;
}

static void draw_quad(float x, float y, float w, float h, GLuint tex, SDL_Color color, bool textured) {
    if (!s_gl_ready || !s_program || w <= 0.0f || h <= 0.0f) return;
    const GLfloat model[16] = {
        w,0,0,0, 0,h,0,0, 0,0,1,0, x,y,0,1
    };
    const GLfloat projection[16] = {
        2.0f/s_width,0,0,0,
        0,-2.0f/s_height,0,0,
        0,0,-1,0,
        -1,1,0,1
    };
    const GLfloat identity[16] = {
        1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1
    };

    if (!textured) tex = colour_texture(color);

    glUseProgram(s_program);
    glUniformMatrix4fv(s_model, 1, GL_FALSE, model);
    glUniformMatrix4fv(s_projection, 1, GL_FALSE, projection);
    glUniformMatrix4fv(s_texture_space, 1, GL_FALSE, identity);
    glUniform1f(s_opacity, 1.0f);
    glUniform1i(s_sampler, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glEnableVertexAttribArray((GLuint)s_position);
    glVertexAttribPointer((GLuint)s_position, 4, GL_FLOAT, GL_FALSE, 4*sizeof(GLfloat), (const void *)0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray((GLuint)s_position);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
}
#else
bool gfx_init(int width, int height) { (void)width; (void)height; return true; }
bool gfx_is_hardware(void) { return false; }
void gfx_shutdown(void) {}
#endif

void gfx_begin_frame(SDL_Renderer *renderer, SDL_Color clear) {
#ifdef __PS4__
    (void)renderer;
    glViewport(0, 0, s_width, s_height);
    glClearColor(clear.r/255.0f, clear.g/255.0f, clear.b/255.0f, clear.a/255.0f);
    glClear(GL_COLOR_BUFFER_BIT);
#else
    SDL_SetRenderDrawColor(renderer, clear.r, clear.g, clear.b, clear.a);
    SDL_RenderClear(renderer);
#endif
}

void gfx_present(SDL_Renderer *renderer) {
#ifdef __PS4__
    (void)renderer;
    if (s_egl_initialized && s_surface != EGL_NO_SURFACE) eglSwapBuffers(s_display, s_surface);
#else
    SDL_RenderPresent(renderer);
#endif
}

void gfx_draw_rect(SDL_Renderer *renderer, int x, int y, int w, int h, SDL_Color color) {
    if (w <= 0 || h <= 0) return;
#ifdef __PS4__
    (void)renderer;
    draw_quad((float)x, (float)y, (float)w, (float)h, 0, color, false);
#else
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, color.r, color.g, color.b, color.a);
    SDL_Rect r = {x,y,w,h};
    SDL_RenderFillRect(renderer, &r);
#endif
}

void gfx_draw_rect_outline(SDL_Renderer *renderer, int x, int y, int w, int h, int thickness, SDL_Color color) {
    for (int i=0;i<thickness;i++) {
        int rw=w-i*2, rh=h-i*2;
        if (rw<=0 || rh<=0) break;
        gfx_draw_rect(renderer,x+i,y+i,rw,thickness,color);
        gfx_draw_rect(renderer,x+i,y+rh-thickness,rw,thickness,color);
        gfx_draw_rect(renderer,x+i,y+i,thickness,rh,color);
        gfx_draw_rect(renderer,x+rw-thickness,y+i,thickness,rh,color);
    }
}

GfxTexture *gfx_texture_from_surface(SDL_Renderer *renderer, SDL_Surface *surface) {
    if (!surface) return NULL;
    GfxTexture *t=(GfxTexture*)calloc(1,sizeof(*t));
    if (!t) return NULL;
    t->width=surface->w; t->height=surface->h;
#ifdef __PS4__
    (void)renderer;
    SDL_Surface *rgba=SDL_ConvertSurfaceFormat(surface,SDL_PIXELFORMAT_RGBA32,0);
    if (!rgba) { free(t); return NULL; }
    size_t pitch=(size_t)rgba->w*4, bytes=pitch*(size_t)rgba->h;
    unsigned char *packed=(unsigned char*)malloc(bytes);
    if (!packed) { SDL_FreeSurface(rgba); free(t); return NULL; }
    for(int y=0;y<rgba->h;y++) memcpy(packed+(size_t)y*pitch,(unsigned char*)rgba->pixels+(size_t)y*rgba->pitch,pitch);
    glGenTextures(1,&t->gl); glBindTexture(GL_TEXTURE_2D,t->gl);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,rgba->w,rgba->h,0,GL_RGBA,GL_UNSIGNED_BYTE,packed);
    free(packed); SDL_FreeSurface(rgba);
    if (!t->gl || glGetError()!=GL_NO_ERROR) { if(t->gl)glDeleteTextures(1,&t->gl); free(t); return NULL; }
#else
    t->sdl=SDL_CreateTextureFromSurface(renderer,surface);
    if(!t->sdl){free(t);return NULL;}
#endif
    return t;
}

GfxTexture *gfx_texture_create_streaming(SDL_Renderer *renderer, int width, int height) {
    if(width<=0||height<=0)return NULL;
    GfxTexture *t=(GfxTexture*)calloc(1,sizeof(*t));
    if(!t)return NULL;
    t->width=width;t->height=height;
#ifdef __PS4__
    (void)renderer;
    glGenTextures(1,&t->gl);glBindTexture(GL_TEXTURE_2D,t->gl);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,width,height,0,GL_RGBA,GL_UNSIGNED_BYTE,NULL);
    if(!t->gl||glGetError()!=GL_NO_ERROR){if(t->gl)glDeleteTextures(1,&t->gl);free(t);return NULL;}
#else
    t->sdl=SDL_CreateTexture(renderer,SDL_PIXELFORMAT_RGBA32,SDL_TEXTUREACCESS_STREAMING,width,height);
    if(!t->sdl){free(t);return NULL;}
#endif
    return t;
}

bool gfx_texture_update_rgba(GfxTexture *t,const void *pixels,int pitch) {
    if(!t||!pixels||pitch<t->width*4)return false;
#ifdef __PS4__
    glBindTexture(GL_TEXTURE_2D,t->gl);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    if(pitch==t->width*4) glTexSubImage2D(GL_TEXTURE_2D,0,0,0,t->width,t->height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    else {
        unsigned char *packed=(unsigned char*)malloc((size_t)t->width*t->height*4);
        if(!packed)return false;
        for(int y=0;y<t->height;y++)memcpy(packed+(size_t)y*t->width*4,(const unsigned char*)pixels+(size_t)y*pitch,(size_t)t->width*4);
        glTexSubImage2D(GL_TEXTURE_2D,0,0,0,t->width,t->height,GL_RGBA,GL_UNSIGNED_BYTE,packed);
        free(packed);
    }
    return glGetError()==GL_NO_ERROR;
#else
    return SDL_UpdateTexture(t->sdl,NULL,pixels,pitch)==0;
#endif
}

void gfx_texture_destroy(GfxTexture *t) {
    if(!t)return;
#ifdef __PS4__
    if(t->gl && s_gl_ready)glDeleteTextures(1,&t->gl);
#else
    if(t->sdl)SDL_DestroyTexture(t->sdl);
#endif
    free(t);
}
void gfx_texture_size(const GfxTexture *t,int *w,int *h){if(w)*w=t?t->width:0;if(h)*h=t?t->height:0;}
void gfx_texture_draw(SDL_Renderer *renderer,const GfxTexture *t,SDL_Rect dst){
    if(!t)return;
#ifdef __PS4__
    (void)renderer;
    draw_quad((float)dst.x,(float)dst.y,(float)dst.w,(float)dst.h,t->gl,(SDL_Color){255,255,255,255},true);
#else
    SDL_RenderCopy(renderer,t->sdl,NULL,&dst);
#endif
}
