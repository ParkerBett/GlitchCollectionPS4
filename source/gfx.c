#ifdef __PS4__
/* Select OpenOrbis native EGL window types before SDL can include eglplatform.h. */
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
#include <unistd.h>

static EGLDisplay s_display = EGL_NO_DISPLAY;
static EGLSurface s_surface = EGL_NO_SURFACE;
static EGLContext s_context = EGL_NO_CONTEXT;
static GLuint s_program, s_vbo;
static GLint s_position, s_texcoord, s_resolution, s_color, s_textured, s_sampler;
static int s_width, s_height;

static int load_module(const char *path) {
    int start_result = 0;
    int handle = (int)sceKernelLoadStartModule(path, 0, NULL, 0, NULL, &start_result);
    if (handle < 0) printf("[GFX] Could not load %s: 0x%08x\n", path, (unsigned int)handle);
    else printf("[GFX] Loaded %s\n", path);
    return handle;
}

static bool load_piglet_modules(void) {
    const char *sandbox = sceKernelGetFsSandboxRandomWord();
    char sandbox_dir[256] = {0};
    if (sandbox && sandbox[0]) {
        snprintf(sandbox_dir, sizeof(sandbox_dir), "/%s/common/lib", sandbox);
    }

    /*
     * OpenOrbis's Piglet sample loads the precompiled shader table, not
     * libSceShaccVSH. Try the app package first, then the console's common
     * module locations. Do not use access()/stat() here: attempt the module
     * load directly and report the kernel's result instead.
     */
    const char *dirs[] = {
        "/app0/sce_module",
        sandbox_dir,
        "/data/self/system/common/lib"
    };

    for (unsigned i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        if (!dirs[i][0]) continue;

        char piglet[320], shaders[320];
        snprintf(piglet, sizeof(piglet), "%s/libScePigletv2VSH.sprx", dirs[i]);
        snprintf(shaders, sizeof(shaders), "%s/libScePrecompiledShaders.sprx", dirs[i]);

        printf("[GFX] Trying Piglet modules in %s\\n", dirs[i]);
        int p = load_module(piglet);
        if (p < 0) continue;

        int s = load_module(shaders);
        if (s >= 0) {
            printf("[GFX] Piglet runtime modules loaded.\\n");
            return true;
        }

        printf("[GFX] Precompiled shader module unavailable; unloading Piglet.\\n");
        int stop_result = 0;
        sceKernelStopUnloadModule(p, 0, NULL, 0, NULL, &stop_result);
    }

    printf("[GFX] Piglet runtime modules unavailable. Install matching\\n"
           "libScePigletv2VSH.sprx and libScePrecompiledShaders.sprx files\\n"
           "in app0/sce_module or a supported console module directory.\\n");
    return false;
}

static GLuint compile_shader(GLenum type, const char *source) {
    GLuint shader = glCreateShader(type);
    glShaderSource(shader, 1, &source, NULL);
    glCompileShader(shader);
    GLint ok = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetShaderInfoLog(shader, sizeof(log) - 1, NULL, log);
        printf("[GFX] Shader compile failed: %s\n", log);
        glDeleteShader(shader);
        return 0;
    }
    return shader;
}

static bool create_program(void) {
    static const char *vs =
        "attribute vec2 a_position; attribute vec2 a_texcoord; varying vec2 v_uv; uniform vec2 u_resolution;"
        "void main(){ vec2 p=vec2(a_position.x/u_resolution.x*2.0-1.0,1.0-a_position.y/u_resolution.y*2.0);"
        "gl_Position=vec4(p,0.0,1.0); v_uv=a_texcoord; }";
    static const char *fs =
        "precision mediump float; varying vec2 v_uv; uniform sampler2D u_texture;"
        "uniform vec4 u_color; uniform float u_textured;"
        "void main(){ vec4 t=texture2D(u_texture,v_uv); gl_FragColor=mix(u_color,t,u_textured); }";
    GLuint v = compile_shader(GL_VERTEX_SHADER, vs);
    GLuint f = compile_shader(GL_FRAGMENT_SHADER, fs);
    if (!v || !f) return false;
    s_program = glCreateProgram();
    glAttachShader(s_program, v);
    glAttachShader(s_program, f);
    glBindAttribLocation(s_program, 0, "a_position");
    glBindAttribLocation(s_program, 1, "a_texcoord");
    glLinkProgram(s_program);
    glDeleteShader(v);
    glDeleteShader(f);
    GLint ok = GL_FALSE;
    glGetProgramiv(s_program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[1024] = {0};
        glGetProgramInfoLog(s_program, sizeof(log) - 1, NULL, log);
        printf("[GFX] Program link failed: %s\n", log);
        glDeleteProgram(s_program);
        s_program = 0;
        return false;
    }
    s_position = 0;
    s_texcoord = 1;
    s_resolution = glGetUniformLocation(s_program, "u_resolution");
    s_color = glGetUniformLocation(s_program, "u_color");
    s_textured = glGetUniformLocation(s_program, "u_textured");
    s_sampler = glGetUniformLocation(s_program, "u_texture");
    glGenBuffers(1, &s_vbo);
    return s_vbo != 0;
}

