/*
 * lui_x11_loader.h — Runtime loader for libX11.so via dlopen/dlsym.
 *
 * Define LUI_X11_IMPLEMENTATION in exactly one translation unit before
 * including this header to emit the implementation.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LUI_X11_LOADER_H
#define LUI_X11_LOADER_H

#include "lui_x11.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct lui_x11_loader_s {
    void *handle;
    void *xext_handle;   /* optional libXext (MIT-SHM) */

    Display *(*XOpenDisplay)(const char *);
    int      (*XCloseDisplay)(Display *);

    int           (*XDefaultScreen)(Display *);
    Window        (*XRootWindow)(Display *, int);
    Visual       *(*XDefaultVisual)(Display *, int);
    int           (*XDefaultDepth)(Display *, int);
    unsigned long (*XBlackPixel)(Display *, int);
    int           (*XDisplayWidth)(Display *, int);
    int           (*XDisplayWidthMM)(Display *, int);
    char         *(*XGetDefault)(Display *, const char *, const char *);

    Window (*XCreateWindow)(Display *, Window, int, int, unsigned int,
                            unsigned int, unsigned int, int, unsigned int,
                            Visual *, unsigned long, XSetWindowAttributes *);
    int    (*XMapWindow)(Display *, Window);
    int    (*XUnmapWindow)(Display *, Window);
    int    (*XDestroyWindow)(Display *, Window);
    int    (*XStoreName)(Display *, Window, const char *);

    Atom   (*XInternAtom)(Display *, const char *, Bool);
    Status (*XSetWMProtocols)(Display *, Window, Atom *, int);

    Atom   (*XGetSelectionOwner)(Display *, Atom);
    int    (*XSetSelectionOwner)(Display *, Atom, Window, Time);
    int    (*XConvertSelection)(Display *, Atom, Atom, Atom, Window, Time);
    int    (*XDeleteProperty)(Display *, Window, Atom);
    int    (*XChangeProperty)(Display *, Window, Atom, Atom, int, int,
                              const unsigned char *, int);
    int    (*XGetWindowProperty)(Display *, Window, Atom, long, long, Bool,
                                 Atom, Atom *, int *, unsigned long *,
                                 unsigned long *, unsigned char **);
    Status (*XSendEvent)(Display *, Window, Bool, long, XEvent *);

    XSizeHints *(*XAllocSizeHints)(void);
    int         (*XSetWMNormalHints)(Display *, Window, XSizeHints *);
    int         (*XFree)(void *);

    GC      (*XCreateGC)(Display *, Drawable, unsigned long, void *);
    int     (*XFreeGC)(Display *, GC);
    XImage *(*XCreateImage)(Display *, Visual *, unsigned int, int, int,
                            char *, unsigned int, unsigned int, int, int);
    int     (*XPutImage)(Display *, Drawable, GC, XImage *, int, int,
                         int, int, unsigned int, unsigned int);
    int     (*XSync)(Display *, Bool);
    XErrorHandler (*XSetErrorHandler)(XErrorHandler);

    /* Optional MIT-SHM entry points (loaded from libXext). */
    int     (*XShmQueryExtension)(Display *);
    XImage *(*XShmCreateImage)(Display *, Visual *, unsigned int, int,
                               char *, XShmSegmentInfo *, unsigned int,
                               unsigned int);
    Bool    (*XShmAttach)(Display *, XShmSegmentInfo *);
    Bool    (*XShmDetach)(Display *, XShmSegmentInfo *);
    Bool    (*XShmPutImage)(Display *, Drawable, GC, XImage *, int, int,
                            int, int, unsigned int, unsigned int, Bool);

    int    (*XPending)(Display *);
    int    (*XNextEvent)(Display *, XEvent *);
    Bool   (*XCheckIfEvent)(Display *, XEvent *, Bool (*)(Display *, XEvent *, char *), char *);
    int    (*XIfEvent)(Display *, XEvent *, Bool (*)(Display *, XEvent *, char *), char *);
    Bool   (*XCheckTypedWindowEvent)(Display *, Window, int, XEvent *);
    KeySym (*XLookupKeysym)(XKeyEvent *, int);
    Bool   (*XGetGeometry)(Display *, Drawable, Window *, int *, int *,
                           unsigned int *, unsigned int *,
                           unsigned int *, unsigned int *);

    int    (*XFlush)(Display *);

    /* Optional input methods: has_im is 0 if any of these is missing. */
    int     has_im;
    char   *(*XSetLocaleModifiers)(const char *);
    XIM     (*XOpenIM)(Display *, void *, char *, char *);
    Status  (*XCloseIM)(XIM);
    char   *(*XSetIMValues)(XIM, ...);
    XIC     (*XCreateIC)(XIM, ...);
    void    (*XDestroyIC)(XIC);
    void    (*XSetICFocus)(XIC);
    void    (*XUnsetICFocus)(XIC);
    Bool    (*XFilterEvent)(XEvent *, Window);
    int     (*Xutf8LookupString)(XIC, XKeyEvent *, char *, int, KeySym *,
                                 Status *);
    int     (*XRefreshKeyboardMapping)(XEvent *);
} lui_x11_loader_t;

