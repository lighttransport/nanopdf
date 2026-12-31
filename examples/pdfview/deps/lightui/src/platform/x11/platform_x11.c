/*
 * platform_x11.c — Linux X11 platform backend
 *
 * Uses XImage for efficient software-render presentation.
 * Events are mapped to lui_event_t via XNextEvent / XPending.
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#ifdef LUI_PLATFORM_X11

#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "../platform_internal.h"
#include "../../internal/lui_log.h"

#include "lui_x11.h"
#define LUI_X11_IMPLEMENTATION
#include "lui_x11_loader.h"

#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/ipc.h>
#include <sys/shm.h>

/* -------------------------------------------------------------------------
 * Platform-specific window struct
 * ------------------------------------------------------------------------- */
#define X11_MAX_DROPS 32

typedef struct lui_window_x11 {
    lui_window_t  base;          /* MUST be first — enables safe casting */

    Display      *display;
    int           screen;
    Window        xwindow;
    GC            gc;
    Visual       *visual;
    int           depth;

    XImage       *ximage;        /* wraps base.surface.pixels            */
    bool          shm_active;    /* pixels live in a MIT-SHM segment     */
    bool          shm_pending;   /* server may still read the segment    */
    XShmSegmentInfo shminfo;

    /* WM_DELETE_WINDOW atom for close-button detection */
    Atom          wm_delete_window;

    /* Clipboard (CLIPBOARD selection) ownership */
    Atom          clipboard_atom;
    Atom          utf8_atom;
    Atom          targets_atom;
    Atom          prop_atom;      /* property used for paste round-trips */
    char         *clipboard;      /* owned UTF-8 payload, or NULL */
    int           clipboard_len;

    /* Raw XEvents captured while blocking on a clipboard paste, replayed
     * by the event loop so nothing is lost. */
    XEvent        queued[32];
    int           n_queued;

    /* File drop (XDND receiver) */
    Atom          xdnd_aware, xdnd_enter, xdnd_position, xdnd_status,
                  xdnd_leave, xdnd_drop, xdnd_finished, xdnd_selection,
                  xdnd_action_copy, xdnd_type_list, xdnd_uri_list;
    bool          file_drop;     /* set by lui_window_set_file_drop()      */
    Window        xdnd_source;   /* source window of the current drag      */
    bool          xdnd_has_uris; /* the source offers text/uri-list        */
    char         *drops[X11_MAX_DROPS]; /* owned paths, oldest first       */
    int           drop_count;
    int           drop_events;   /* LUI_EVENT_FILE_DROP still to deliver   */

    /* Previous mouse position for delta computation */
    int           last_mouse_x;
    int           last_mouse_y;

    /* Double-click detection */
    Time          last_click_time;
    int           last_click_x;
    int           last_click_y;
    unsigned int  last_click_button;
    int           click_count;

    /* Typed text (UTF-8) not delivered yet, from text_at on */
    char         *text;
    size_t        text_at, text_len;

    XIC           xic;           /* only valid while g_im is set           */
    struct lui_window_x11 *next; /* in g_windows                           */
} lui_window_x11_t;

static lui_window_x11_t *g_windows;
static XIM               g_im;    /* NULL without an input method */

/* -------------------------------------------------------------------------
 * Forward declarations
 * ------------------------------------------------------------------------- */
static bool           x11_init(void);
static void           x11_shutdown(void);
static lui_window_t  *x11_window_create(const char *title, int w, int h, uint32_t flags);
static void           x11_window_destroy(lui_window_t *win);
static void           x11_window_show(lui_window_t *win);
static void           x11_window_hide(lui_window_t *win);
static void           x11_window_set_title(lui_window_t *win, const char *title);
static void           x11_window_get_size(const lui_window_t *win, int *w, int *h);
static void           x11_window_get_physical_size(const lui_window_t *win, int *w, int *h);
static lvg_surface_t *x11_window_get_surface(lui_window_t *win);
static void           x11_window_present(lui_window_t *win);
static void           x11_window_present_rect(lui_window_t *win, const lvg_rect_t *dirty);
static void           x11_window_present_rects(lui_window_t *win,
                                                const lvg_rect_t *rects,
                                                int count);
static void           x11_window_set_file_drop(lui_window_t *win, bool enabled);
static char          *x11_window_take_dropped_file(lui_window_t *win);
static bool           x11_window_clipboard_set_text(lui_window_t *win,
                                                    const char *text);
static char          *x11_window_clipboard_get_text(lui_window_t *win);
static bool           x11_window_poll_event(lui_window_t *win, lui_event_t *ev);

static bool           x11_handle_selection(lui_window_x11_t *xw, XEvent *xe);
static bool           x11_window_wait_event(lui_window_t *win, lui_event_t *ev);

/* -------------------------------------------------------------------------
 * Global display (one per process, shared across windows)
 * ------------------------------------------------------------------------- */
static Display *g_display = NULL;
static int      g_screen  = 0;

/* -------------------------------------------------------------------------
 * Helpers
 * ------------------------------------------------------------------------- */

static int x11_host_byte_order(void)
{
    const uint32_t value = 1u;
    return (*(const unsigned char *)&value != 0u) ? LSBFirst : MSBFirst;
}

/* Set while an XShmAttach round-trip is in flight so a BadAccess from a
 * remote/unusable server does not invoke Xlib's default fatal handler. */
static int g_x11_shm_error = 0;

static int x11_shm_error_handler(Display *display, XErrorEvent *event)
{
    (void)display;
    (void)event;
    g_x11_shm_error = 1;
    return 0;
}

static bool x11_shm_available(void)
{
    /* Escape hatch for broken drivers / remote displays. */
    if (getenv("LUI_X11_NO_SHM") != NULL)
        return false;
    return XShmQueryExtension &&
           XShmCreateImage &&
           XShmAttach &&
           XShmDetach &&
           XShmPutImage;
}

/* Tear down the current surface (shared-memory or heap) and XImage. */
static void x11_release_backing(lui_window_x11_t *w)
{
    if (!w) return;

    if (w->shm_pending) {
        XSync(w->display, False);
        w->shm_pending = false;
    }

    if (w->ximage) {
        w->ximage->data = NULL;
        XDestroyImage(w->ximage);
        w->ximage = NULL;
    }

    if (w->shm_active) {
        XShmDetach(w->display, &w->shminfo);
        XSync(w->display, False);
        if (w->shminfo.shmaddr)
            shmdt(w->shminfo.shmaddr);
        memset(&w->shminfo, 0, sizeof(w->shminfo));
        w->shm_active = false;
        w->base.surface.pixels = NULL;
    } else if (w->base.surface.pixels) {
        free(w->base.surface.pixels);
        w->base.surface.pixels = NULL;
    }
    w->base.surface.pixel_count = 0;
    w->base.surface._opaque = 0;
}

