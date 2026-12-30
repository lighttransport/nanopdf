/* Wayland seat and XKB input, loaded without xkbcommon development headers.
 * SPDX-License-Identifier: Apache-2.0 */
#include <dlfcn.h>
#include <poll.h>
#include <time.h>
static struct wl_seat *g_seat;
static struct wl_pointer *g_pointer;
static struct wl_keyboard *g_keyboard;
static lui_window_wayland_t *g_pointer_window, *g_keyboard_window;
static double g_repeat_at;
static int g_repeat_rate = 25, g_repeat_delay = 400;
static uint32_t g_repeat_key;
static int g_pointer_x, g_pointer_y;
static struct {
    void *lib, *context, *keymap, *state;
    void *(*context_new)(int);
    void (*context_unref)(void *);
    void *(*keymap_new_from_string)(void *, const char *, int, int);
    void (*keymap_unref)(void *);
    void *(*state_new)(void *);
    void (*state_unref)(void *);
    uint32_t (*state_update_mask)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
                                  uint32_t);
    uint32_t (*state_key_get_one_sym)(void *, uint32_t);
    int (*state_key_get_utf8)(void *, uint32_t, char *, size_t);
    int (*state_mod_name_is_active)(void *, const char *, int);
    int (*keymap_key_repeats)(void *, uint32_t);
} g_xkb;
static double wl_input_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}
static bool wl_xkb_load(void)
{
    g_xkb.lib = dlopen("libxkbcommon.so.0", RTLD_NOW | RTLD_LOCAL);
    if (!g_xkb.lib)
        return false;
#define XKB_LOAD(name)                                                                             \
    do {                                                                                           \
        void *p = dlsym(g_xkb.lib, "xkb_" #name);                                                  \
        memcpy(&g_xkb.name, &p, sizeof(p));                                                        \
        if (!p)                                                                                    \
            return false;                                                                          \
    } while (0)
    XKB_LOAD(context_new);
    XKB_LOAD(context_unref);
    XKB_LOAD(keymap_new_from_string);
    XKB_LOAD(keymap_unref);
    XKB_LOAD(state_new);
    XKB_LOAD(state_unref);
    XKB_LOAD(state_update_mask);
    XKB_LOAD(state_key_get_one_sym);
    XKB_LOAD(state_key_get_utf8);
    XKB_LOAD(state_mod_name_is_active);
    XKB_LOAD(keymap_key_repeats);
#undef XKB_LOAD
    g_xkb.context = g_xkb.context_new(0);
    return g_xkb.context != NULL;
}
static uint32_t wl_modifiers(void)
{
    if (!g_xkb.state)
        return 0;
    const char *names[] = {"Shift", "Control", "Mod1", "Mod4", "Lock", "Mod2"};
    const uint32_t flags[] = {LUI_MOD_SHIFT, LUI_MOD_CTRL, LUI_MOD_ALT,
                              LUI_MOD_SUPER, LUI_MOD_CAPS, LUI_MOD_NUM};
    uint32_t mods = 0;
    for (int i = 0; i < 6; i++)
        if (g_xkb.state_mod_name_is_active(g_xkb.state, names[i], 8) > 0)
            mods |= flags[i];
    return mods;
}
static void pointer_enter(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)data;
    (void)pointer;
    (void)serial;
    g_pointer_window = wl_surface_get_user_data(surface);
    g_pointer_x = wl_fixed_to_int(x);
    g_pointer_y = wl_fixed_to_int(y);
}
static void pointer_leave(void *data, struct wl_pointer *pointer, uint32_t serial,
                          struct wl_surface *surface)
{
    (void)data;
    (void)pointer;
    (void)serial;
    (void)surface;
    if (g_pointer_window) {
        lui_event_t e = {0};
        e.type = LUI_EVENT_MOUSE_MOVE;
        e.data.mouse_move.x = e.data.mouse_move.y = -1;
        wl_push_event(g_pointer_window, &e);
    }
    g_pointer_window = NULL;
}
static void pointer_motion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x,
                           wl_fixed_t y)
{
    (void)data;
    (void)pointer;
    (void)time;
    if (!g_pointer_window)
        return;
    lui_event_t e = {0};
    e.type = LUI_EVENT_MOUSE_MOVE;
    e.data.mouse_move.x = wl_fixed_to_int(x);
    e.data.mouse_move.y = wl_fixed_to_int(y);
    e.data.mouse_move.dx = e.data.mouse_move.x - g_pointer_x;
    e.data.mouse_move.dy = e.data.mouse_move.y - g_pointer_y;
    g_pointer_x = e.data.mouse_move.x;
    g_pointer_y = e.data.mouse_move.y;
    wl_push_event(g_pointer_window, &e);
}
static void pointer_button(void *data, struct wl_pointer *pointer, uint32_t serial, uint32_t time,
                           uint32_t button, uint32_t state)
{
    (void)data;
    (void)pointer;
    (void)serial;
    (void)time;
    if (!g_pointer_window)
        return;
    int b = button == 0x110   ? LUI_MOUSE_LEFT
            : button == 0x111 ? LUI_MOUSE_RIGHT
            : button == 0x112 ? LUI_MOUSE_MIDDLE
                              : 0;
    if (!b)
        return;
    lui_event_t e = {0};
    e.type = state ? LUI_EVENT_MOUSE_DOWN : LUI_EVENT_MOUSE_UP;
    e.data.mouse_button.button = b;
    e.data.mouse_button.x = g_pointer_x;
    e.data.mouse_button.y = g_pointer_y;
    e.data.mouse_button.mods = wl_modifiers();
    e.data.mouse_button.clicks = 1;
    wl_push_event(g_pointer_window, &e);
}
static void pointer_axis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis,
                         wl_fixed_t value)
{
    (void)data;
    (void)pointer;
    (void)time;
    if (!g_pointer_window)
        return;
    lui_event_t e = {0};
    e.type = LUI_EVENT_SCROLL;
    e.data.scroll.x = g_pointer_x;
    e.data.scroll.y = g_pointer_y;
    if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
        e.data.scroll.delta_y = (float)wl_fixed_to_double(value) / 10;
    else
        e.data.scroll.delta_x = (float)wl_fixed_to_double(value) / 10;
    wl_push_event(g_pointer_window, &e);
}
static const struct wl_pointer_listener input_pointer_listener = {.enter = pointer_enter,
                                                                  .leave = pointer_leave,
                                                                  .motion = pointer_motion,
                                                                  .button = pointer_button,
                                                                  .axis = pointer_axis};
