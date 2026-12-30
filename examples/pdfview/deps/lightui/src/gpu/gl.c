/* Runtime GLX / EGL / WGL and a texture compositor. SPDX-License-Identifier: Apache-2.0 */
#include "gpu_internal.h"
#if defined(LUI_ENABLE_OPENGL)
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#undef MemoryBarrier
#undef CreateSemaphore
#endif
#define GL_TEXTURE_2D 0x0DE1
#define GL_RGBA8 0x8058
#define GL_BGRA 0x80E1
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT24 0x81A6
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_DEPTH_TEST 0x0B71
#define GL_TEXTURE0 0x84C0
#define GL_TRIANGLES 4
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_ONE 1

typedef struct {
    unsigned texture, fbo, depth;
    int width, height;
} gl_target;
typedef struct {
    unsigned texture;
    int width, height;
} gl_upload;
typedef struct {
    lui_gl_api_t gl;
    void *lib, *platform_lib, *aux_lib, *context, *display, *surface, *egl_window;
    lui_gpu_proc_t(LUI_GPU_CALL *resolve)(const char *);
    int (*glx_make_current)(void *, unsigned long, void *);
    void (*glx_swap)(void *, unsigned long);
    void (*glx_destroy)(void *, void *);
    unsigned (*egl_make_current)(void *, void *, void *, void *);
    unsigned (*egl_swap)(void *, void *);
    unsigned (*egl_destroy_context)(void *, void *);
    unsigned (*egl_destroy_surface)(void *, void *);
    unsigned (*egl_terminate)(void *);
    void (*wl_resize)(void *, int, int, int, int);
    void (*wl_destroy)(void *);
#if defined(_WIN32)
    BOOL(WINAPI *wgl_make_current)(HDC, HGLRC);
    BOOL(WINAPI *wgl_delete)(HGLRC);
#endif
    bool egl_initialized;
    unsigned program, vao;
    gl_upload *uploads;
    size_t upload_count, upload_capacity;
    int flip_location, max_width, max_height;
} gl_state;
static struct {
    void *display;
    unsigned refs;
} egl_displays[16];
static bool gl_current(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
#if defined(_WIN32)
    if (g->native.kind == 3)
        return s->wgl_make_current((HDC)g->native.display, (HGLRC)s->context) != 0;
#endif
    if (g->native.kind == 1)
        return s->glx_make_current(g->native.display, (unsigned long)g->native.window,
                                   s->context) != 0;
    return s->egl_make_current(s->display, s->surface, s->surface, s->context) != 0;
}
static lui_gpu_proc_t gl_resolve(gl_state *s, const char *name)
{
    lui_gpu_proc_t p = s->resolve ? s->resolve(name) : NULL;
    if ((uintptr_t)p <= 3 || (uintptr_t)p == (uintptr_t)-1)
        p = lui_gpu_dlsym(s->lib, name);
    return p;
}
#define GET(dst, lib, name)                                                                        \
    do {                                                                                           \
        lui_gpu_proc_t p = lui_gpu_dlsym(lib, name);                                               \
        memcpy(&(dst), &p, sizeof(dst));                                                           \
        if (!(dst))                                                                                \
            return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "Missing " name);                          \
    } while (0)