/* Allocate (or re-allocate) the pixel buffer and XImage.
 *
 * When MIT-SHM is available the surface pixels live directly in a SysV
 * shared-memory segment that the X server reads without copying through the
 * socket.  That removes the dominant cost of a large-window present.  If
 * anything about SHM fails (remote display, missing libXext, permission
 * error) we fall back to a heap buffer + XPutImage. */
static bool x11_create_ximage(lui_window_x11_t *w)
{
    int phys_w = (int)(w->base.logical_w * w->base.dpi_scale);
    int phys_h = (int)(w->base.logical_h * w->base.dpi_scale);
    if (phys_w <= 0 || phys_h <= 0)
        return false;

    x11_release_backing(w);

    /* ---- Try MIT-SHM first ------------------------------------------- */
    if (x11_shm_available() && XShmQueryExtension(w->display)) {
        size_t row = (size_t)phys_w * sizeof(uint32_t);
        if (row <= SIZE_MAX / (size_t)phys_h) {
            size_t bytes = row * (size_t)phys_h;
            int shmid = shmget(IPC_PRIVATE, bytes, IPC_CREAT | 0600);
            if (shmid >= 0) {
                char *addr = (char *)shmat(shmid, NULL, 0);
                if (addr != (char *)-1) {
                    /* XShmCreateImage stores this pointer inside the XImage
                     * (obdata), so it must live as long as the image.  Keep it
                     * in the window, never in a stack local. */
                    XShmSegmentInfo *info = &w->shminfo;
                    memset(info, 0, sizeof(*info));
                    info->shmid    = shmid;
                    info->shmaddr  = addr;
                    info->readOnly = False;

                    XImage *img = XShmCreateImage(
                        w->display, w->visual, (unsigned int)w->depth,
                        ZPixmap, addr, info,
                        (unsigned int)phys_w, (unsigned int)phys_h);
                    if (img) {
                        /* Drain any earlier errors before installing the
                         * temporary handler; otherwise an unrelated queued
                         * error would look like an SHM failure. */
                        XSync(w->display, False);

                        XErrorHandler old = XSetErrorHandler(x11_shm_error_handler);
                        g_x11_shm_error = 0;
                        Bool attached = XShmAttach(w->display, info);
                        XSync(w->display, False);
                        XSetErrorHandler(old);

                        if (attached && !g_x11_shm_error) {
                            /* Mark the segment for removal once detached. */
                            shmctl(shmid, IPC_RMID, NULL);
                            img->byte_order = x11_host_byte_order();

                            w->ximage      = img;
                            w->shm_active  = true;
                            w->shm_pending = false;

                            w->base.surface.pixels = (uint32_t *)addr;
                            w->base.surface.width  = phys_w;
                            w->base.surface.height = phys_h;
                            w->base.surface.stride =
                                img->bytes_per_line > 0
                                    ? img->bytes_per_line / 4
                                    : phys_w;
                            if (w->base.surface.stride < phys_w)
                                w->base.surface.stride = phys_w;
                            w->base.surface.pixel_count =
                                (size_t)w->base.surface.stride * (size_t)phys_h;
                            w->base.surface.dpi_scale = w->base.dpi_scale;
                            return true;
                        }
                        img->data = NULL;
                        XDestroyImage(img);
                    }
                    shmdt(addr);
                }
                shmctl(shmid, IPC_RMID, NULL);
            }
        }
    }

    /* ---- Heap buffer fallback ---------------------------------------- */
    if (!lvg_surface_resize(&w->base.surface, phys_w, phys_h))
        return false;
    w->base.surface.dpi_scale = w->base.dpi_scale;

    w->ximage = XCreateImage(
        w->display,
        w->visual,
        (unsigned int)w->depth,
        ZPixmap,
        0,
        (char *)w->base.surface.pixels,
        (unsigned int)phys_w,
        (unsigned int)phys_h,
        32,
        phys_w * 4
    );
    if (!w->ximage) return false;

    /* Set byte order to match the host so X11 doesn't byte-swap. */
    w->ximage->byte_order = x11_host_byte_order();
    return true;
}

static void x11_sync_configured_size(lui_window_x11_t *xw)
{
    /* Query the actual client area directly.  Blocking on XNextEvent
     * here deadlocks on bare X servers without a window manager (e.g.
     * Xvfb in CI), where mapping the window may never generate a
     * ConfigureNotify.  Later resizes are still picked up through the
     * normal event loop. */
    Window root;
    int x, y;
    unsigned int w, h, bw, depth;

    if (!XGetGeometry(xw->display, xw->xwindow, &root, &x, &y,
                      &w, &h, &bw, &depth)) {
        return;
    }

    float s = xw->base.dpi_scale;
    int new_log_w = (int)(w / s + 0.5f);
    int new_log_h = (int)(h / s + 0.5f);
    if (new_log_w > 0 && new_log_h > 0 &&
        (new_log_w != xw->base.logical_w ||
         new_log_h != xw->base.logical_h)) {
        xw->base.logical_w = new_log_w;
        xw->base.logical_h = new_log_h;
        x11_create_ximage(xw);
    }
}

/* Map an X11 KeySym to our internal key code (basic set). */
static int x11_map_keysym(KeySym ks)
{
    /* For now return the KeySym directly; callers should treat this as opaque
     * until a full keymap is implemented. */
    return (int)ks;
}

/* Map an X11 modifier state mask to lui_mod_flags_t. */
static uint32_t x11_state_to_mods(unsigned int state)
{
    uint32_t mods = 0;
    if (state & ShiftMask)   mods |= LUI_MOD_SHIFT;
    if (state & ControlMask) mods |= LUI_MOD_CTRL;
    if (state & Mod1Mask)    mods |= LUI_MOD_ALT;
    if (state & Mod4Mask)    mods |= LUI_MOD_SUPER;
    if (state & LockMask)    mods |= LUI_MOD_CAPS;
    if (state & Mod2Mask)    mods |= LUI_MOD_NUM;
    return mods;
}