static void keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd,
                            uint32_t size)
{
    (void)data;
    (void)keyboard;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || !g_xkb.context || !size) {
        close(fd);
        return;
    }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED)
        return;
    void *keymap = NULL, *state = NULL;
    if (map[size - 1] == 0)
        keymap = g_xkb.keymap_new_from_string(g_xkb.context, map, 1, 0);
    munmap(map, size);
    if (keymap)
        state = g_xkb.state_new(keymap);
    if (!state) {
        if (keymap)
            g_xkb.keymap_unref(keymap);
        return;
    }
    if (g_xkb.state)
        g_xkb.state_unref(g_xkb.state);
    if (g_xkb.keymap)
        g_xkb.keymap_unref(g_xkb.keymap);
    g_xkb.state = state;
    g_xkb.keymap = keymap;
    g_repeat_at = 0;
}
static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys)
{
    (void)data;
    (void)keyboard;
    (void)serial;
    (void)keys;
    g_keyboard_window = wl_surface_get_user_data(surface);
    if (g_keyboard_window) {
        lui_event_t e = {0};
        e.type = LUI_EVENT_WINDOW_FOCUS_IN;
        wl_push_event(g_keyboard_window, &e);
    }
}
static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface)
{
    (void)data;
    (void)keyboard;
    (void)serial;
    (void)surface;
    if (g_keyboard_window) {
        lui_event_t e = {0};
        e.type = LUI_EVENT_WINDOW_FOCUS_OUT;
        wl_push_event(g_keyboard_window, &e);
    }
    g_keyboard_window = NULL;
    g_repeat_at = 0;
}
static void keyboard_emit(uint32_t key, bool pressed, bool repeat)
{
    if (!g_keyboard_window || !g_xkb.state)
        return;
    lui_event_t e = {0};
    e.type = pressed ? LUI_EVENT_KEY_DOWN : LUI_EVENT_KEY_UP;
    e.data.key.key = (int)g_xkb.state_key_get_one_sym(g_xkb.state, key + 8);
    e.data.key.scancode = key;
    e.data.key.mods = wl_modifiers();
    e.data.key.repeat = repeat;
    wl_push_event(g_keyboard_window, &e);
    if (pressed && !(e.data.key.mods & (LUI_MOD_CTRL | LUI_MOD_ALT | LUI_MOD_SUPER))) {
        memset(&e, 0, sizeof(e));
        e.type = LUI_EVENT_TEXT_INPUT;
        int n = g_xkb.state_key_get_utf8(g_xkb.state, key + 8, e.data.text.text,
                                         sizeof(e.data.text.text));
        if (n > 0 && n < (int)sizeof(e.data.text.text) && (unsigned char)e.data.text.text[0] >= 32)
            wl_push_event(g_keyboard_window, &e);
    }
}
static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time,
                         uint32_t key, uint32_t state)
{
    (void)data;
    (void)keyboard;
    (void)serial;
    (void)time;
    keyboard_emit(key, state != 0, false);
    if (state && g_xkb.keymap && g_repeat_rate > 0 &&
        g_xkb.keymap_key_repeats(g_xkb.keymap, key + 8)) {
        g_repeat_key = key;
        g_repeat_at = wl_input_now() + g_repeat_delay * .001;
    } else if (!state && key == g_repeat_key)
        g_repeat_at = 0;
}
static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                               uint32_t depressed, uint32_t latched, uint32_t locked,
                               uint32_t group)
{
    (void)data;
    (void)keyboard;
    (void)serial;
    if (g_xkb.state)
        g_xkb.state_update_mask(g_xkb.state, depressed, latched, locked, 0, 0, group);
}
static void keyboard_repeat(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay)
{
    (void)data;
    (void)keyboard;
    g_repeat_rate = rate;
    g_repeat_delay = delay;
    if (rate <= 0)
        g_repeat_at = 0;
}
static const struct wl_keyboard_listener input_keyboard_listener = {.keymap = keyboard_keymap,
                                                                    .enter = keyboard_enter,
                                                                    .leave = keyboard_leave,
                                                                    .key = keyboard_key,
                                                                    .modifiers = keyboard_modifiers,
                                                                    .repeat_info = keyboard_repeat};