#if !defined(_WIN32)
static int ignore_x_error(void *display, void *error)
{
    (void)display;
    (void)error;
    return 0;
}
static bool glx_create(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    s->lib = lui_gpu_dlopen("libGL.so.1");
    s->aux_lib = lui_gpu_dlopen("libX11.so.6");
    void **(*choose)(void *, int, const int *, int *);
    int (*screen)(void *), (*free_x)(void *), (*sync_x)(void *, int);
    int (*attrib)(void *, void *, int, int *);
    unsigned long (*visual_id)(void *);
    typedef int (*error_fn)(void *, void *);
    error_fn (*error_handler)(error_fn);
    void *(*create)(void *, void *, void *, int, const int *);
    GET(s->resolve, s->lib, "glXGetProcAddressARB");
    GET(choose, s->lib, "glXChooseFBConfig");
    GET(attrib, s->lib, "glXGetFBConfigAttrib");
    GET(s->glx_make_current, s->lib, "glXMakeCurrent");
    GET(s->glx_swap, s->lib, "glXSwapBuffers");
    GET(s->glx_destroy, s->lib, "glXDestroyContext");
    GET(screen, s->aux_lib, "XDefaultScreen");
    GET(free_x, s->aux_lib, "XFree");
    GET(visual_id, s->aux_lib, "XVisualIDFromVisual");
    GET(sync_x, s->aux_lib, "XSync");
    GET(error_handler, s->aux_lib, "XSetErrorHandler");
    lui_gpu_proc_t p = s->resolve("glXCreateContextAttribsARB");
    memcpy(&create, &p, sizeof(create));
    if (!create)
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "GLX_ARB_create_context unavailable");
    int count = 0, attrs[] = {0x8012, 1, 0x8010, 1, 0x8011, 1, 5, 1, 8, 8, 9, 8, 10, 8, 0};
    void **configs = choose(g->native.display, screen(g->native.display), attrs, &count),
         *config = NULL;
    unsigned long desired = visual_id(g->native.surface);
    for (int i = 0; configs && i < count; i++) {
        int id = 0;
        attrib(g->native.display, configs[i], 0x800B, &id);
        if ((unsigned long)id == desired) {
            config = configs[i];
            break;
        }
    }
    if (!config) {
        if (configs)
            free_x(configs);
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "No GLX configuration for the window visual");
    }
    error_fn old = error_handler(ignore_x_error);
    int ctx[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
    s->context = create(g->native.display, config, NULL, 1, ctx);
    sync_x(g->native.display, 0);
    if (!s->context) {
        ctx[1] = 3;
        ctx[3] = 3;
        s->context = create(g->native.display, config, NULL, 1, ctx);
        sync_x(g->native.display, 0);
    }
    error_handler(old);
    free_x(configs);
    return s->context && gl_current(g);
}
static bool egl_create(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    s->lib = lui_gpu_dlopen("libGL.so.1");
    s->platform_lib = lui_gpu_dlopen("libEGL.so.1");
    s->aux_lib = lui_gpu_dlopen("libwayland-egl.so.1");
    void *(*get_display)(void *), *(*create_surface)(void *, void *, void *, const int *),
        *(*create_context)(void *, void *, void *, const int *);
    unsigned (*initialize)(void *, int *, int *),
        (*choose)(void *, const int *, void **, int, int *), (*bind)(unsigned);
    void *(*wl_create)(void *, int, int);
    GET(s->resolve, s->platform_lib, "eglGetProcAddress");
    GET(get_display, s->platform_lib, "eglGetDisplay");
    GET(initialize, s->platform_lib, "eglInitialize");
    GET(choose, s->platform_lib, "eglChooseConfig");
    GET(bind, s->platform_lib, "eglBindAPI");
    GET(create_context, s->platform_lib, "eglCreateContext");
    GET(create_surface, s->platform_lib, "eglCreateWindowSurface");
    GET(s->egl_make_current, s->platform_lib, "eglMakeCurrent");
    GET(s->egl_swap, s->platform_lib, "eglSwapBuffers");
    GET(s->egl_destroy_context, s->platform_lib, "eglDestroyContext");
    GET(s->egl_destroy_surface, s->platform_lib, "eglDestroySurface");
    GET(s->egl_terminate, s->platform_lib, "eglTerminate");
    GET(wl_create, s->aux_lib, "wl_egl_window_create");
    GET(s->wl_resize, s->aux_lib, "wl_egl_window_resize");
    GET(s->wl_destroy, s->aux_lib, "wl_egl_window_destroy");
    s->display = get_display(g->native.display);
    if (!s->display)
        return false;
    int slot = -1;
    for (int i = 0; i < 16; i++)
        if (egl_displays[i].display == s->display) {
            slot = i;
            break;
        }
    if (slot < 0)
        for (int i = 0; i < 16; i++)
            if (!egl_displays[i].refs) {
                slot = i;
                break;
            }
    if (slot < 0)
        return false;
    if (!egl_displays[slot].refs && !initialize(s->display, NULL, NULL))
        return false;
    egl_displays[slot].display = s->display;
    egl_displays[slot].refs++;
    s->egl_initialized = true;
    if (!bind(0x30A2))
        return false;
    int attrs[] = {0x3033, 4, 0x3040, 8, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3038}, n = 0;
    void *config = NULL;
    if (!choose(s->display, attrs, &config, 1, &n) || !n)
        return false;
    int ctx[] = {0x3098, 4, 0x30FB, 3, 0x30FD, 1, 0x3038};
    s->context = create_context(s->display, config, NULL, ctx);
    if (!s->context) {
        ctx[1] = 3;
        ctx[3] = 3;
        s->context = create_context(s->display, config, NULL, ctx);
    }
    s->egl_window =
        wl_create(g->native.surface, g->window->surface.width, g->window->surface.height);
    if (!s->egl_window || !s->context)
        return false;
    s->surface = create_surface(s->display, config, s->egl_window, NULL);
    return s->surface && gl_current(g);
}
#else
static bool wgl_create(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    s->lib = lui_gpu_dlopen("opengl32.dll");
    HGLRC(WINAPI * legacy)(HDC);
    HGLRC(WINAPI * modern)(HDC, HGLRC, const int *);
    GET(legacy, s->lib, "wglCreateContext");
    GET(s->resolve, s->lib, "wglGetProcAddress");
    GET(s->wgl_make_current, s->lib, "wglMakeCurrent");
    GET(s->wgl_delete, s->lib, "wglDeleteContext");
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof(pfd));
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    HDC dc = (HDC)g->native.display;
    int pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd))
        return false;
    HGLRC temp = legacy(dc);
    if (!temp)
        return false;
    if (!s->wgl_make_current(dc, temp)) {
        s->wgl_delete(temp);
        return false;
    }
    lui_gpu_proc_t p = gl_resolve(s, "wglCreateContextAttribsARB");
    memcpy(&modern, &p, sizeof(modern));
    if (modern) {
        int ctx[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
        s->context = modern(dc, NULL, ctx);
        if (!s->context) {
            ctx[1] = 3;
            ctx[3] = 3;
            s->context = modern(dc, NULL, ctx);
        }
    }
    s->wgl_make_current(NULL, NULL);
    s->wgl_delete(temp);
    return s->context && gl_current(g);
}
#endif
static unsigned gl_program(lui_gpu_state_t *g, const char *vs, const char *fs)
{
    gl_state *s = g->backend;
    lui_gl_api_t *gl = &s->gl;
    unsigned shaders[2] = {gl->CreateShader(GL_VERTEX_SHADER),
                           gl->CreateShader(GL_FRAGMENT_SHADER)},
             program = 0;
    const char *sources[2] = {vs, fs};
    for (int i = 0; i < 2; i++) {
        gl->ShaderSource(shaders[i], 1, &sources[i], NULL);
        gl->CompileShader(shaders[i]);
        int ok = 0;
        gl->GetShaderiv(shaders[i], GL_COMPILE_STATUS, &ok);
        if (!ok) {
            gl->GetShaderInfoLog(shaders[i], sizeof(g->error.message), NULL, g->error.message);
            g->error.code = LUI_GPU_DRIVER_ERROR;
            goto done;
        }
    }
    program = gl->CreateProgram();
    gl->AttachShader(program, shaders[0]);
    gl->AttachShader(program, shaders[1]);
    gl->LinkProgram(program);
    int ok = 0;
    gl->GetProgramiv(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        gl->GetProgramInfoLog(program, sizeof(g->error.message), NULL, g->error.message);
        g->error.code = LUI_GPU_DRIVER_ERROR;
        gl->DeleteProgram(program);
        program = 0;
    }
done:
    gl->DeleteShader(shaders[0]);
    gl->DeleteShader(shaders[1]);
    return program;
}
/* Client pointers must never inherit application PBO bindings or row skips. */
static void pixel_transfer(lui_gl_api_t *gl, bool pack)
{
    gl->BindBuffer(pack ? 0x88EB : 0x88EC, 0);  /* PIXEL_PACK/UNPACK_BUFFER */
    gl->PixelStorei(pack ? 0x0D05 : 0x0CF5, 4); /* ALIGNMENT */
    gl->PixelStorei(pack ? 0x0D02 : 0x0CF2, 0); /* ROW_LENGTH */
    gl->PixelStorei(pack ? 0x0D03 : 0x0CF3, 0); /* SKIP_ROWS */
    gl->PixelStorei(pack ? 0x0D04 : 0x0CF4, 0); /* SKIP_PIXELS */
    gl->PixelStorei(pack ? 0x0D00 : 0x0CF0, 0); /* SWAP_BYTES */
}
static void raster_state(lui_gl_api_t *gl)
{
    gl->ColorMask(1, 1, 1, 1);
    gl->DepthMask(1);
    gl->ClearDepth(1);
    gl->PolygonMode(0x0408, 0x1B02); /* FRONT_AND_BACK, FILL */
    gl->Disable(0x8C89);             /* RASTERIZER_DISCARD */
    gl->Disable(0x0B90);             /* STENCIL_TEST */
    gl->Disable(0x0BF2);             /* COLOR_LOGIC_OP */
    gl->Disable(0x0B44);             /* CULL_FACE */
    gl->Disable(0x8DB9);             /* FRAMEBUFFER_SRGB */
}
static void texture(lui_gl_api_t *gl, unsigned *tex, int width, int height, const void *pixels,
                    int stride)
{
    pixel_transfer(gl, false);
    gl->PixelStorei(0x0CF2, stride);
    gl->GenTextures(1, tex);
    gl->BindTexture(GL_TEXTURE_2D, *tex);
    gl->TexParameteri(GL_TEXTURE_2D, 0x2801, 0x2601);
    gl->TexParameteri(GL_TEXTURE_2D, 0x2800, 0x2601);
    gl->TexParameteri(GL_TEXTURE_2D, 0x2802, 0x812F);
    gl->TexParameteri(GL_TEXTURE_2D, 0x2803, 0x812F);
    gl->TexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_BGRA, GL_UNSIGNED_BYTE, pixels);
}
static bool gl_begin(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    if (!gl_current(g))
        return lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "Cannot make OpenGL context current");
    if (g->window->surface.width > s->max_width || g->window->surface.height > s->max_height)
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Window exceeds OpenGL device limits");
    if (s->egl_window)
        s->wl_resize(s->egl_window, g->window->surface.width, g->window->surface.height, 0, 0);
    return true;
}
static void target_destroy(lui_gl_api_t *gl, gl_target *t)
{
    if (t->fbo)
        gl->DeleteFramebuffers(1, &t->fbo);
    if (t->texture)
        gl->DeleteTextures(1, &t->texture);
    if (t->depth)
        gl->DeleteRenderbuffers(1, &t->depth);
    memset(t, 0, sizeof(*t));
}
static bool gl_canvas(lui_gpu_state_t *g, lui_gpu_canvas_t *v, int w, int h)
{
    gl_state *s = g->backend;
    lui_gl_api_t *gl = &s->gl;
    if (w <= 0 || h <= 0 || w > s->max_width || h > s->max_height)
        return lui_gpu_fail(g, LUI_GPU_INVALID, "Canvas exceeds OpenGL device limits");
    gl_target *t = v->_target;
    if (!t) {
        t = calloc(1, sizeof(*t));
        if (!t)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "GL target allocation failed");
        v->_target = t;
    }
    if (t->width != w || t->height != h) {
        target_destroy(gl, t);
        texture(gl, &t->texture, w, h, NULL, 0);
        gl->GenFramebuffers(1, &t->fbo);
        gl->BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
        gl->FramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t->texture,
                                 0);
        gl->GenRenderbuffers(1, &t->depth);
        gl->BindRenderbuffer(GL_RENDERBUFFER, t->depth);
        gl->RenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, w, h);
        gl->FramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, t->depth);
        if (gl->CheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
            return lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "Incomplete GL framebuffer");
        t->width = w;
        t->height = h;
    }
    g->frame.gl_framebuffer = t->fbo;
    if (!lui_gpu_callbacks(g, v, w, h))
        return false;
    gl->BindFramebuffer(GL_FRAMEBUFFER, t->fbo);
    raster_state(gl);
    gl->Viewport(0, 0, w, h);
    gl->Disable(GL_SCISSOR_TEST);
    gl->Disable(GL_BLEND);
    gl->Enable(GL_DEPTH_TEST);
    gl->ClearColor(LVG_COLOR_R(v->clear_color) / 255.f, LVG_COLOR_G(v->clear_color) / 255.f,
                   LVG_COLOR_B(v->clear_color) / 255.f, LVG_COLOR_A(v->clear_color) / 255.f);
    gl->Clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    return !v->callbacks.render || v->callbacks.render(&g->frame, v->user);
}
static void trim_uploads(gl_state *s, size_t used)
{
    for (size_t i = used; i < s->upload_count; i++) {
        if (s->uploads[i].texture)
            s->gl.DeleteTextures(1, &s->uploads[i].texture);
        memset(&s->uploads[i], 0, sizeof(s->uploads[i]));
    }
    s->upload_count = used;
}
static unsigned raster_texture(lui_gpu_state_t *g, size_t index, lui_gpu_layer_t *layer)
{
    gl_state *s = g->backend;
    lui_gl_api_t *gl = &s->gl;
    gl_upload *u = &s->uploads[index];
    if (!u->texture || u->width != layer->rect.width || u->height != layer->rect.height) {
        if (u->texture)
            gl->DeleteTextures(1, &u->texture);
        u->texture = 0;
        texture(gl, &u->texture, layer->rect.width, layer->rect.height, layer->pixels,
                layer->stride);
        u->width = layer->rect.width;
        u->height = layer->rect.height;
    } else {
        gl->BindTexture(GL_TEXTURE_2D, u->texture);
        gl->PixelStorei(0x0CF2, layer->stride); /* UNPACK_ROW_LENGTH */
        gl->TexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, u->width, u->height, GL_BGRA, GL_UNSIGNED_BYTE,
                          layer->pixels);
    }
    return u->texture;
}
static bool gl_end(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    lui_gl_api_t *gl = &s->gl;
    int width = g->window->surface.width, height = g->window->surface.height;
    if (g->layer_count > s->upload_capacity) {
        if (g->layer_count > SIZE_MAX / sizeof(*s->uploads))
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Too many GL uploads");
        gl_upload *uploads = realloc(s->uploads, g->layer_count * sizeof(*uploads));
        if (!uploads)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "GL upload allocation failed");
        memset(uploads + s->upload_capacity, 0,
               (g->layer_count - s->upload_capacity) * sizeof(*uploads));
        s->uploads = uploads;
        s->upload_capacity = g->layer_count;
    }
    if (s->upload_count < g->layer_count)
        s->upload_count = g->layer_count;
    gl->BindFramebuffer(GL_FRAMEBUFFER, 0);
    gl->DrawBuffer(0x0405); /* BACK */
    raster_state(gl);
    gl->Disable(GL_DEPTH_TEST);
    gl->Disable(0x0B44);
    gl->Disable(0x8DB9); /* framebuffer sRGB conversion: UI colours are already encoded */
    gl->Disable(GL_SCISSOR_TEST);
    gl->Viewport(0, 0, width, height);
    gl->ClearColor(0, 0, 0, 1);
    gl->Clear(GL_COLOR_BUFFER_BIT);
    gl->Enable(GL_BLEND);
    gl->BlendEquationSeparate(0x8006, 0x8006); /* FUNC_ADD */
    gl->BlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    gl->Enable(GL_SCISSOR_TEST);
    gl->UseProgram(s->program);
    gl->BindVertexArray(s->vao);
    gl->ActiveTexture(GL_TEXTURE0);
    gl->BindSampler(0, 0);
    pixel_transfer(gl, false);
    for (size_t i = 0; i < g->layer_count; i++) {
        lui_gpu_layer_t *l = &g->layers[i];
        unsigned tex = 0;
        if (l->canvas) {
            if (s->uploads[i].texture)
                gl->DeleteTextures(1, &s->uploads[i].texture);
            memset(&s->uploads[i], 0, sizeof(s->uploads[i]));
            tex = ((gl_target *)l->canvas->_target)->texture;
        } else
            tex = raster_texture(g, i, l);
        gl->BindTexture(GL_TEXTURE_2D, tex);
        gl->Uniform1i(s->flip_location, l->canvas ? 0 : 1);
        gl->Viewport(l->rect.x, height - l->rect.y - l->rect.height, l->rect.width, l->rect.height);
        gl->Scissor(l->clip.x, height - l->clip.y - l->clip.height, l->clip.width, l->clip.height);
        gl->DrawArrays(GL_TRIANGLES, 0, 3);
        unsigned error = gl->GetError();
        if (error)
            return lui_gpu_fail(g, error == 0x0505 ? LUI_GPU_OUT_OF_MEMORY : LUI_GPU_DRIVER_ERROR,
                                "OpenGL compositor operation failed");
    }
    trim_uploads(s, g->layer_count);
    gl->Disable(GL_SCISSOR_TEST);
    if (g->window->capture) {
        lvg_surface_t *dst = g->window->capture;
        gl->ReadBuffer(0x0405); /* BACK */
        pixel_transfer(gl, true);
        uint32_t *row = malloc((size_t)width * 4);
        if (!row)
            return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "Capture allocation failed");
        for (int y = 0; y < height; y++) {
            gl->ReadPixels(0, height - 1 - y, width, 1, GL_BGRA, GL_UNSIGNED_BYTE, row);
            memcpy(dst->pixels + (size_t)y * dst->stride, row, (size_t)width * 4);
        }
        free(row);
        if (gl->GetError())
            return lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "OpenGL capture failed");
    }