static int x11_keysym_to_text(KeySym ks, unsigned int state, char out[8]){
    memset(out, 0, 8);
    if (ks < 32 || ks >= 127)
        return 0;

    char ch = (char)ks;
    bool shift = (state & ShiftMask) != 0;
    if (shift) {
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        } else {
            switch (ch) {
            case '1': ch = '!'; break;
            case '2': ch = '@'; break;
            case '3': ch = '#'; break;
            case '4': ch = '$'; break;
            case '5': ch = '%'; break;
            case '6': ch = '^'; break;
            case '7': ch = '&'; break;
            case '8': ch = '*'; break;
            case '9': ch = '('; break;
            case '0': ch = ')'; break;
            case '-': ch = '_'; break;
            case '=': ch = '+'; break;
            case '[': ch = '{'; break;
            case ']': ch = '}'; break;
            case '\\': ch = '|'; break;
            case ';': ch = ':'; break;
            case '\'': ch = '"'; break;
            case ',': ch = '<'; break;
            case '.': ch = '>'; break;
            case '/': ch = '?'; break;
            case '`': ch = '~'; break;
            default: break;
            }
        }
    }

    out[0] = ch;
    return 1;
}

/* -------------------------------------------------------------------------
 * File drop: the receiving side of the XDND protocol
 * ------------------------------------------------------------------------- */
static int x11_hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* Turn one text/uri-list line into a newly allocated path, or NULL when it is
 * not a local file. */
static char *x11_uri_to_path(const char *uri, size_t len)
{
    if (len >= 7 && memcmp(uri, "file://", 7) == 0) {
        const char *slash = memchr(uri + 7, '/', len - 7);
        if (!slash) return NULL;
        len -= (size_t)(slash - uri);
        uri = slash;            /* drops the optional host name */
    }
    if (len == 0 || uri[0] != '/') return NULL;

    char *path = (char *)malloc(len + 1);
    if (!path) return NULL;
    size_t n = 0;
    for (size_t i = 0; i < len; i++) {
        if (uri[i] == '%' && i + 2 < len) {
            int hi = x11_hex_digit(uri[i + 1]);
            int lo = x11_hex_digit(uri[i + 2]);
            if (hi >= 0 && lo >= 0 && (hi | lo)) {
                path[n++] = (char)(hi * 16 + lo);
                i += 2;
                continue;
            }
        }
        path[n++] = uri[i];
    }
    path[n] = '\0';
    return path;
}

/* Queue every local file in a uri-list; returns how many were added. */
static int x11_queue_drops(lui_window_x11_t *xw, const char *list)
{
    int added = 0;
    while (*list && xw->drop_count < X11_MAX_DROPS) {
        size_t len = strcspn(list, "\r\n");
        char *path = x11_uri_to_path(list, len);
        if (path) {
            xw->drops[xw->drop_count++] = path;
            added++;
        }
        list += len;
        list += strspn(list, "\r\n");
    }
    return added;
}

/* Send an XdndStatus or XdndFinished message back to the drag source. */
static void x11_xdnd_reply(lui_window_x11_t *xw, Atom type, long flags,
                           long action)
{
    XEvent e;
    memset(&e, 0, sizeof e);
    e.xclient.type         = ClientMessage;
    e.xclient.display      = xw->display;
    e.xclient.window       = xw->xdnd_source;
    e.xclient.message_type = type;
    e.xclient.format       = 32;
    e.xclient.data.l[0]    = (long)xw->xwindow;
    e.xclient.data.l[1]    = flags;
    if (type == xw->xdnd_status)
        e.xclient.data.l[4] = action;  /* l[2..3]: empty "no motion" rect */
    else
        e.xclient.data.l[2] = action;
    XSendEvent(xw->display, xw->xdnd_source, False, 0, &e);
    XFlush(xw->display);
}

/* Handle an XDND client message. Returns false when @xe is something else. */
static bool x11_handle_xdnd(lui_window_x11_t *xw, const XEvent *xe)
{
    Atom msg = (Atom)xe->xclient.message_type;
    if (msg != xw->xdnd_enter && msg != xw->xdnd_position &&
        msg != xw->xdnd_leave && msg != xw->xdnd_drop)
        return false;
    if (!xw->file_drop) return true;

    Window source = (Window)xe->xclient.data.l[0];
    if (msg == xw->xdnd_enter) {
        xw->xdnd_source   = source;
        xw->xdnd_has_uris = false;
        if (!(xe->xclient.data.l[1] & 1)) {
            /* Up to three types are listed in the message itself. */
            for (int i = 2; i <= 4; i++)
                if ((Atom)xe->xclient.data.l[i] == xw->xdnd_uri_list)
                    xw->xdnd_has_uris = true;
        } else {
            Atom type = 0;
            int format = 0;
            unsigned long n = 0, after = 0;
            unsigned char *data = NULL;
            if (XGetWindowProperty(xw->display, source, xw->xdnd_type_list,
                                   0, 64, False, XA_ATOM, &type, &format, &n,
                                   &after, &data) == 0 && data) {
                const Atom *types = (const Atom *)data;
                for (unsigned long i = 0; format == 32 && i < n; i++)
                    if (types[i] == xw->xdnd_uri_list)
                        xw->xdnd_has_uris = true;
            }
            if (data) XFree(data);
        }
    } else if (msg == xw->xdnd_position) {
        xw->xdnd_source = source;
        x11_xdnd_reply(xw, xw->xdnd_status, xw->xdnd_has_uris ? 1 : 0,
                       xw->xdnd_has_uris ? (long)xw->xdnd_action_copy : 0);
    } else if (msg == xw->xdnd_leave) {
        xw->xdnd_source   = None;
        xw->xdnd_has_uris = false;
    } else if (xw->xdnd_has_uris) {          /* drop */
        xw->xdnd_source = source;
        XConvertSelection(xw->display, xw->xdnd_selection, xw->xdnd_uri_list,
                          xw->xdnd_selection, xw->xwindow,
                          (Time)xe->xclient.data.l[2]);
        XFlush(xw->display);    /* the paths arrive with SelectionNotify */
    } else {
        xw->xdnd_source = source;
        x11_xdnd_reply(xw, xw->xdnd_finished, 0, 0);
        xw->xdnd_source = None;
    }
    return true;
}

/* The dropped data has arrived: queue the paths and close the drag. */
static void x11_finish_drop(lui_window_x11_t *xw, const XEvent *xe)
{
    int added = 0;
    if (xe->xselection.property == xw->xdnd_selection) {
        Atom type = 0;
        int format = 0;
        unsigned long n = 0, after = 0;
        unsigned char *data = NULL;
        /* Xlib NUL-terminates 8-bit property data. INCR transfers, used
         * only for very large lists, have format 32 and are refused. */
        if (XGetWindowProperty(xw->display, xw->xwindow, xw->xdnd_selection,
                               0, 0x10000, True, AnyPropertyType, &type,
                               &format, &n, &after, &data) == 0 &&
            data && format == 8)
            added = x11_queue_drops(xw, (const char *)data);
        if (data) XFree(data);
    }
    if (xw->xdnd_source != None)
        x11_xdnd_reply(xw, xw->xdnd_finished, added ? 1 : 0,
                       added ? (long)xw->xdnd_action_copy : 0);
    xw->xdnd_source   = None;
    xw->xdnd_has_uris = false;
    xw->drop_events  += added;
}