bool gfx_init(int width, int height) {
    s_width = width;
    s_height = height;
    if (!load_piglet_modules()) return false;

    /* Conservative memory allocation: keep room for FFmpeg/dav1d in the app heap. */
    const uint64_t video_sizes[] = { 128ull << 20, 128ull << 20, 96ull << 20 };
    const uint64_t system_sizes[] = { 64ull << 20, 64ull << 20, 64ull << 20 };
    const uint64_t flexible_sizes[] = { 64ull << 20, 48ull << 20, 32ull << 20 };

    for (int i = 0; i < 3 && s_display == EGL_NO_DISPLAY; ++i) {
        OrbisPglConfig cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.size = sizeof(cfg);
        cfg.flags = ORBIS_PGL_FLAGS_USE_COMPOSITE_EXT | ORBIS_PGL_FLAGS_USE_FLEXIBLE_MEMORY | 0x60;
        cfg.processOrder = 1;
        cfg.systemSharedMemorySize = system_sizes[i];
        cfg.videoSharedMemorySize = video_sizes[i];
        cfg.maxMappedFlexibleMemory = flexible_sizes[i];
        cfg.drawCommandBufferSize = 1u << 20;
        cfg.lcueResourceBufferSize = 1u << 20;
        cfg.dbgPosCmd_0x40 = width;
        cfg.dbgPosCmd_0x44 = height;
        cfg.unk_0x5C = 2;
        if (!scePigletSetConfigurationVSH(&cfg)) {
            printf("[GFX] Piglet configuration %d rejected.\n", i);
            continue;
        }
        s_display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (s_display == EGL_NO_DISPLAY) printf("[GFX] eglGetDisplay failed for memory profile %d (0x%x).\n", i, eglGetError());
    }
    if (s_display == EGL_NO_DISPLAY) return false;

    EGLint major = 0, minor = 0;
    if (!eglInitialize(s_display, &major, &minor) || !eglBindAPI(EGL_OPENGL_ES_API)) {
        printf("[GFX] EGL initialization failed: 0x%x\n", eglGetError());
        return false;
    }
    eglSwapInterval(s_display, 0);

    const EGLint attrs[] = {
        EGL_RED_SIZE,8, EGL_GREEN_SIZE,8, EGL_BLUE_SIZE,8, EGL_ALPHA_SIZE,8,
        EGL_DEPTH_SIZE,0, EGL_STENCIL_SIZE,0, EGL_SAMPLE_BUFFERS,0, EGL_SAMPLES,0,
        EGL_RENDERABLE_TYPE,EGL_OPENGL_ES2_BIT, EGL_SURFACE_TYPE,EGL_WINDOW_BIT, EGL_NONE
    };
    EGLConfig config;
    EGLint count = 0;
    if (!eglChooseConfig(s_display, attrs, &config, 1, &count) || count < 1) {
        printf("[GFX] No compatible EGL config: 0x%x\n", eglGetError());
        return false;
    }

    OrbisPglWindow window;
    memset(&window, 0, sizeof(window));
    window.uID = 0;
    window.uWidth = (uint32_t)width;
    window.uHeight = (uint32_t)height;
    const EGLint win_attrs[] = { EGL_RENDER_BUFFER, EGL_BACK_BUFFER, EGL_NONE };
    s_surface = eglCreateWindowSurface(s_display, config, &window, win_attrs);
    const EGLint ctx_attrs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    s_context = eglCreateContext(s_display, config, EGL_NO_CONTEXT, ctx_attrs);
    if (s_surface == EGL_NO_SURFACE || s_context == EGL_NO_CONTEXT ||
        !eglMakeCurrent(s_display, s_surface, s_surface, s_context)) {
        printf("[GFX] EGL context creation failed: 0x%x\n", eglGetError());
        return false;
    }

    printf("[GFX] EGL %d.%d, GL=%s, renderer=%s\n", major, minor,
           (const char *)glGetString(GL_VERSION), (const char *)glGetString(GL_RENDERER));
    if (!create_program()) return false;
    glViewport(0, 0, width, height);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    return true;
}

bool gfx_is_hardware(void) { return true; }

void gfx_shutdown(void) {
    if (s_vbo) { glDeleteBuffers(1, &s_vbo); s_vbo = 0; }
    if (s_program) { glDeleteProgram(s_program); s_program = 0; }
    if (s_display != EGL_NO_DISPLAY) {
        eglMakeCurrent(s_display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (s_surface != EGL_NO_SURFACE) eglDestroySurface(s_display, s_surface);
        if (s_context != EGL_NO_CONTEXT) eglDestroyContext(s_display, s_context);
        eglTerminate(s_display);
    }
    s_surface = EGL_NO_SURFACE;
    s_context = EGL_NO_CONTEXT;
    s_display = EGL_NO_DISPLAY;
}

static void draw_quad(float x, float y, float w, float h, GLuint tex, SDL_Color color, bool textured) {
    const GLfloat verts[] = {
        x,   y,   0,0,  x+w, y,   1,0,
        x,   y+h, 0,1,  x+w, y+h, 1,1
    };
    glUseProgram(s_program);
    glUniform2f(s_resolution, (float)s_width, (float)s_height);
    glUniform4f(s_color, color.r/255.0f, color.g/255.0f, color.b/255.0f, color.a/255.0f);
    glUniform1f(s_textured, textured ? 1.0f : 0.0f);
    glUniform1i(s_sampler, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glBindBuffer(GL_ARRAY_BUFFER, s_vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STREAM_DRAW);
    glEnableVertexAttribArray((GLuint)s_position);
    glEnableVertexAttribArray((GLuint)s_texcoord);
    glVertexAttribPointer((GLuint)s_position, 2, GL_FLOAT, GL_FALSE, 4*sizeof(GLfloat), (const void*)0);
    glVertexAttribPointer((GLuint)s_texcoord, 2, GL_FLOAT, GL_FALSE, 4*sizeof(GLfloat), (const void*)(2*sizeof(GLfloat)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisableVertexAttribArray((GLuint)s_position);
    glDisableVertexAttribArray((GLuint)s_texcoord);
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
    eglSwapBuffers(s_display, s_surface);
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
    if(t->gl)glDeleteTextures(1,&t->gl);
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