static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_pointer) {
        g_pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_pointer, &input_pointer_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_pointer) {
        wl_pointer_destroy(g_pointer);
        g_pointer = NULL;
        g_pointer_window = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_keyboard) {
        g_keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_keyboard, &input_keyboard_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_keyboard) {
        wl_keyboard_destroy(g_keyboard);
        g_keyboard = NULL;
        g_keyboard_window = NULL;
        g_repeat_at = 0;
    }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name)
{
    (void)data;
    (void)seat;
    (void)name;
}
static const struct wl_seat_listener input_seat_listener = {.capabilities = seat_capabilities,
                                                            .name = seat_name};
static bool wl_pump(int timeout)
{
    if (g_repeat_at) {
        int delay = (int)((g_repeat_at - wl_input_now()) * 1000);
        if (delay < 0)
            delay = 0;
        if (timeout < 0 || delay < timeout)
            timeout = delay;
    }
    while (wl_display_prepare_read(g_display) != 0)
        if (wl_display_dispatch_pending(g_display) < 0)
            return false;
    int flushed = wl_display_flush(g_display);
    struct pollfd pfd = {wl_display_get_fd(g_display), POLLIN, 0};
    if (flushed < 0 && errno == EAGAIN)
        pfd.events |= POLLOUT;
    int n = poll(&pfd, 1, timeout);
    if (n > 0 && (pfd.revents & POLLIN)) {
        if (wl_display_read_events(g_display) < 0)
            return false;
    } else
        wl_display_cancel_read(g_display);
    if (n < 0 && errno != EINTR)
        return false;
    if (pfd.revents & (POLLERR | POLLHUP))
        return false;
    if (wl_display_dispatch_pending(g_display) < 0)
        return false;
    if (g_repeat_at && wl_input_now() >= g_repeat_at) {
        keyboard_emit(g_repeat_key, true, true);
        g_repeat_at = wl_input_now() + 1.0 / g_repeat_rate;
    }
    return true;
}
static void wl_input_shutdown(void)
{
    if (g_pointer)
        wl_pointer_destroy(g_pointer);
    if (g_keyboard)
        wl_keyboard_destroy(g_keyboard);
    if (g_seat)
        wl_seat_destroy(g_seat);
    g_pointer = NULL;
    g_keyboard = NULL;
    g_seat = NULL;
    g_pointer_window = g_keyboard_window = NULL;
    g_repeat_at = 0;
    if (g_xkb.state)
        g_xkb.state_unref(g_xkb.state);
    if (g_xkb.keymap)
        g_xkb.keymap_unref(g_xkb.keymap);
    if (g_xkb.context)
        g_xkb.context_unref(g_xkb.context);
    if (g_xkb.lib)
        dlclose(g_xkb.lib);
    memset(&g_xkb, 0, sizeof(g_xkb));
}