static lui_x11_loader_t g_lui_x11;

static int  lui_x11_load(lui_x11_loader_t *x11);
static void lui_x11_unload(lui_x11_loader_t *x11);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LUI_X11_LOADER_H */

#ifdef LUI_X11_IMPLEMENTATION
#undef LUI_X11_IMPLEMENTATION

#include <dlfcn.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LUI_X11_LOAD_SYM(x11, name)                                      \
    do {                                                                  \
        *((void **)&(x11)->name) = dlsym((x11)->handle, #name);           \
        if (!(x11)->name) goto fail;                                      \
    } while (0)

#define LUI_X11_LOAD_IM(x11, name)                                       \
    do {                                                                  \
        *((void **)&(x11)->name) = dlsym((x11)->handle, #name);           \
        if (!(x11)->name) (x11)->has_im = 0;                              \
    } while (0)

static int lui_x11_load(lui_x11_loader_t *x11)
{
    memset(x11, 0, sizeof(*x11));

    x11->handle = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!x11->handle)
        x11->handle = dlopen("libX11.so", RTLD_LAZY | RTLD_LOCAL);
    if (!x11->handle)
        return -1;

    LUI_X11_LOAD_SYM(x11, XOpenDisplay);
    LUI_X11_LOAD_SYM(x11, XCloseDisplay);
    LUI_X11_LOAD_SYM(x11, XDefaultScreen);
    LUI_X11_LOAD_SYM(x11, XRootWindow);
    LUI_X11_LOAD_SYM(x11, XDefaultVisual);
    LUI_X11_LOAD_SYM(x11, XDefaultDepth);
    LUI_X11_LOAD_SYM(x11, XBlackPixel);
    LUI_X11_LOAD_SYM(x11, XDisplayWidth);
    LUI_X11_LOAD_SYM(x11, XDisplayWidthMM);
    LUI_X11_LOAD_SYM(x11, XGetDefault);
    LUI_X11_LOAD_SYM(x11, XCreateWindow);
    LUI_X11_LOAD_SYM(x11, XMapWindow);
    LUI_X11_LOAD_SYM(x11, XUnmapWindow);
    LUI_X11_LOAD_SYM(x11, XDestroyWindow);
    LUI_X11_LOAD_SYM(x11, XStoreName);
    LUI_X11_LOAD_SYM(x11, XInternAtom);
    LUI_X11_LOAD_SYM(x11, XSetWMProtocols);
    LUI_X11_LOAD_SYM(x11, XGetSelectionOwner);
    LUI_X11_LOAD_SYM(x11, XSetSelectionOwner);
    LUI_X11_LOAD_SYM(x11, XConvertSelection);
    LUI_X11_LOAD_SYM(x11, XChangeProperty);
    LUI_X11_LOAD_SYM(x11, XDeleteProperty);
    LUI_X11_LOAD_SYM(x11, XGetWindowProperty);
    LUI_X11_LOAD_SYM(x11, XSendEvent);
    LUI_X11_LOAD_SYM(x11, XAllocSizeHints);
    LUI_X11_LOAD_SYM(x11, XSetWMNormalHints);
    LUI_X11_LOAD_SYM(x11, XFree);
    LUI_X11_LOAD_SYM(x11, XCreateGC);
    LUI_X11_LOAD_SYM(x11, XFreeGC);
    LUI_X11_LOAD_SYM(x11, XCreateImage);
    LUI_X11_LOAD_SYM(x11, XPutImage);
    LUI_X11_LOAD_SYM(x11, XPending);
    LUI_X11_LOAD_SYM(x11, XNextEvent);
    LUI_X11_LOAD_SYM(x11, XCheckIfEvent);
    LUI_X11_LOAD_SYM(x11, XIfEvent);
    LUI_X11_LOAD_SYM(x11, XCheckTypedWindowEvent);
    LUI_X11_LOAD_SYM(x11, XLookupKeysym);
    LUI_X11_LOAD_SYM(x11, XGetGeometry);
    LUI_X11_LOAD_SYM(x11, XFlush);
    LUI_X11_LOAD_SYM(x11, XSync);
    LUI_X11_LOAD_SYM(x11, XSetErrorHandler);

    x11->has_im = 1;
    LUI_X11_LOAD_IM(x11, XSetLocaleModifiers);
    LUI_X11_LOAD_IM(x11, XOpenIM);
    LUI_X11_LOAD_IM(x11, XCloseIM);
    LUI_X11_LOAD_IM(x11, XSetIMValues);
    LUI_X11_LOAD_IM(x11, XCreateIC);
    LUI_X11_LOAD_IM(x11, XDestroyIC);
    LUI_X11_LOAD_IM(x11, XSetICFocus);
    LUI_X11_LOAD_IM(x11, XUnsetICFocus);
    LUI_X11_LOAD_IM(x11, XFilterEvent);
    LUI_X11_LOAD_IM(x11, Xutf8LookupString);
    LUI_X11_LOAD_IM(x11, XRefreshKeyboardMapping);

    /* Optional MIT-SHM support.  Any missing symbol leaves SHM disabled; the
     * backend falls back to XPutImage. */
    x11->xext_handle = dlopen("libXext.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!x11->xext_handle)
        x11->xext_handle = dlopen("libXext.so", RTLD_LAZY | RTLD_LOCAL);
    if (x11->xext_handle) {
        *((void **)&x11->XShmQueryExtension) =
            dlsym(x11->xext_handle, "XShmQueryExtension");
        *((void **)&x11->XShmCreateImage) =
            dlsym(x11->xext_handle, "XShmCreateImage");
        *((void **)&x11->XShmAttach) =
            dlsym(x11->xext_handle, "XShmAttach");
        *((void **)&x11->XShmDetach) =
            dlsym(x11->xext_handle, "XShmDetach");
        *((void **)&x11->XShmPutImage) =
            dlsym(x11->xext_handle, "XShmPutImage");
        if (!x11->XShmQueryExtension || !x11->XShmCreateImage ||
            !x11->XShmAttach || !x11->XShmDetach || !x11->XShmPutImage) {
            dlclose(x11->xext_handle);
            x11->xext_handle = NULL;
            x11->XShmQueryExtension = NULL;
            x11->XShmCreateImage = NULL;
            x11->XShmAttach = NULL;
            x11->XShmDetach = NULL;
            x11->XShmPutImage = NULL;
        }
    }

    return 0;

fail:
    lui_x11_unload(x11);
    return -1;
}

#undef LUI_X11_LOAD_SYM
#undef LUI_X11_LOAD_IM

static void lui_x11_unload(lui_x11_loader_t *x11)
{
    if (x11->xext_handle) {
        dlclose(x11->xext_handle);
        x11->xext_handle = NULL;
    }
    if (x11->handle) {
        dlclose(x11->handle);
        x11->handle = NULL;
    }
    memset(x11, 0, sizeof(*x11));
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LUI_X11_IMPLEMENTATION */

#ifndef LUI_X11_MACROS_DEFINED
#define LUI_X11_MACROS_DEFINED

#define XOpenDisplay      g_lui_x11.XOpenDisplay
#define XCloseDisplay     g_lui_x11.XCloseDisplay
#define XGetDefault       g_lui_x11.XGetDefault
#define XCreateWindow     g_lui_x11.XCreateWindow
#define XMapWindow        g_lui_x11.XMapWindow
#define XUnmapWindow      g_lui_x11.XUnmapWindow
#define XDestroyWindow    g_lui_x11.XDestroyWindow
#define XStoreName        g_lui_x11.XStoreName
#define XInternAtom       g_lui_x11.XInternAtom
#define XSetWMProtocols   g_lui_x11.XSetWMProtocols
#define XGetSelectionOwner g_lui_x11.XGetSelectionOwner
#define XSetSelectionOwner g_lui_x11.XSetSelectionOwner
#define XConvertSelection g_lui_x11.XConvertSelection
#define XChangeProperty   g_lui_x11.XChangeProperty
#define XDeleteProperty   g_lui_x11.XDeleteProperty
#define XGetWindowProperty g_lui_x11.XGetWindowProperty
#define XSendEvent        g_lui_x11.XSendEvent
#define XAllocSizeHints   g_lui_x11.XAllocSizeHints
#define XSetWMNormalHints g_lui_x11.XSetWMNormalHints
#define XFree             g_lui_x11.XFree
#define XCreateGC         g_lui_x11.XCreateGC
#define XFreeGC           g_lui_x11.XFreeGC
#define XCreateImage      g_lui_x11.XCreateImage
#define XPutImage         g_lui_x11.XPutImage
#define XPending          g_lui_x11.XPending
#define XNextEvent        g_lui_x11.XNextEvent
#define XCheckIfEvent g_lui_x11.XCheckIfEvent
#define XIfEvent g_lui_x11.XIfEvent
#define XCheckTypedWindowEvent g_lui_x11.XCheckTypedWindowEvent
#define XLookupKeysym     g_lui_x11.XLookupKeysym
#define XSetLocaleModifiers g_lui_x11.XSetLocaleModifiers
#define XOpenIM g_lui_x11.XOpenIM
#define XCloseIM g_lui_x11.XCloseIM
#define XSetIMValues g_lui_x11.XSetIMValues
#define XCreateIC g_lui_x11.XCreateIC
#define XDestroyIC g_lui_x11.XDestroyIC
#define XSetICFocus g_lui_x11.XSetICFocus
#define XUnsetICFocus g_lui_x11.XUnsetICFocus
#define XFilterEvent g_lui_x11.XFilterEvent
#define Xutf8LookupString g_lui_x11.Xutf8LookupString
#define XRefreshKeyboardMapping g_lui_x11.XRefreshKeyboardMapping
#define XGetGeometry      g_lui_x11.XGetGeometry
#define XFlush            g_lui_x11.XFlush
#define XSync             g_lui_x11.XSync
#define XSetErrorHandler  g_lui_x11.XSetErrorHandler
#define XShmQueryExtension g_lui_x11.XShmQueryExtension
#define XShmCreateImage   g_lui_x11.XShmCreateImage
#define XShmAttach        g_lui_x11.XShmAttach
#define XShmDetach        g_lui_x11.XShmDetach
#define XShmPutImage      g_lui_x11.XShmPutImage

#define DefaultScreen(d)    g_lui_x11.XDefaultScreen(d)
#define RootWindow(d, s)    g_lui_x11.XRootWindow(d, s)
#define DefaultVisual(d, s) g_lui_x11.XDefaultVisual(d, s)
#define DefaultDepth(d, s)  g_lui_x11.XDefaultDepth(d, s)
#define BlackPixel(d, s)    g_lui_x11.XBlackPixel(d, s)
#define DisplayWidth(d, s)  g_lui_x11.XDisplayWidth(d, s)
#define DisplayWidthMM(d, s) g_lui_x11.XDisplayWidthMM(d, s)

#endif /* LUI_X11_MACROS_DEFINED */