#if defined(_WIN32)
    if (g->native.kind == 3) {
        if (!SwapBuffers((HDC)g->native.display))
            return lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "SwapBuffers failed");
    } else
#endif
        if (g->native.kind == 1)
        s->glx_swap(g->native.display, (unsigned long)g->native.window);
    else if (!s->egl_swap(s->display, s->surface))
        return lui_gpu_fail(g, LUI_GPU_DRIVER_ERROR, "eglSwapBuffers failed");
    return true;
}
static void gl_release(lui_gpu_state_t *g, lui_gpu_canvas_t *v)
{
    gl_state *s = g->backend;
    gl_current(g);
    s->gl.Finish();
    lui_gpu_callback_destroy(g, v);
    if (v->_target) {
        target_destroy(&s->gl, v->_target);
        free(v->_target);
        v->_target = NULL;
    }
}
static void gl_destroy(lui_gpu_state_t *g)
{
    gl_state *s = g->backend;
    if (!s)
        return;
    if (s->context) {
        gl_current(g);
        trim_uploads(s, 0);
        if (s->program)
            s->gl.DeleteProgram(s->program);
        if (s->vao)
            s->gl.DeleteVertexArrays(1, &s->vao);
#if defined(_WIN32)
        if (g->native.kind == 3) {
            s->wgl_make_current(NULL, NULL);
            s->wgl_delete((HGLRC)s->context);
        } else
#endif
            if (g->native.kind == 1) {
            s->glx_make_current(g->native.display, 0, NULL);
            s->glx_destroy(g->native.display, s->context);
        } else {
            s->egl_make_current(s->display, NULL, NULL, NULL);
            s->egl_destroy_context(s->display, s->context);
        }
    }
    if (s->surface && s->egl_destroy_surface)
        s->egl_destroy_surface(s->display, s->surface);
    if (s->egl_window && s->wl_destroy)
        s->wl_destroy(s->egl_window);
    /* EGL initialization is shared: terminate only after the last window. */
    if (s->egl_initialized)
        for (int i = 0; i < 16; i++)
            if (egl_displays[i].display == s->display) {
                if (!--egl_displays[i].refs) {
                    s->egl_terminate(s->display);
                    egl_displays[i].display = NULL;
                }
                break;
            }
    free(s->uploads);
    lui_gpu_dlclose(s->aux_lib);
    lui_gpu_dlclose(s->platform_lib);
    lui_gpu_dlclose(s->lib);
    free(s);
    g->backend = NULL;
}
bool lui_gpu_gl_create(lui_gpu_state_t *g)
{
    if (g->native.kind < 1 || g->native.kind > 3)
        return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "OpenGL window backend unsupported");
    gl_state *s = calloc(1, sizeof(*s));
    if (!s)
        return lui_gpu_fail(g, LUI_GPU_OUT_OF_MEMORY, "GL state allocation failed");
    g->backend = s;
    g->ops = (lui_gpu_ops_t){gl_begin, gl_canvas, gl_end, gl_release, gl_destroy};
    bool ok = false;