/* Deliver one queued drop as an event. */
static bool x11_next_drop_event(lui_window_x11_t *xw, lui_event_t *out)
{
    if (xw->drop_events <= 0) return false;
    xw->drop_events--;
    memset(out, 0, sizeof *out);
    out->type = LUI_EVENT_FILE_DROP;
    return true;
}

/* -------------------------------------------------------------------------
 * Text input, through the user's input method if there is one
 * ------------------------------------------------------------------------- */
static void x11_im_destroyed(XIM im, XPointer client, XPointer call)
{
    /* The input method went away, and its contexts with it. */
    (void)im; (void)client; (void)call;
    g_im = NULL;
}

static void x11_open_im(void)
{
    if (!g_lui_x11.has_im) return;
    /* Xlib takes the character set from the locale, which is "C" unless the
     * application has set it. */
    const char *now = setlocale(LC_CTYPE, NULL);
    char *saved = now ? strdup(now) : NULL;
    setlocale(LC_CTYPE, "");
    XSetLocaleModifiers("");
    g_im = XOpenIM(g_display, NULL, NULL, NULL);
    if (!g_im) {                 /* e.g. the server in XMODIFIERS is not up */
        XSetLocaleModifiers("@im=none");
        g_im = XOpenIM(g_display, NULL, NULL, NULL);
    }
    if (g_im) {
        XIMCallback gone = { NULL, x11_im_destroyed };
        XSetIMValues(g_im, XNDestroyCallback, &gone, (void *)NULL);
    }
    if (saved) setlocale(LC_CTYPE, saved);
    free(saved);
}

static void x11_append_text(lui_window_x11_t *xw, const char *s, size_t n)
{
    const size_t left = xw->text_len - xw->text_at;
    char *joined = (char *)malloc(left + n);
    if (!joined) return;
    if (left) memcpy(joined, xw->text + xw->text_at, left);
    memcpy(joined + left, s, n);
    free(xw->text);
    xw->text = joined;
    xw->text_at = 0;
    xw->text_len = left + n;
}