#if defined(_WIN32)
    if (g->native.kind == 3)
        ok = wgl_create(g);
#else
    if (g->native.kind == 1)
        ok = glx_create(g);
    else if (g->native.kind == 2)
        ok = egl_create(g);
#endif
    if (!ok) {
        if (!g->error.code)
            lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "OpenGL 3.3 context unavailable");
        return false;
    }
#define LOAD_GL(name)                                                                              \
    do {                                                                                           \
        lui_gpu_proc_t p = gl_resolve(s, "gl" #name);                                              \
        memcpy(&s->gl.name, &p, sizeof(p));                                                        \
        if (!p)                                                                                    \
            return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "Missing gl" #name);                       \
    } while (0)
#include "gl_load.inc"
#undef LOAD_GL
    int texture_limit = 0, renderbuffer_limit = 0, viewport[2] = {0};
    s->gl.GetIntegerv(0x0D33, &texture_limit);      /* MAX_TEXTURE_SIZE */
    s->gl.GetIntegerv(0x84E8, &renderbuffer_limit); /* MAX_RENDERBUFFER_SIZE */
    s->gl.GetIntegerv(0x0D3A, viewport);            /* MAX_VIEWPORT_DIMS */
    s->max_width = s->max_height =
        texture_limit < renderbuffer_limit ? texture_limit : renderbuffer_limit;
    if (s->max_width > viewport[0])
        s->max_width = viewport[0];
    if (s->max_height > viewport[1])
        s->max_height = viewport[1];

    g->caps.backend = LUI_GPU_OPENGL;
    s->gl.GetIntegerv(0x821B, &g->caps.major);
    s->gl.GetIntegerv(0x821C, &g->caps.minor);
    if (g->caps.major < 3 || (g->caps.major == 3 && g->caps.minor < 3))
        return lui_gpu_fail(g, LUI_GPU_UNAVAILABLE, "OpenGL 3.3 required");
    snprintf(g->caps.device, sizeof(g->caps.device), "%s", s->gl.GetString(0x1F01));
    g->caps.compute = (g->caps.major > 4 || (g->caps.major == 4 && g->caps.minor >= 3));
    if (g->caps.compute) {
        lui_gpu_proc_t p = gl_resolve(s, "glDispatchCompute");
        memcpy(&s->gl.DispatchCompute, &p, sizeof(p));
        p = gl_resolve(s, "glMemoryBarrier");
        memcpy(&s->gl.MemoryBarrierBits, &p, sizeof(p));
        p = gl_resolve(s, "glBindImageTexture");
        memcpy(&s->gl.BindImageTexture, &p, sizeof(p));
        g->caps.compute =
            s->gl.DispatchCompute && s->gl.MemoryBarrierBits && s->gl.BindImageTexture;
    }
    const char *vs =
        "#version 330 core\nout vec2 uv; void main(){vec2 "
        "p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);uv=p;gl_Position=vec4(p*2.-1.,0,1);}";
    const char *fs = "#version 330 core\nin vec2 uv;out vec4 color;uniform sampler2D image;uniform "
                     "int flip;void main(){color=texture(image,vec2(uv.x,flip!=0?1.-uv.y:uv.y));}";
    s->program = gl_program(g, vs, fs);
    if (!s->program)
        return false;
    s->flip_location = s->gl.GetUniformLocation(s->program, "flip");
    s->gl.GenVertexArrays(1, &s->vao);
    g->frame.gl = &s->gl;
    return true;
}
#else
bool lui_gpu_gl_create(lui_gpu_state_t *g)
{
    return lui_gpu_fail(g, LUI_GPU_UNSUPPORTED, "OpenGL support was disabled at build time");
}
#endif