/* Take as many whole characters as fit in one event. */
static bool x11_next_text_event(lui_window_x11_t *xw, lui_event_t *out)
{
    const size_t left = xw->text_len - xw->text_at;
    if (left == 0) return false;
    const char *s = xw->text + xw->text_at;
    memset(out, 0, sizeof(*out));
    size_t n = sizeof(out->data.text.text) - 1;
    if (left <= n) {
        n = left;
    } else {
        while (n > 1 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    }
    out->type = LUI_EVENT_TEXT_INPUT;
    memcpy(out->data.text.text, s, n);
    xw->text_at += n;
    return true;
}

/* Queue the text of a key press. */
static void x11_key_text(lui_window_x11_t *xw, const XEvent *xe, KeySym ks)
{
    /* Keycode 0 is text from the input method, not a key. */
    if (xe->xkey.keycode != 0 &&
        (x11_state_to_mods(xe->xkey.state) &
         (LUI_MOD_CTRL | LUI_MOD_ALT | LUI_MOD_SUPER)))
        return;
    if (!g_im || !xw->xic) {
        char text[8];
        if (x11_keysym_to_text(ks, xe->xkey.state, text))
            x11_append_text(xw, text, strlen(text));
        return;
    }
    XEvent copy = *xe;
    char small[64], *buf = small, *large = NULL;
    Status status = 0;
    KeySym sym = NoSymbol;
    int n = Xutf8LookupString(xw->xic, &copy.xkey, small, (int)sizeof small,
                              &sym, &status);
    if (status == XBufferOverflow && n > 0) {
        buf = large = (char *)malloc((size_t)n);
        if (!large) return;
        n = Xutf8LookupString(xw->xic, &copy.xkey, large, n, &sym, &status);
    }
    if ((status == XLookupChars || status == XLookupBoth) && n > 0 &&
        (unsigned char)buf[0] >= 0x20 && buf[0] != 0x7f)
        x11_append_text(xw, buf, (size_t)n);
    free(large);
}

/* Events of windows that are not ours: those the input method talks through. */
static bool x11_is_foreign(const XEvent *xe)
{
    for (const lui_window_x11_t *w = g_windows; w; w = w->next)
        if (xe->xany.window == w->xwindow) return false;
    return true;
}

static Bool x11_foreign_event(Display *display, XEvent *event, char *user)
{
    (void)display; (void)user;
    return x11_is_foreign(event);
}

/* Returns true if the event is not for the window to see. */
static bool x11_filter_event(XEvent *xe)
{
    if (g_lui_x11.has_im) {
        if (xe->type == MappingNotify) XRefreshKeyboardMapping(xe);
        if (XFilterEvent(xe, None)) return true;
    }
    return x11_is_foreign(xe);
}

/* Translate a raw XEvent into a lui_event_t.
 * Returns false if the event should be discarded. */
static bool x11_translate_event(lui_window_x11_t *xw,
                                  const XEvent *xe,
                                  lui_event_t *out)
{
    memset(out, 0, sizeof(*out));

    switch (xe->type) {
    case SelectionNotify:
        if (xe->xselection.selection != xw->xdnd_selection) return false;
        x11_finish_drop(xw, xe);
        return x11_next_drop_event(xw, out);

    case ClientMessage:
        if (x11_handle_xdnd(xw, xe)) return false;
        if ((Atom)xe->xclient.data.l[0] == xw->wm_delete_window) {
            out->type            = LUI_EVENT_QUIT;
            xw->base.should_close = true;
            return true;
        }
        return false;

    case Expose:
        if (xe->xexpose.count == 0) {
            out->type = LUI_EVENT_WINDOW_EXPOSE;
            return true;
        }
        return false;

    case ConfigureNotify: {
        /* ConfigureNotify reports physical pixels (window is physical-sized). */
        float s = xw->base.dpi_scale;
        int new_log_w = (int)(xe->xconfigure.width  / s + 0.5f);
        int new_log_h = (int)(xe->xconfigure.height / s + 0.5f);
        if (new_log_w != xw->base.logical_w || new_log_h != xw->base.logical_h) {
            xw->base.logical_w = new_log_w;
            xw->base.logical_h = new_log_h;
            /* Rebuild the XImage for the new physical size */
            x11_create_ximage(xw);
            out->type                  = LUI_EVENT_WINDOW_RESIZE;
            out->data.resize.width     = new_log_w;
            out->data.resize.height    = new_log_h;
            out->data.resize.dpi_scale = s;
            return true;
        }
        return false;
    }

    case UnmapNotify:
        xw->base.minimized=true;
        out->type=LUI_EVENT_WINDOW_FOCUS_OUT;
        return true;
    case MapNotify:
        xw->base.minimized=false;
        out->type=LUI_EVENT_WINDOW_EXPOSE;
        return true;

    case FocusIn:
        if (g_im && xw->xic) XSetICFocus(xw->xic);
        out->type = LUI_EVENT_WINDOW_FOCUS_IN;
        return true;

    case FocusOut:
        if (g_im && xw->xic) XUnsetICFocus(xw->xic);
        out->type = LUI_EVENT_WINDOW_FOCUS_OUT;
        return true;

    case KeyPress:
    case KeyRelease: {
        if (xe->type == KeyPress && xe->xkey.keycode == 0) {
            x11_key_text(xw, xe, NoSymbol);
            return x11_next_text_event(xw, out);
        }
        KeySym ks = XLookupKeysym((XKeyEvent *)&xe->xkey, 0);
        if (ks == NoSymbol)
            ks = (KeySym)xe->xkey.keycode;

        uint32_t mods = x11_state_to_mods(xe->xkey.state);

        if (xe->type == KeyPress) {
            out->type           = LUI_EVENT_KEY_DOWN;
            out->data.key.key      = x11_map_keysym(ks);
            out->data.key.scancode = xe->xkey.keycode;
            out->data.key.mods     = mods;
            out->data.key.repeat   = false; /* TODO: detect repeat */
            x11_key_text(xw, xe, ks);
        } else {
            out->type           = LUI_EVENT_KEY_UP;
            out->data.key.key      = x11_map_keysym(ks);
            out->data.key.scancode = xe->xkey.keycode;
            out->data.key.mods     = mods;
        }
        return true;
    }

    case MotionNotify: {
        /*
         * Report in physical pixel coordinates — canvas, layout, and
         * hit-testing all operate on the physical-pixel surface directly.
         */
        int x = xe->xmotion.x;
        int y = xe->xmotion.y;
        out->type              = LUI_EVENT_MOUSE_MOVE;
        out->data.mouse_move.x  = x;
        out->data.mouse_move.y  = y;
        out->data.mouse_move.dx = x - xw->last_mouse_x;
        out->data.mouse_move.dy = y - xw->last_mouse_y;
        xw->last_mouse_x = x;
        xw->last_mouse_y = y;
        return true;
    }

    case ButtonPress:
    case ButtonRelease: {
        int btn = xe->xbutton.button;
        /* X11 buttons 4/5 are scroll wheel */
        if (btn == 4 || btn == 5) {
            if (xe->type == ButtonPress) {
                out->type              = LUI_EVENT_SCROLL;
                out->data.scroll.x      = xe->xbutton.x;
                out->data.scroll.y      = xe->xbutton.y;
                out->data.scroll.delta_y = (btn == 4) ? -1.0f : 1.0f;
                out->data.scroll.mods    =
                    x11_state_to_mods(xe->xbutton.state);
            }
            return xe->type == ButtonPress;
        }
        lui_mouse_button_t mb;
        if      (btn == 1) mb = LUI_MOUSE_LEFT;
        else if (btn == 2) mb = LUI_MOUSE_MIDDLE;
        else               mb = LUI_MOUSE_RIGHT;

        out->type                     = (xe->type == ButtonPress)
                                         ? LUI_EVENT_MOUSE_DOWN
                                         : LUI_EVENT_MOUSE_UP;
        out->data.mouse_button.x       = xe->xbutton.x;
        out->data.mouse_button.y       = xe->xbutton.y;
        out->data.mouse_button.button  = mb;
        out->data.mouse_button.mods    = x11_state_to_mods(xe->xbutton.state);

        /* Double-click detection: same button, small movement, <=400 ms.
         * Multi-click restarts the run after a double-click. */
        if (xe->type == ButtonPress) {
            Time dt = xe->xbutton.time - xw->last_click_time;
            int  dx = xe->xbutton.x - xw->last_click_x;
            int  dy = xe->xbutton.y - xw->last_click_y;
            bool same = (xw->last_click_button == (unsigned int)btn)
                     && dx <= 4 && dx >= -4 && dy <= 4 && dy >= -4
                     && dt <= 400;
            xw->click_count = same
                ? (xw->click_count >= 2 ? 1 : xw->click_count + 1)
                : 1;
            xw->last_click_button = (unsigned int)btn;
            xw->last_click_x      = xe->xbutton.x;
            xw->last_click_y      = xe->xbutton.y;
            xw->last_click_time    = xe->xbutton.time;
        }
        out->data.mouse_button.clicks = xw->click_count > 0
                                      ? xw->click_count : 1;
        return true;
    }

    default:
        return false;
    }
}

/* -------------------------------------------------------------------------
 * Platform ops implementation
 * ------------------------------------------------------------------------- */

/* -------------------------------------------------------------------------
 * DPI detection
 *
 * Priority:
 *  1. Xft.dpi X resource  (set by most desktop environments)
 *  2. Physical screen size reported by the X server
 *
 * dpi_scale = dpi / 96, rounded to the nearest 0.25 increment,
 * clamped to [1.0, 4.0].
 * ------------------------------------------------------------------------- */
static float x11_detect_dpi_scale(void)
{
    float dpi = 96.0f;
    bool  have_xft_dpi = false;

    /* Method 1: Xft.dpi */
    const char *xft = XGetDefault(g_display, "Xft", "dpi");
    if (xft) {
        float v = 0.0f;
        if (sscanf(xft, "%f", &v) == 1 && v > 0.0f) {
            dpi = v;
            have_xft_dpi = true;
        }
    }
    if (!have_xft_dpi) {
        /* Method 2: physical screen dimensions */
        int    mm  = DisplayWidthMM(g_display, g_screen);
        int    px  = DisplayWidth(g_display, g_screen);
        if (mm > 0)
            dpi = (float)px * 25.4f / (float)mm;
    }

    float scale = dpi / 96.0f;

    /* Round to nearest 0.25 */
    scale = (float)((int)(scale * 4.0f + 0.5f)) / 4.0f;

    if (scale < 1.0f) scale = 1.0f;
    if (scale > 4.0f) scale = 4.0f;

    /* Many X11 setups report a generic 96 DPI even on 4K panels, so guess 2x
     * for a 3840px-wide desktop. An explicit Xft.dpi is trusted instead: it
     * may ask for a fractional scale such as 1.25x. */
    if (!have_xft_dpi && DisplayWidth(g_display, g_screen) >= 3840 &&
        scale < 2.0f)
        scale = 2.0f;

    return scale;
}

static bool x11_init(void)
{
    if (lui_x11_load(&g_lui_x11) != 0) {
        LUI_LOG_ERR("x11: cannot load libX11.so");
        return false;
    }

    g_display = XOpenDisplay(NULL);
    if (!g_display) {
        LUI_LOG_ERR("x11: cannot open display");
        lui_x11_unload(&g_lui_x11);
        return false;
    }
    g_screen = DefaultScreen(g_display);
    x11_open_im();
    return true;
}

static void x11_shutdown(void)
{
    if (g_display) {
        if (g_im) XCloseIM(g_im);
        g_im = NULL;
        XCloseDisplay(g_display);
        g_display = NULL;
    }
    lui_x11_unload(&g_lui_x11);
}

static lui_window_t *x11_window_create(const char *title,
                                        int w, int h,
                                        uint32_t flags)
{
    if (!g_display) return NULL;

    lui_window_x11_t *xw =
        (lui_window_x11_t *)calloc(1, sizeof(lui_window_x11_t));
    if (!xw) return NULL;

    /* Initialise base */
    xw->base.logical_w   = w;
    xw->base.logical_h   = h;
    xw->base.dpi_scale   = (flags & LUI_WINDOW_HDPI) ? x11_detect_dpi_scale() : 1.0f;
    xw->base.should_close = false;
    xw->display = g_display;
    xw->screen  = g_screen;

    /* Choose visual — default TrueColor visual */
    xw->visual = DefaultVisual(g_display, g_screen);
    xw->depth  = DefaultDepth(g_display, g_screen);

    /* Create the X11 window */
    XSetWindowAttributes swa;
    memset(&swa, 0, sizeof(swa));
    swa.background_pixel = BlackPixel(g_display, g_screen);
    swa.event_mask = (ExposureMask | KeyPressMask | KeyReleaseMask |
                      ButtonPressMask | ButtonReleaseMask |
                      PointerMotionMask | StructureNotifyMask |
                      FocusChangeMask);
    swa.bit_gravity  = StaticGravity;
    swa.backing_store = Always;

    /* Create the window at physical pixels so XPutImage blits 1:1. */
    int phys_w = (int)(w * xw->base.dpi_scale + 0.5f);
    int phys_h = (int)(h * xw->base.dpi_scale + 0.5f);

    xw->xwindow = XCreateWindow(
        g_display,
        RootWindow(g_display, g_screen),
        0, 0,
        (unsigned int)phys_w, (unsigned int)phys_h,
        0,
        xw->depth,
        InputOutput,
        xw->visual,
        CWBackPixel | CWEventMask | CWBitGravity | CWBackingStore,
        &swa
    );
    if (!xw->xwindow) {
        free(xw);
        return NULL;
    }

    /* Window hints */
    XSizeHints *sh = XAllocSizeHints();
    if (sh) {
        sh->flags = PMinSize;
        sh->min_width = sh->min_height = 1;
        if (!(flags & LUI_WINDOW_RESIZABLE)) {
            sh->flags    |= PMaxSize | PMinSize;
            sh->max_width  = sh->min_width  = phys_w;
            sh->max_height = sh->min_height = phys_h;
        }
        XSetWMNormalHints(g_display, xw->xwindow, sh);
        XFree(sh);
    }

    /* Title */
    XStoreName(g_display, xw->xwindow, title ? title : "");

    /* WM_DELETE_WINDOW protocol */
    xw->wm_delete_window = XInternAtom(g_display, "WM_DELETE_WINDOW", False);
    XSetWMProtocols(g_display, xw->xwindow, &xw->wm_delete_window, 1);

    /* Clipboard atoms */
    xw->clipboard_atom = XInternAtom(g_display, "CLIPBOARD", False);
    xw->utf8_atom      = XInternAtom(g_display, "UTF8_STRING", False);
    xw->targets_atom   = XInternAtom(g_display, "TARGETS", False);
    xw->prop_atom      = XInternAtom(g_display, "LIGHTUI_CLIP", False);

    /* XDND atoms; the window advertises itself in set_file_drop() */
    xw->xdnd_aware       = XInternAtom(g_display, "XdndAware", False);
    xw->xdnd_enter       = XInternAtom(g_display, "XdndEnter", False);
    xw->xdnd_position    = XInternAtom(g_display, "XdndPosition", False);
    xw->xdnd_status      = XInternAtom(g_display, "XdndStatus", False);
    xw->xdnd_leave       = XInternAtom(g_display, "XdndLeave", False);
    xw->xdnd_drop        = XInternAtom(g_display, "XdndDrop", False);
    xw->xdnd_finished    = XInternAtom(g_display, "XdndFinished", False);
    xw->xdnd_selection   = XInternAtom(g_display, "XdndSelection", False);
    xw->xdnd_action_copy = XInternAtom(g_display, "XdndActionCopy", False);
    xw->xdnd_type_list   = XInternAtom(g_display, "XdndTypeList", False);
    xw->xdnd_uri_list    = XInternAtom(g_display, "text/uri-list", False);

    /* GC */
    xw->gc = XCreateGC(g_display, xw->xwindow, 0, NULL);

    /* Allocate pixel buffer and XImage */
    if (!x11_create_ximage(xw)) {
        XDestroyWindow(g_display, xw->xwindow);
        free(xw);
        return NULL;
    }

    if (g_im)
        xw->xic = XCreateIC(g_im, XNInputStyle,
                            XIMPreeditNothing | XIMStatusNothing,
                            XNClientWindow, xw->xwindow,
                            XNFocusWindow, xw->xwindow, (void *)NULL);
    xw->next = g_windows;
    g_windows = xw;

    /* Show unless HIDDEN flag is set */
    if (!(flags & LUI_WINDOW_HIDDEN))
        XMapWindow(g_display, xw->xwindow);

    XFlush(g_display);
    if (!(flags & LUI_WINDOW_HIDDEN))
        x11_sync_configured_size(xw);
    xw->base.native_kind = 1;
    xw->base.native_surface = xw->visual;
    xw->base.native_display = xw->display;
    xw->base.native_window = (uintptr_t)xw->xwindow;
    return (lui_window_t *)xw;
}

static void x11_window_destroy(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw) return;

    /* Detach the SHM segment (if any) and free the heap buffer otherwise. */
    x11_release_backing(xw);

    for (lui_window_x11_t **p = &g_windows; *p; p = &(*p)->next)
        if (*p == xw) {
            *p = xw->next;
            break;
        }
    if (g_im && xw->xic) XDestroyIC(xw->xic);
    free(xw->text);

    if (xw->gc)      XFreeGC(xw->display, xw->gc);
    if (xw->xwindow) XDestroyWindow(xw->display, xw->xwindow);
    XFlush(xw->display);
    free(xw->clipboard);
    for (int i = 0; i < xw->drop_count; i++) free(xw->drops[i]);
    free(xw);
}

static void x11_window_show(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    XMapWindow(xw->display, xw->xwindow);
    XFlush(xw->display);
}

static void x11_window_hide(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    XUnmapWindow(xw->display, xw->xwindow);
    XFlush(xw->display);
}

static void x11_window_set_title(lui_window_t *win, const char *title)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    XStoreName(xw->display, xw->xwindow, title ? title : "");
    XFlush(xw->display);
}

static void x11_window_get_size(const lui_window_t *win, int *w, int *h)
{
    if (w) *w = win->logical_w;
    if (h) *h = win->logical_h;
}

static void x11_window_get_physical_size(const lui_window_t *win,
                                          int *w, int *h)
{
    if (w) *w = win->surface.width;
    if (h) *h = win->surface.height;
}

static lvg_surface_t *x11_window_get_surface(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    /* With shared memory the server reads the surface asynchronously.  Wait
     * for the previous present before the caller starts drawing into it.
     * By the time a normal frame loop gets here the server has usually
     * finished already, so this is effectively free. */
    if (xw->shm_pending) {
        XSync(xw->display, False);
        xw->shm_pending = false;
    }
    return &win->surface;
}

static void x11_window_present(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw->ximage) return;

    int phys_w = xw->base.surface.width;
    int phys_h = xw->base.surface.height;

    if (xw->shm_active) {
        XShmPutImage(xw->display, xw->xwindow, xw->gc, xw->ximage,
                     0, 0, 0, 0,
                     (unsigned int)phys_w, (unsigned int)phys_h,
                     False);
        xw->shm_pending = true;
    } else {
        /* Update the XImage data pointer in case the buffer was reallocated */
        xw->ximage->data = (char *)xw->base.surface.pixels;
        XPutImage(xw->display, xw->xwindow, xw->gc,
                  xw->ximage,
                  0, 0, 0, 0,
                  (unsigned int)phys_w,
                  (unsigned int)phys_h);
    }
    XFlush(xw->display);
}

/* Queue one clipped present.  The caller flushes once for the frame. */
static void x11_present_rect_nofush(lui_window_x11_t *xw,
                                     const lvg_rect_t *dirty)
{
    if (!xw->ximage || !dirty || dirty->width <= 0 || dirty->height <= 0)
        return;

    int x0 = dirty->x;
    int y0 = dirty->y;
    int x1 = dirty->x + dirty->width;
    int y1 = dirty->y + dirty->height;
    int phys_w = xw->base.surface.width;
    int phys_h = xw->base.surface.height;

    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > phys_w) x1 = phys_w;
    if (y1 > phys_h) y1 = phys_h;
    if (x1 <= x0 || y1 <= y0)
        return;

    if (xw->shm_active) {
        XShmPutImage(xw->display, xw->xwindow, xw->gc, xw->ximage,
                     x0, y0, x0, y0,
                     (unsigned int)(x1 - x0), (unsigned int)(y1 - y0),
                     False);
        xw->shm_pending = true;
    } else {
        XPutImage(xw->display, xw->xwindow, xw->gc,
                  xw->ximage,
                  x0, y0, x0, y0,
                  (unsigned int)(x1 - x0),
                  (unsigned int)(y1 - y0));
    }
}

static void x11_window_present_rect(lui_window_t *win, const lvg_rect_t *dirty)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw->ximage || !dirty || dirty->width <= 0 || dirty->height <= 0) {
        x11_window_present(win);
        return;
    }

    if (!xw->shm_active)
        xw->ximage->data = (char *)xw->base.surface.pixels;
    x11_present_rect_nofush(xw, dirty);
    XFlush(xw->display);
}

static void x11_window_present_rects(lui_window_t *win,
                                      const lvg_rect_t *rects, int count)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw->ximage || !rects || count <= 0) {
        x11_window_present(win);
        return;
    }

    if (!xw->shm_active)
        xw->ximage->data = (char *)xw->base.surface.pixels;
    for (int i = 0; i < count; i++)
        x11_present_rect_nofush(xw, &rects[i]);
    XFlush(xw->display);
}

static bool x11_window_clipboard_set_text(lui_window_t *win, const char *text)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw) return false;

    int len = text ? (int)strlen(text) : 0;
    char *copy = NULL;
    if (len > 0) {
        copy = (char *)malloc((size_t)len + 1);
        if (!copy) return false;
        memcpy(copy, text, (size_t)len + 1);
    }
    free(xw->clipboard);
    xw->clipboard     = copy;
    xw->clipboard_len = len;

    XSetSelectionOwner(xw->display, xw->clipboard_atom, xw->xwindow,
                       CurrentTime);
    XFlush(xw->display);
    return XGetSelectionOwner(xw->display, xw->clipboard_atom) == xw->xwindow;
}

/* Buffer a raw event for later replay (bounded; overflow is dropped). */
static void x11_queue_event(lui_window_x11_t *xw, const XEvent *xe)
{
    if (xw->n_queued < (int)(sizeof xw->queued / sizeof xw->queued[0]))
        xw->queued[xw->n_queued++] = *xe;
}

static char *x11_window_clipboard_get_text(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (!xw) return NULL;

    XConvertSelection(xw->display, xw->clipboard_atom, xw->utf8_atom,
                      xw->prop_atom, xw->xwindow, CurrentTime);
    XFlush(xw->display);

    /* Bounded wait for SelectionNotify, servicing requests from other
     * clipboard owners and buffering user events so none are lost. */
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bool got = false;
    for (;;) {
        while (XPending(xw->display)) {
            XEvent xe;
            XNextEvent(xw->display, &xe);
            if (x11_handle_selection(xw, &xe))
                continue;
            if (xe.type == SelectionNotify &&
                xe.xselection.selection == xw->clipboard_atom) {
                got = (xe.xselection.property != None);
                goto done;
            }
            x11_queue_event(xw, &xe);
        }
        struct timespec t1;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000
                + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        if (ms > 500)
            break;
        struct timespec nap = { 0, 1000000 };   /* 1 ms */
        nanosleep(&nap, NULL);
    }
done:;
    if (!got)
        return NULL;

    Atom type = None;
    int  fmt  = 0;
    unsigned long nitems = 0, after = 0;
    unsigned char *prop = NULL;
    if (XGetWindowProperty(xw->display, xw->xwindow, xw->prop_atom,
                           0, 0x7fffffff / 4, True, AnyPropertyType,
                           &type, &fmt, &nitems, &after, &prop) != 0)
        return NULL;
    if (!prop)
        return NULL;
    if (fmt != 8 || (type != xw->utf8_atom && type != XA_STRING)) {
        XFree(prop);
        return NULL;
    }

    char *out = (char *)malloc((size_t)nitems + 1);
    if (out) {
        memcpy(out, prop, (size_t)nitems);
        out[nitems] = '\0';
    }
    XFree(prop);
    return out;
}

/*
 * Service clipboard protocol events.  Returns true if @xe was an internal
 * selection event and has been fully handled (so the caller should not
 * translate it into a user event).
 */
static bool x11_handle_selection(lui_window_x11_t *xw, XEvent *xe)
{
    if (xe->type == SelectionRequest) {
        XSelectionRequestEvent *req = &xe->xselectionrequest;
        XSelectionEvent res;
        memset(&res, 0, sizeof res);
        res.type      = SelectionNotify;
        res.display   = req->display;
        res.requestor = req->requestor;
        res.selection = req->selection;
        res.target    = req->target;
        res.time      = req->time;
        res.property  = None;

        Atom prop = (req->property != None) ? req->property : req->target;

        if (req->target == xw->targets_atom) {
            Atom avail[3] = { xw->utf8_atom, XA_STRING, xw->targets_atom };
            XChangeProperty(req->display, req->requestor, prop, XA_ATOM, 32,
                            PropModeReplace, (unsigned char *)avail, 3);
            res.property = prop;
        } else if (req->target == xw->utf8_atom ||
                   req->target == XA_STRING) {
            Atom type = (req->target == XA_STRING) ? XA_STRING : xw->utf8_atom;
            XChangeProperty(req->display, req->requestor, prop, type, 8,
                            PropModeReplace,
                            (const unsigned char *)(xw->clipboard
                                                        ? xw->clipboard : ""),
                            xw->clipboard_len);
            res.property = prop;
        }

        XSendEvent(req->display, req->requestor, False, 0, (XEvent *)&res);
        XFlush(req->display);
        return true;
    }

    if (xe->type == SelectionClear) {
        if (xe->xselectionclear.selection == xw->clipboard_atom) {
            free(xw->clipboard);
            xw->clipboard     = NULL;
            xw->clipboard_len = 0;
        }
        return true;
    }

    return false;
}

static Bool x11_own_event(Display *display,XEvent *event,char *user)
{
    (void)display;
    return event->xany.window==((lui_window_x11_t *)user)->xwindow;
}

static void x11_window_set_file_drop(lui_window_t *win, bool enabled)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    xw->file_drop = enabled;
    if (enabled) {
        Atom version = 5;       /* highest XDND version understood */
        XChangeProperty(xw->display, xw->xwindow, xw->xdnd_aware, XA_ATOM, 32,
                        PropModeReplace, (const unsigned char *)&version, 1);
    } else {
        XDeleteProperty(xw->display, xw->xwindow, xw->xdnd_aware);
    }
    XFlush(xw->display);
}

static char *x11_window_take_dropped_file(lui_window_t *win)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (xw->drop_count == 0) return NULL;
    char *first = xw->drops[0];
    xw->drop_count--;
    memmove(xw->drops, xw->drops + 1,
            sizeof(char *) * (size_t)xw->drop_count);
    return first;
}

static bool x11_window_poll_event(lui_window_t *win, lui_event_t *ev)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (x11_next_text_event(xw, ev)) return true;
    if (x11_next_drop_event(xw, ev)) return true;
    for (;;) {
        XEvent xe;
        if (xw->n_queued > 0) {
            xe = xw->queued[0];
            xw->n_queued--;
            if (xw->n_queued > 0)
                memmove(xw->queued, xw->queued + 1,
                        sizeof(XEvent) * (size_t)xw->n_queued);
        } else {
            while (XCheckIfEvent(xw->display, &xe, x11_foreign_event, NULL))
                x11_filter_event(&xe);
            if (!XCheckIfEvent(xw->display,&xe,x11_own_event,(char *)xw))break;
        }
        if (x11_filter_event(&xe))
            continue;
        if (x11_handle_selection(xw, &xe))
            continue;
        if (xe.type == MotionNotify) {
            XEvent latest = xe;
            while (XCheckTypedWindowEvent(xw->display, xw->xwindow,
                                          MotionNotify, &latest))
                xe = latest;
        }
        if (x11_translate_event(xw, &xe, ev))
            return true;
    }
    return false;
}

static Bool x11_wanted_event(Display *display, XEvent *event, char *user)
{
    return x11_own_event(display, event, user) || x11_is_foreign(event);
}

static bool x11_window_wait_event(lui_window_t *win, lui_event_t *ev)
{
    lui_window_x11_t *xw = (lui_window_x11_t *)win;
    if (x11_next_text_event(xw, ev)) return true;
    if (x11_next_drop_event(xw, ev)) return true;
    for (;;) {
        XEvent xe;
        if (xw->n_queued > 0) {
            xe = xw->queued[0];
            xw->n_queued--;
            if (xw->n_queued > 0)
                memmove(xw->queued, xw->queued + 1,
                        sizeof(XEvent) * (size_t)xw->n_queued);
        } else {
            XIfEvent(xw->display,&xe,x11_wanted_event,(char *)xw);
        }
        if (x11_filter_event(&xe))
            continue;
        if (x11_handle_selection(xw, &xe))
            continue;
        if (x11_translate_event(xw, &xe, ev))
            return true;
    }
}

/* -------------------------------------------------------------------------
 * Platform ops table
 * ------------------------------------------------------------------------- */
const lui_platform_ops_t lui_platform_ops = {
    .init                    = x11_init,
    .shutdown                = x11_shutdown,
    .window_create           = x11_window_create,
    .window_destroy          = x11_window_destroy,
    .window_show             = x11_window_show,
    .window_hide             = x11_window_hide,
    .window_set_title        = x11_window_set_title,
    .window_get_size         = x11_window_get_size,
    .window_get_physical_size = x11_window_get_physical_size,
    .window_get_surface      = x11_window_get_surface,
    .window_present          = x11_window_present,
    .window_present_rect     = x11_window_present_rect,
    .window_present_rects    = x11_window_present_rects,
    .window_clipboard_set_text = x11_window_clipboard_set_text,
    .window_clipboard_get_text = x11_window_clipboard_get_text,
    .window_set_file_drop    = x11_window_set_file_drop,
    .window_take_dropped_file = x11_window_take_dropped_file,
    .window_poll_event       = x11_window_poll_event,
    .window_wait_event       = x11_window_wait_event,
};

#endif /* LUI_PLATFORM_X11 */
