#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <math.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <libudev.h>
#include <libinput.h>
#include <wayland-server-protocol.h>

static owl_log input_log = { .path = "/tmp/owl_input.log" };
static void input_debug(const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    owl_log_write(&input_log, fmt, args);
    va_end(args);
}

typedef struct owl_keyboard {
    struct wl_resource *resource;
    struct wl_list link;
} owl_keyboard;

typedef struct owl_pointer {
    struct wl_resource *resource;
    struct wl_list link;
    owl_display *display;
} owl_pointer;

static void track_device(owl_display *display, struct libinput_device *device);
static void untrack_device(owl_display *display, struct libinput_device *device);

static uint32_t get_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

void owl_seat_send_pointer_scroll(owl_display *display, const owl_scroll *scroll);

static int open_restricted(const char *path, int flags, void *user_data) {
    owl_display *display = user_data;
    int fd = owl_session_open_device(display, path);
    if (fd < 0) {
        fprintf(stderr, "owl: failed to open %s: %s\n", path, strerror(errno));
        return -errno;
    }
    return fd;
}

static void close_restricted(int fd, void *user_data) {
    owl_display *display = user_data;
    owl_session_close_device(display, fd);
}

static const struct libinput_interface libinput_interface = {
    .open_restricted = open_restricted,
    .close_restricted = close_restricted,
};

static void update_modifier_state(owl_display *display) {
    if (!display->xkb_state) {
        return;
    }

    display->modifier_state = 0;

    if (xkb_state_mod_name_is_active(display->xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE)) {
        display->modifier_state |= OWL_MOD_SHIFT;
    }
    if (xkb_state_mod_name_is_active(display->xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE)) {
        display->modifier_state |= OWL_MOD_CTRL;
    }
    if (xkb_state_mod_name_is_active(display->xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE)) {
        display->modifier_state |= OWL_MOD_ALT;
    }
    if (xkb_state_mod_name_is_active(display->xkb_state, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE)) {
        display->modifier_state |= OWL_MOD_SUPER;
    }
}

static void handle_keyboard_key(owl_display *display, struct libinput_event_keyboard *event) {
    uint32_t keycode = libinput_event_keyboard_get_key(event);
    enum libinput_key_state state = libinput_event_keyboard_get_key_state(event);

    if (display->xkb_state) {
        xkb_state_update_key(
            display->xkb_state,
            keycode + 8,
            state == LIBINPUT_KEY_STATE_PRESSED ? XKB_KEY_DOWN : XKB_KEY_UP
        );
        update_modifier_state(display);
    }

    if (state == LIBINPUT_KEY_STATE_PRESSED &&
        (display->modifier_state & OWL_MOD_CTRL) &&
        (display->modifier_state & OWL_MOD_ALT)) {
        if (keycode >= 59 && keycode <= 68) {
            owl_vt_switch(display, keycode - 58);
            return;
        }
        if (keycode == 87) {
            owl_vt_switch(display, 11);
            return;
        }
        if (keycode == 88) {
            owl_vt_switch(display, 12);
            return;
        }
    }

    xkb_keysym_t keysym = XKB_KEY_NoSymbol;
    if (display->xkb_state) {
        keysym = xkb_state_key_get_one_sym(display->xkb_state, keycode + 8);
    }

    xkb_keysym_t keysym_base = keysym;
    if (display->xkb_keymap) {
        const xkb_keysym_t *syms = NULL;
        xkb_layout_index_t layout = display->xkb_state ?
            xkb_state_key_get_layout(display->xkb_state, keycode + 8) : 0;
        if (xkb_keymap_key_get_syms_by_level(display->xkb_keymap, keycode + 8, layout, 0, &syms) > 0)
            keysym_base = syms[0];
    }

    struct owl_input input = {
        .keycode = keycode,
        .keysym = keysym,
        .keysym_base = keysym_base,
        .modifiers = display->modifier_state,
        .button = 0,
        .pointer_x = (int)display->pointer_x,
        .pointer_y = (int)display->pointer_y,
    };

    owl_input_event event_type = state == LIBINPUT_KEY_STATE_PRESSED
        ? OWL_INPUT_EVENT_KEY_PRESS : OWL_INPUT_EVENT_KEY_RELEASE;

    bool handled = false;
    if (!display->locked) {
        handled = owl_invoke_input_callback(display, event_type, &input);
    }

    if (!handled) {
        uint32_t wl_state = state == LIBINPUT_KEY_STATE_PRESSED
            ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
        owl_seat_send_key(display, keycode, wl_state);
    }
    owl_seat_send_modifiers(display);
}

static owl_window *find_window_at(
        owl_display *display,
        int x,
        int y,
        bool fullscreen
    ) {
    owl_output *output = owl_output_at(display, x, y);
    owl_window *window;
    wl_list_for_each(window, &display->windows, link) {
        if (!window->mapped || window->popup || window->fullscreen != fullscreen) {
            continue;
        }
        if (window->output && window->output != output) continue;
        if (x >= window->x && x < window->x + window->width &&
            y >= window->y && y < window->y + window->height) {
            return window;
        }
    }
    return NULL;
}

static void get_layer_surface_position(
        owl_layer_surface *ls,
        owl_output *output,
        int *x,
        int *y
    ) {
    int out_w = output->width;
    int out_h = output->height;
    int surf_w = ls->configured_width;
    int surf_h = ls->configured_height;

    if (ls->anchor & OWL_ANCHOR_LEFT) {
        *x = ls->margin_left;
    } else if (ls->anchor & OWL_ANCHOR_RIGHT) {
        *x = out_w - surf_w - ls->margin_right;
    } else {
        *x = (out_w - surf_w) / 2;
    }

    if (ls->anchor & OWL_ANCHOR_TOP) {
        *y = ls->margin_top;
    } else if (ls->anchor & OWL_ANCHOR_BOTTOM) {
        *y = out_h - surf_h - ls->margin_bottom;
    } else {
        *y = (out_h - surf_h) / 2;
    }
}

static owl_layer_surface *find_layer_surface_at(
        owl_display *display,
        int px,
        int py,
        owl_layer layer,
        int *out_x,
        int *out_y
    ) {
    for (int i = display->layer_surface_count - 1; i >= 0; i--) {
        owl_layer_surface *ls = display->layer_surfaces[i];
        if (!ls || ls->layer != layer || !ls->mapped || !ls->surface) continue;
        owl_output *output = ls->output;
        if (!output) continue;

        int w = ls->configured_width;
        int h = ls->configured_height;
        if (w <= 0 || h <= 0) continue;

        int x, y;
        get_layer_surface_position(ls, output, &x, &y);
        x += output->x;
        y += output->y;

        if (px >= x && px < x + w && py >= y && py < y + h) {
            *out_x = x;
            *out_y = y;
            return ls;
        }
    }
    return NULL;
}

static bool layer_target_at(
        owl_display *display,
        double px,
        double py,
        owl_layer layer,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    ) {
    int ls_x, ls_y;
    owl_layer_surface *ls = find_layer_surface_at(display, (int)px, (int)py, layer, &ls_x, &ls_y);
    if (!ls || !ls->surface) return false;

    owl_surface *target = owl_surface_tree_at(ls->surface, px - ls_x, py - ls_y, out_x, out_y);
    if (!target) {
        target = ls->surface;
        *out_x = px - ls_x;
        *out_y = py - ls_y;
    }
    *out_surface = target;
    return true;
}

static bool window_target_at(
        owl_display *display,
        double px,
        double py,
        bool fullscreen,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    ) {
    owl_window *window = find_window_at(display, (int)px, (int)py, fullscreen);
    if (!window || !window->surface) return false;

    double root_x = px - (window->x - window->geometry_x);
    double root_y = py - (window->y - window->geometry_y);
    owl_surface *target = owl_surface_tree_at(window->surface, root_x, root_y, out_x, out_y);
    if (!target) {
        target = window->surface;
        *out_x = root_x;
        *out_y = root_y;
    }
    *out_surface = target;
    return true;
}

/**
 * same order as rendering: popups, overlay, fullscreen, top layer, then windows
 */
static bool pointer_target_raw(
        owl_display *display,
        double px,
        double py,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    ) {
    if (owl_popup_surface_at(display, px, py, out_surface, out_x, out_y)) return true;
    if (layer_target_at(display, px, py, OWL_LAYER_OVERLAY, out_surface, out_x, out_y)) return true;
    if (window_target_at(display, px, py, true, out_surface, out_x, out_y)) return true;
    if (layer_target_at(display, px, py, OWL_LAYER_TOP, out_surface, out_x, out_y)) return true;
    if (window_target_at(display, px, py, false, out_surface, out_x, out_y)) return true;
    return false;
}

static bool pointer_target_at(
        owl_display *display,
        double px,
        double py,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    ) {
    if (!pointer_target_raw(display, px, py, out_surface, out_x, out_y)) return false;

    if (display->popup_grab && display->popup_grab->resource) {
        struct wl_client *grab_client = wl_resource_get_client(display->popup_grab->resource);
        if (wl_resource_get_client((*out_surface)->resource) != grab_client) return false;
    }
    return true;
}

static void update_pointer_focus(owl_display *display) {
    owl_surface *surface = NULL;
    double local_x = 0, local_y = 0;

    if (display->locked) {
        owl_output *output = owl_output_at(display, (int)display->pointer_x, (int)display->pointer_y);
        for (int i = 0; i < display->lock_surface_count; i++) {
            owl_session_lock_surface *lock_surface = display->lock_surfaces[i];
            if (!lock_surface || !output || lock_surface->output != output) continue;
            surface = lock_surface->surface;
            local_x = display->pointer_x - output->x;
            local_y = display->pointer_y - output->y;
            break;
        }
    } else {
        pointer_target_at(display, display->pointer_x, display->pointer_y,
                          &surface, &local_x, &local_y);
    }

    if (surface != display->pointer_focus) {
        owl_seat_set_pointer_focus(display, surface, local_x, local_y);
    }
}

static void pointer_moved(owl_display *display) {
    if (display->output_count > 0) {
        int min_x = 0, min_y = 0, max_x = 0, max_y = 0;
        for (int i = 0; i < display->output_count; i++) {
            owl_output *out = display->outputs[i];
            if (!out) continue;
            if (i == 0 || out->x < min_x) min_x = out->x;
            if (i == 0 || out->y < min_y) min_y = out->y;
            if (i == 0 || out->x + out->width > max_x) max_x = out->x + out->width;
            if (i == 0 || out->y + out->height > max_y) max_y = out->y + out->height;
        }
        if (display->pointer_x < min_x) display->pointer_x = min_x;
        if (display->pointer_y < min_y) display->pointer_y = min_y;
        if (display->pointer_x >= max_x) display->pointer_x = max_x - 1;
        if (display->pointer_y >= max_y) display->pointer_y = max_y - 1;
    }

    update_pointer_focus(display);

    owl_output *pointer_output = owl_output_at(display, (int)display->pointer_x, (int)display->pointer_y);
    if (display->pointer_output && display->pointer_output != pointer_output) {
        owl_render_frame(display, display->pointer_output);
    }
    display->pointer_output = pointer_output;
    if (pointer_output) {
        owl_render_frame(display, pointer_output);
    }

    struct owl_input input = {
        .keycode = 0,
        .keysym = 0,
        .modifiers = display->modifier_state,
        .button = 0,
        .pointer_x = (int)display->pointer_x,
        .pointer_y = (int)display->pointer_y,
    };

    owl_invoke_input_callback(display, OWL_INPUT_EVENT_POINTER_MOTION, &input);

    owl_surface *target = NULL;
    double local_x = 0, local_y = 0;
    bool on_surface = pointer_target_at(display, display->pointer_x, display->pointer_y,
                                        &target, &local_x, &local_y);

    if (display->current_drag.active) {
        owl_drag_update(display, get_time_ms(), local_x, local_y);
    } else if (on_surface) {
        owl_seat_send_pointer_motion(display, local_x, local_y);
    }
}

owl_surface *owl_surface_at(owl_display *display, double x, double y) {
    owl_surface *surface = NULL;
    double local_x, local_y;
    pointer_target_raw(display, x, y, &surface, &local_x, &local_y);
    return surface;
}

static void send_pointer_frame(owl_display *display) {
    if (!display->pointer_focus || !display->pointer_focus->resource) return;
    struct wl_client *client = wl_resource_get_client(display->pointer_focus->resource);

    owl_pointer *pointer;
    wl_list_for_each(pointer, &display->pointers, link) {
        if (wl_resource_get_client(pointer->resource) != client) continue;
        if (wl_resource_get_version(pointer->resource) >= 5)
            wl_pointer_send_frame(pointer->resource);
    }
}

/**
 * a locked pointer stays where it is, the client only gets the relative deltas
 */
static void handle_pointer_motion(owl_display *display, struct libinput_event_pointer *event) {
    double dx = libinput_event_pointer_get_dx(event);
    double dy = libinput_event_pointer_get_dy(event);

    owl_relative_pointer_send(display, libinput_event_pointer_get_time_usec(event), dx, dy,
                              libinput_event_pointer_get_dx_unaccelerated(event),
                              libinput_event_pointer_get_dy_unaccelerated(event));

    if (owl_pointer_is_locked(display)) {
        send_pointer_frame(display);
        return;
    }

    double old_x = display->pointer_x;
    double old_y = display->pointer_y;
    display->pointer_x += dx;
    display->pointer_y += dy;
    owl_pointer_confine(display, old_x, old_y);
    pointer_moved(display);
}

/**
 * acts like a motion event landing on x,y: clamps, refocuses, sends motion, redraws
 */
void owl_display_warp_pointer(owl_display *display, int x, int y) {
    if (!display) return;
    display->pointer_x = x;
    display->pointer_y = y;
    pointer_moved(display);
}

static void pointer_button(
        owl_display *display,
        uint32_t button,
        enum libinput_button_state state
    ) {
    struct owl_input input = {
        .keycode = 0,
        .keysym = 0,
        .modifiers = display->modifier_state,
        .button = button,
        .pointer_x = (int)display->pointer_x,
        .pointer_y = (int)display->pointer_y,
    };

    owl_input_event event_type = state == LIBINPUT_BUTTON_STATE_PRESSED
        ? OWL_INPUT_EVENT_BUTTON_PRESS : OWL_INPUT_EVENT_BUTTON_RELEASE;

    if (display->popup_grab && state == LIBINPUT_BUTTON_STATE_PRESSED) {
        owl_surface *target = NULL;
        double lx, ly;
        bool on_popup = owl_popup_surface_at(display, display->pointer_x, display->pointer_y,
                                             &target, &lx, &ly);
        struct wl_client *grab_client = display->popup_grab->resource
            ? wl_resource_get_client(display->popup_grab->resource) : NULL;
        if (!on_popup || !target || wl_resource_get_client(target->resource) != grab_client) {
            owl_popup_dismiss_grab(display);
            display->popup_grab_swallow_release = true;
            update_pointer_focus(display);
            return;
        }
    }

    if (display->popup_grab_swallow_release && state == LIBINPUT_BUTTON_STATE_RELEASED) {
        display->popup_grab_swallow_release = false;
        return;
    }

    if (owl_invoke_input_callback(display, event_type, &input)) {
        return;
    }

    if (display->current_drag.active && state == LIBINPUT_BUTTON_STATE_RELEASED) {
        owl_drag_drop(display);
    } else {
        uint32_t wl_state = state == LIBINPUT_BUTTON_STATE_PRESSED
            ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED;
        owl_seat_send_pointer_button(display, button, wl_state);
    }
}

static void handle_pointer_button(owl_display *display, struct libinput_event_pointer *event) {
    pointer_button(display, libinput_event_pointer_get_button(event),
                   libinput_event_pointer_get_button_state(event));
}

static void handle_gesture_swipe(
        owl_display *display,
        struct libinput_event_gesture *event,
        owl_gesture_event type
    ) {
    owl_gesture gesture = {
        .fingers = libinput_event_gesture_get_finger_count(event),
        .dx = (type == OWL_GESTURE_SWIPE_UPDATE) ? libinput_event_gesture_get_dx(event) : 0.0,
        .dy = (type == OWL_GESTURE_SWIPE_UPDATE) ? libinput_event_gesture_get_dy(event) : 0.0,
    };
    owl_invoke_gesture_callback(display, type, &gesture);
}

static void handle_pointer_scroll(
        owl_display *display,
        struct libinput_event_pointer *event,
        uint32_t source
    ) {
    static const enum libinput_pointer_axis axes[2] = {
        LIBINPUT_POINTER_AXIS_SCROLL_VERTICAL,
        LIBINPUT_POINTER_AXIS_SCROLL_HORIZONTAL,
    };
    owl_scroll scroll = { .source = source };
    for (int axis = 0; axis < 2; axis++) {
        if (!libinput_event_pointer_has_axis(event, axes[axis])) continue;
        scroll.has[axis] = true;
        scroll.value[axis] = libinput_event_pointer_get_scroll_value(event, axes[axis]);
        if (source == WL_POINTER_AXIS_SOURCE_WHEEL) {
            scroll.v120[axis] = (int32_t)libinput_event_pointer_get_scroll_value_v120(event, axes[axis]);
        }
    }
    owl_seat_send_pointer_scroll(display, &scroll);
}

static int handle_inject_command(int fd, uint32_t mask, void *data) {
    owl_display *display = data;

    char buffer[256];
    ssize_t bytes = read(fd, buffer, sizeof(buffer) - 1);
    if (bytes <= 0) return 0;
    buffer[bytes] = '\0';

    char *line = strtok(buffer, "\n");
    while (line) {
        int x, y, button, state, v120;
        if (sscanf(line, "motion %d %d", &x, &y) == 2) {
            display->pointer_x = x;
            display->pointer_y = y;
            pointer_moved(display);
        } else if (sscanf(line, "button %d %d", &button, &state) == 2) {
            pointer_button(display, button,
                state ? LIBINPUT_BUTTON_STATE_PRESSED : LIBINPUT_BUTTON_STATE_RELEASED);
        } else if (sscanf(line, "scroll %d", &v120) == 1) {
            owl_scroll scroll = {
                .source = WL_POINTER_AXIS_SOURCE_WHEEL,
                .has = { true },
                .value = { v120 / 8.0 },
                .v120 = { v120 },
            };
            owl_seat_send_pointer_scroll(display, &scroll);
        }
        line = strtok(NULL, "\n");
    }
    return 0;
}

static int handle_libinput_event(int fd, uint32_t mask, void *data) {
    owl_display *display = data;

    if (libinput_dispatch(display->libinput) != 0) {
        fprintf(stderr, "owl: failed to dispatch libinput\n");
        return 0;
    }

    owl_idle_notify_activity(display);

    for (int i = 0; i < display->output_count; i++) {
        if (display->outputs[i] && display->outputs[i]->powered_off) {
            owl_output_set_power(display->outputs[i], true);
        }
    }

    struct libinput_event *event;
    while ((event = libinput_get_event(display->libinput)) != NULL) {
        enum libinput_event_type type = libinput_event_get_type(event);

        switch (type) {
            case LIBINPUT_EVENT_KEYBOARD_KEY:
                handle_keyboard_key(display, libinput_event_get_keyboard_event(event));
                break;
            case LIBINPUT_EVENT_POINTER_MOTION:
                handle_pointer_motion(display, libinput_event_get_pointer_event(event));
                break;
            case LIBINPUT_EVENT_POINTER_BUTTON:
                handle_pointer_button(display, libinput_event_get_pointer_event(event));
                break;
            case LIBINPUT_EVENT_POINTER_SCROLL_WHEEL:
                handle_pointer_scroll(display, libinput_event_get_pointer_event(event),
                                      WL_POINTER_AXIS_SOURCE_WHEEL);
                break;
            case LIBINPUT_EVENT_POINTER_SCROLL_FINGER:
                handle_pointer_scroll(display, libinput_event_get_pointer_event(event),
                                      WL_POINTER_AXIS_SOURCE_FINGER);
                break;
            case LIBINPUT_EVENT_POINTER_SCROLL_CONTINUOUS:
                handle_pointer_scroll(display, libinput_event_get_pointer_event(event),
                                      WL_POINTER_AXIS_SOURCE_CONTINUOUS);
                break;
            case LIBINPUT_EVENT_GESTURE_SWIPE_BEGIN:
                handle_gesture_swipe(display, libinput_event_get_gesture_event(event), OWL_GESTURE_SWIPE_BEGIN);
                break;
            case LIBINPUT_EVENT_GESTURE_SWIPE_UPDATE:
                handle_gesture_swipe(display, libinput_event_get_gesture_event(event), OWL_GESTURE_SWIPE_UPDATE);
                break;
            case LIBINPUT_EVENT_GESTURE_SWIPE_END:
                handle_gesture_swipe(display, libinput_event_get_gesture_event(event), OWL_GESTURE_SWIPE_END);
                break;
            case LIBINPUT_EVENT_DEVICE_ADDED:
                track_device(display, libinput_event_get_device(event));
                break;
            case LIBINPUT_EVENT_DEVICE_REMOVED:
                untrack_device(display, libinput_event_get_device(event));
                break;
            default:
                break;
        }

        libinput_event_destroy(event);
    }

    return 0;
}

static int create_keymap_fd(owl_display *display) {
    if (!display->xkb_keymap) {
        return -1;
    }

    char *keymap_string = xkb_keymap_get_as_string(display->xkb_keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (!keymap_string) {
        return -1;
    }

    display->keymap_size = strlen(keymap_string) + 1;

    char name[] = "/tmp/owl-keymap-XXXXXX";
    int fd = mkstemp(name);
    if (fd < 0) {
        free(keymap_string);
        return -1;
    }

    unlink(name);

    if (ftruncate(fd, display->keymap_size) < 0) {
        close(fd);
        free(keymap_string);
        return -1;
    }

    void *ptr = mmap(NULL, display->keymap_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        close(fd);
        free(keymap_string);
        return -1;
    }

    memcpy(ptr, keymap_string, display->keymap_size);
    munmap(ptr, display->keymap_size);
    free(keymap_string);

    return fd;
}

void owl_input_init(owl_display *display) {
    if (display->headless) {
        display->xkb_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (display->xkb_context) {
            display->xkb_keymap = xkb_keymap_new_from_names(
                display->xkb_context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
            if (display->xkb_keymap) {
                display->xkb_state = xkb_state_new(display->xkb_keymap);
            }
        }
        display->keymap_fd = create_keymap_fd(display);

        const char *fifo_path = "/tmp/owl-headless-input";
        unlink(fifo_path);
        if (mkfifo(fifo_path, 0600) == 0) {
            int fifo_fd = open(fifo_path, O_RDWR | O_NONBLOCK);
            if (fifo_fd >= 0) {
                display->headless_input_source = wl_event_loop_add_fd(display->event_loop, fifo_fd,
                    WL_EVENT_READABLE, handle_inject_command, display);
                fprintf(stderr, "owl: headless input fifo at %s\n", fifo_path);
            }
        }

        return;
    }

    if (!display->udev) {
        display->udev = udev_new();
    }
    if (!display->udev) {
        fprintf(stderr, "owl: failed to create udev context\n");
        return;
    }

    display->libinput = libinput_udev_create_context(
        &libinput_interface, display, display->udev);

    if (!display->libinput) {
        fprintf(stderr, "owl: failed to create libinput context\n");
        udev_unref(display->udev);
        display->udev = NULL;
        return;
    }

    if (libinput_udev_assign_seat(display->libinput, "seat0") != 0) {
        fprintf(stderr, "owl: failed to assign seat\n");
        libinput_unref(display->libinput);
        display->libinput = NULL;
        udev_unref(display->udev);
        display->udev = NULL;
        return;
    }

    display->xkb_context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (display->xkb_context) {
        display->xkb_keymap = xkb_keymap_new_from_names(
            display->xkb_context, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);

        if (display->xkb_keymap) {
            display->xkb_state = xkb_state_new(display->xkb_keymap);
        }
    }

    display->keymap_fd = create_keymap_fd(display);

    int libinput_fd = libinput_get_fd(display->libinput);
    display->libinput_event_source = wl_event_loop_add_fd(
        display->event_loop, libinput_fd,
        WL_EVENT_READABLE, handle_libinput_event, display);

    libinput_dispatch(display->libinput);
    struct libinput_event *event;
    while ((event = libinput_get_event(display->libinput)) != NULL) {
        enum libinput_event_type type = libinput_event_get_type(event);
        if (type == LIBINPUT_EVENT_DEVICE_ADDED) {
            struct libinput_device *device = libinput_event_get_device(event);
            track_device(display, device);
        }
        libinput_event_destroy(event);
    }

    display->pointer_x = 0;
    display->pointer_y = 0;
}

void owl_input_cleanup(owl_display *display) {
    if (display->headless_input_source) {
        wl_event_source_remove(display->headless_input_source);
        display->headless_input_source = NULL;
    }
    if (display->libinput_event_source) {
        wl_event_source_remove(display->libinput_event_source);
        display->libinput_event_source = NULL;
    }

    if (display->keymap_fd >= 0) {
        close(display->keymap_fd);
        display->keymap_fd = -1;
    }

    if (display->xkb_state) {
        xkb_state_unref(display->xkb_state);
        display->xkb_state = NULL;
    }

    if (display->xkb_keymap) {
        xkb_keymap_unref(display->xkb_keymap);
        display->xkb_keymap = NULL;
    }

    if (display->xkb_context) {
        xkb_context_unref(display->xkb_context);
        display->xkb_context = NULL;
    }

    for (int i = 0; i < display->input_device_count; i++) {
        libinput_device_unref(display->input_devices[i]);
    }
    display->input_device_count = 0;

    if (display->libinput) {
        libinput_unref(display->libinput);
        display->libinput = NULL;
    }

    if (display->udev) {
        udev_unref(display->udev);
        display->udev = NULL;
    }

    free(display->accel_profile);
    display->accel_profile = NULL;
    free(display->touchpad_accel_profile);
    display->touchpad_accel_profile = NULL;
}

static void apply_device_config(owl_display *display, struct libinput_device *device) {
    bool is_touchpad = libinput_device_config_tap_get_finger_count(device) > 0;
    if (is_touchpad) {
        libinput_device_config_tap_set_enabled(device,
            display->tap_to_click ? LIBINPUT_CONFIG_TAP_ENABLED : LIBINPUT_CONFIG_TAP_DISABLED);
    }
    if (libinput_device_config_scroll_has_natural_scroll(device)) {
        libinput_device_config_scroll_set_natural_scroll_enabled(device, display->natural_scroll ? 1 : 0);
    }
    if (!libinput_device_config_accel_is_available(device)) return;

    const char *accel_profile = is_touchpad ? display->touchpad_accel_profile : display->accel_profile;
    if (accel_profile) {
        if (strcmp(accel_profile, "flat") == 0) {
            libinput_device_config_accel_set_profile(device, LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT);
        } else if (strcmp(accel_profile, "adaptive") == 0) {
            libinput_device_config_accel_set_profile(device, LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE);
        }
    }
    libinput_device_config_accel_set_speed(device, is_touchpad ? display->touchpad_pointer_accel : display->pointer_accel);
}

static void track_device(owl_display *display, struct libinput_device *device) {
    if (display->input_device_count >= OWL_MAX_INPUT_DEVICES) return;
    display->input_devices[display->input_device_count++] = libinput_device_ref(device);
    apply_device_config(display, device);
}

static void untrack_device(owl_display *display, struct libinput_device *device) {
    for (int i = 0; i < display->input_device_count; i++) {
        if (display->input_devices[i] != device) continue;
        libinput_device_unref(device);
        memmove(&display->input_devices[i], &display->input_devices[i + 1],
                (display->input_device_count - i - 1) * sizeof(struct libinput_device *));
        display->input_device_count--;
        return;
    }
}

void owl_set_touchpad_config(
        owl_display *display,
        bool tap,
        bool natural_scroll,
        const char *accel_profile,
        double pointer_accel
    ) {
    if (!display) return;
    display->tap_to_click = tap;
    display->natural_scroll = natural_scroll;
    free(display->touchpad_accel_profile);
    display->touchpad_accel_profile = accel_profile ? strdup(accel_profile) : NULL;
    display->touchpad_pointer_accel = pointer_accel;
    for (int i = 0; i < display->input_device_count; i++) {
        apply_device_config(display, display->input_devices[i]);
    }
}

void owl_set_mouse_config(owl_display *display, const char *accel_profile, double pointer_accel) {
    if (!display) return;
    free(display->accel_profile);
    display->accel_profile = accel_profile ? strdup(accel_profile) : NULL;
    display->pointer_accel = pointer_accel;
    for (int i = 0; i < display->input_device_count; i++) {
        apply_device_config(display, display->input_devices[i]);
    }
}

/**
 * clients get the new keymap right away, no restart needed
 */
void owl_set_keyboard_layout(
        owl_display *display,
        const char *layout,
        const char *variant,
        const char *options
    ) {
    if (!display || !display->xkb_context) return;
    if (!layout && !variant && !options && !display->xkb_custom) return;

    struct xkb_rule_names names = {
        .rules = NULL,
        .model = NULL,
        .layout = layout,
        .variant = variant,
        .options = options,
    };
    struct xkb_keymap *keymap = xkb_keymap_new_from_names(display->xkb_context, &names,
                                                          XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (!keymap) {
        fprintf(stderr, "owl: failed to compile keymap for layout %s\n", layout ? layout : "(default)");
        return;
    }

    if (display->xkb_state) xkb_state_unref(display->xkb_state);
    if (display->xkb_keymap) xkb_keymap_unref(display->xkb_keymap);
    display->xkb_keymap = keymap;
    display->xkb_state = xkb_state_new(keymap);
    display->modifier_state = 0;
    display->xkb_custom = layout || variant || options;

    if (display->keymap_fd >= 0) close(display->keymap_fd);
    display->keymap_fd = create_keymap_fd(display);
    if (display->keymap_fd < 0) return;

    owl_keyboard *keyboard;
    wl_list_for_each(keyboard, &display->keyboards, link) {
        wl_keyboard_send_keymap(keyboard->resource, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                display->keymap_fd, display->keymap_size);
    }
}

static void keyboard_release(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}

static const struct wl_keyboard_interface keyboard_interface = {
    .release = keyboard_release,
};

static void keyboard_destroy_handler(struct wl_resource *resource) {
    owl_keyboard *keyboard = wl_resource_get_user_data(resource);
    if (keyboard) {
        wl_list_remove(&keyboard->link);
        free(keyboard);
    }
}

/**
 * only the client under the pointer gets to change the cursor, otherwise
 * xwayland's root cursor (the X) shows up over wayland windows
 */
bool owl_pointer_focus_is_client(owl_display *display, struct wl_client *client) {
    owl_surface *focus = display->pointer_focus;
    return focus && focus->resource && wl_resource_get_client(focus->resource) == client;
}

static void pointer_set_cursor(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial,
        struct wl_resource *surface_resource,
        int32_t hotspot_x,
        int32_t hotspot_y
    ) {
    input_debug("pointer_set_cursor: surface_resource=%p hotspot=%d,%d\n",
                (void *)surface_resource, hotspot_x, hotspot_y);

    owl_pointer *pointer = wl_resource_get_user_data(resource);
    if (!pointer || !pointer->display) {
        input_debug("  no pointer or display\n");
        return;
    }

    owl_display *display = pointer->display;
    if (!owl_pointer_focus_is_client(display, client)) return;

    if (!surface_resource) {
        input_debug("  hiding cursor\n");
        display->cursor_surface = NULL;
        display->cursor_hidden = true;
        owl_display_request_frame(display);
        return;
    }

    owl_surface *cursor_surface = owl_surface_from_resource(surface_resource);
    if (!cursor_surface) {
        input_debug("  cursor surface not found\n");
        return;
    }

    input_debug("  cursor surface=%p has_content=%d\n",
                (void *)cursor_surface, cursor_surface->has_content);

    display->cursor_surface = cursor_surface;
    display->cursor_hotspot_x = hotspot_x;
    display->cursor_hotspot_y = hotspot_y;
    display->cursor_hidden = false;
    owl_display_request_frame(display);
}

static void pointer_release(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}

static const struct wl_pointer_interface pointer_interface = {
    .set_cursor = pointer_set_cursor,
    .release = pointer_release,
};

static void pointer_destroy_handler(struct wl_resource *resource) {
    owl_pointer *pointer = wl_resource_get_user_data(resource);
    if (pointer) {
        wl_list_remove(&pointer->link);
        free(pointer);
    }
}

static void seat_get_pointer(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    owl_display *display = wl_resource_get_user_data(resource);
    input_debug("seat_get_pointer: client=%p id=%u\n", (void *)client, id);

    owl_pointer *pointer = calloc(1, sizeof(owl_pointer));
    if (!pointer) {
        wl_resource_post_no_memory(resource);
        return;
    }

    uint32_t version = wl_resource_get_version(resource);
    pointer->resource = wl_resource_create(client, &wl_pointer_interface, version, id);
    if (!pointer->resource) {
        free(pointer);
        wl_resource_post_no_memory(resource);
        return;
    }

    pointer->display = display;
    wl_resource_set_implementation(pointer->resource, &pointer_interface, pointer, pointer_destroy_handler);
    wl_list_insert(&display->pointers, &pointer->link);
}

static void seat_get_keyboard(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
    owl_display *display = wl_resource_get_user_data(resource);
    input_debug("seat_get_keyboard: client=%p id=%u\n", (void *)client, id);

    owl_keyboard *keyboard = calloc(1, sizeof(owl_keyboard));
    if (!keyboard) {
        wl_resource_post_no_memory(resource);
        return;
    }

    uint32_t version = wl_resource_get_version(resource);
    input_debug("  version=%u\n", version);
    keyboard->resource = wl_resource_create(client, &wl_keyboard_interface, version, id);
    if (!keyboard->resource) {
        free(keyboard);
        wl_resource_post_no_memory(resource);
        return;
    }

    wl_resource_set_implementation(keyboard->resource, &keyboard_interface, keyboard, keyboard_destroy_handler);
    wl_list_insert(&display->keyboards, &keyboard->link);
    input_debug("  keyboard resource=%p\n", (void *)keyboard->resource);

    if (display->keymap_fd >= 0) {
        input_debug("  sending keymap fd=%d size=%u\n", display->keymap_fd, display->keymap_size);
        wl_keyboard_send_keymap(keyboard->resource, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1,
                                display->keymap_fd, display->keymap_size);
    }

    if (version >= 4) {
        int32_t rate = display->keyboard_repeat_rate > 0 ? display->keyboard_repeat_rate : 35;
        int32_t delay = display->keyboard_repeat_delay > 0 ? display->keyboard_repeat_delay : 200;
        input_debug("  sending repeat_info rate=%d delay=%d\n", rate, delay);
        wl_keyboard_send_repeat_info(keyboard->resource, rate, delay);
    }
    input_debug("seat_get_keyboard done\n");
}

static void seat_get_touch(struct wl_client *client, struct wl_resource *resource, uint32_t id) {
}

static void seat_release(struct wl_client *client, struct wl_resource *resource) {
    wl_resource_destroy(resource);
}

static const struct wl_seat_interface seat_interface = {
    .get_pointer = seat_get_pointer,
    .get_keyboard = seat_get_keyboard,
    .get_touch = seat_get_touch,
    .release = seat_release,
};

static void seat_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
    owl_display *display = data;

    uint32_t bound_version = version < 8 ? version : 8;
    struct wl_resource *resource = wl_resource_create(client, &wl_seat_interface, bound_version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }

    wl_resource_set_implementation(resource, &seat_interface, display, NULL);

    wl_seat_send_capabilities(resource, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);

    if (bound_version >= 2) {
        wl_seat_send_name(resource, "seat0");
    }
}

void owl_seat_init(owl_display *display) {
    wl_list_init(&display->keyboards);
    wl_list_init(&display->pointers);

    display->seat_global = wl_global_create(display->wayland_display,
        &wl_seat_interface, 8, display, seat_bind);

    if (!display->seat_global) {
        fprintf(stderr, "owl: failed to create wl_seat global\n");
        return;
    }
}

void owl_seat_cleanup(owl_display *display) {
    if (display->seat_global) {
        wl_global_destroy(display->seat_global);
        display->seat_global = NULL;
    }
}

void owl_seat_set_keyboard_focus(owl_display *display, owl_surface *surface) {
    input_debug("owl_seat_set_keyboard_focus: surface=%p current_focus=%p\n",
                (void *)surface, (void *)display->keyboard_focus);

    if (display->keyboard_focus == surface) {
        input_debug("  same surface, returning\n");
        return;
    }

    uint32_t serial = wl_display_next_serial(display->wayland_display);
    input_debug("  serial=%u\n", serial);

    if (display->keyboard_focus) {
        struct wl_client *old_client = wl_resource_get_client(display->keyboard_focus->resource);
        input_debug("  sending leave to old client %p\n", (void *)old_client);
        owl_keyboard *keyboard;
        wl_list_for_each(keyboard, &display->keyboards, link) {
            if (wl_resource_get_client(keyboard->resource) == old_client) {
                input_debug("    sending leave to keyboard %p\n", (void *)keyboard->resource);
                wl_keyboard_send_leave(keyboard->resource, serial, display->keyboard_focus->resource);
            }
        }
    }

    display->keyboard_focus = surface;

    if (surface) {
        struct wl_client *new_client = wl_resource_get_client(surface->resource);
        input_debug("  sending enter to new client %p\n", (void *)new_client);
        struct wl_array keys;
        wl_array_init(&keys);

        int keyboard_count = 0;
        owl_keyboard *keyboard;
        wl_list_for_each(keyboard, &display->keyboards, link) {
            keyboard_count++;
        }
        input_debug("  total keyboards: %d\n", keyboard_count);

        wl_list_for_each(keyboard, &display->keyboards, link) {
            input_debug("    checking keyboard %p client=%p\n",
                        (void *)keyboard->resource,
                        (void *)wl_resource_get_client(keyboard->resource));
            if (wl_resource_get_client(keyboard->resource) == new_client) {
                input_debug("    sending enter to keyboard %p\n", (void *)keyboard->resource);
                wl_keyboard_send_enter(keyboard->resource, serial, surface->resource, &keys);
                input_debug("    enter sent\n");
            }
        }

        wl_array_release(&keys);
        input_debug("  sending modifiers\n");
        owl_seat_send_modifiers(display);
        input_debug("  modifiers sent\n");

        owl_selection_send_offer(display, new_client);
        owl_primary_send_offer(display, new_client);
    }
    input_debug("owl_seat_set_keyboard_focus done\n");
}

void owl_seat_set_pointer_focus(
        owl_display *display,
        owl_surface *surface,
        double x,
        double y
    ) {
    if (display->pointer_focus == surface) {
        return;
    }

    input_debug("pointer_focus: %p -> %p at %.0f,%.0f\n",
                (void *)display->pointer_focus, (void *)surface, x, y);

    uint32_t serial = wl_display_next_serial(display->wayland_display);

    if (display->pointer_focus) {
        struct wl_client *old_client = wl_resource_get_client(display->pointer_focus->resource);
        owl_pointer *pointer;
        wl_list_for_each(pointer, &display->pointers, link) {
            if (wl_resource_get_client(pointer->resource) == old_client) {
                wl_pointer_send_leave(pointer->resource, serial, display->pointer_focus->resource);
                if (wl_resource_get_version(pointer->resource) >= 5)
                    wl_pointer_send_frame(pointer->resource);
            }
        }
    }

    display->pointer_focus = surface;
    display->cursor_surface = NULL;
    display->cursor_hidden = false;
    display->cursor_shape = 0;
    owl_display_request_frame(display);

    if (surface) {
        struct wl_client *new_client = wl_resource_get_client(surface->resource);
        float unscaled = owl_surface_unscaled_factor(surface);
        x *= unscaled;
        y *= unscaled;
        owl_pointer *pointer;
        wl_list_for_each(pointer, &display->pointers, link) {
            if (wl_resource_get_client(pointer->resource) == new_client) {
                input_debug("  pointer enter -> resource %p surface %p\n",
                            (void *)pointer->resource, (void *)surface->resource);
                wl_pointer_send_enter(pointer->resource, serial, surface->resource,
                                      wl_fixed_from_double(x), wl_fixed_from_double(y));
                if (wl_resource_get_version(pointer->resource) >= 5)
                    wl_pointer_send_frame(pointer->resource);
            }
        }
    }

    owl_pointer_constraints_focus_changed(display, surface);
}

void owl_seat_send_key(owl_display *display, uint32_t key, uint32_t state) {
    if (!display->keyboard_focus) {
        return;
    }

    struct wl_client *client = wl_resource_get_client(display->keyboard_focus->resource);
    uint32_t serial = wl_display_next_serial(display->wayland_display);
    uint32_t time = get_time_ms();

    owl_keyboard *keyboard;
    wl_list_for_each(keyboard, &display->keyboards, link) {
        if (wl_resource_get_client(keyboard->resource) == client) {
            wl_keyboard_send_key(keyboard->resource, serial, time, key, state);
        }
    }
}

void owl_seat_send_modifiers(owl_display *display) {
    if (!display->keyboard_focus || !display->xkb_state) {
        return;
    }

    struct wl_client *client = wl_resource_get_client(display->keyboard_focus->resource);
    uint32_t serial = wl_display_next_serial(display->wayland_display);
    uint32_t depressed = xkb_state_serialize_mods(display->xkb_state, XKB_STATE_MODS_DEPRESSED);
    uint32_t latched = xkb_state_serialize_mods(display->xkb_state, XKB_STATE_MODS_LATCHED);
    uint32_t locked = xkb_state_serialize_mods(display->xkb_state, XKB_STATE_MODS_LOCKED);
    uint32_t group = xkb_state_serialize_layout(display->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE);

    owl_keyboard *keyboard;
    wl_list_for_each(keyboard, &display->keyboards, link) {
        if (wl_resource_get_client(keyboard->resource) == client) {
            wl_keyboard_send_modifiers(keyboard->resource, serial, depressed, latched, locked, group);
        }
    }
}

void owl_seat_send_pointer_motion(owl_display *display, double x, double y) {
    if (!display->pointer_focus) {
        return;
    }

    struct wl_client *client = wl_resource_get_client(display->pointer_focus->resource);
    uint32_t time = get_time_ms();
    float unscaled = owl_surface_unscaled_factor(display->pointer_focus);
    x *= unscaled;
    y *= unscaled;

    owl_pointer *pointer;
    wl_list_for_each(pointer, &display->pointers, link) {
        if (wl_resource_get_client(pointer->resource) == client) {
            wl_pointer_send_motion(pointer->resource, time,
                                   wl_fixed_from_double(x), wl_fixed_from_double(y));
            if (wl_resource_get_version(pointer->resource) >= 5)
                wl_pointer_send_frame(pointer->resource);
        }
    }
}

void owl_seat_send_pointer_button(owl_display *display, uint32_t button, uint32_t state) {
    if (!display->pointer_focus) {
        return;
    }

    struct wl_client *client = wl_resource_get_client(display->pointer_focus->resource);
    uint32_t serial = wl_display_next_serial(display->wayland_display);
    uint32_t time = get_time_ms();

    owl_pointer *pointer;
    wl_list_for_each(pointer, &display->pointers, link) {
        if (wl_resource_get_client(pointer->resource) == client) {
            wl_pointer_send_button(pointer->resource, serial, time, button, state);
            if (wl_resource_get_version(pointer->resource) >= 5)
                wl_pointer_send_frame(pointer->resource);
        }
    }
}

/**
 * wheels also send their notches, value120 or whole steps for clients older
 * than seat v8. without them gtk and firefox scroll a wheel like a touchpad
 */
void owl_seat_send_pointer_scroll(owl_display *display, const owl_scroll *scroll) {
    if (!display->pointer_focus) {
        return;
    }

    bool wheel = scroll->source == WL_POINTER_AXIS_SOURCE_WHEEL;
    bool finger = scroll->source == WL_POINTER_AXIS_SOURCE_FINGER;
    float factor = finger ? display->touchpad_scroll_factor : display->scroll_factor;
    if (factor <= 0.0f) factor = 1.0f;

    double value[2] = { 0 };
    int32_t v120[2] = { 0 };
    int32_t steps[2] = { 0 };
    for (int axis = 0; axis < 2; axis++) {
        if (!scroll->has[axis]) continue;
        value[axis] = scroll->value[axis] * factor;
        if (!wheel) continue;
        v120[axis] = (int32_t)lround(scroll->v120[axis] * factor);
        display->scroll_accumulated[axis] += v120[axis];
        steps[axis] = display->scroll_accumulated[axis] / 120;
        display->scroll_accumulated[axis] -= steps[axis] * 120;
    }

    struct wl_client *client = wl_resource_get_client(display->pointer_focus->resource);
    uint32_t time = get_time_ms();

    owl_pointer *pointer;
    wl_list_for_each(pointer, &display->pointers, link) {
        if (wl_resource_get_client(pointer->resource) != client) continue;

        uint32_t version = wl_resource_get_version(pointer->resource);
        if (version >= 5) wl_pointer_send_axis_source(pointer->resource, scroll->source);
        for (uint32_t axis = 0; axis < 2; axis++) {
            if (!scroll->has[axis]) continue;
            if (value[axis] == 0.0) {
                if (finger && version >= 5) wl_pointer_send_axis_stop(pointer->resource, time, axis);
                continue;
            }
            if (version >= 8) {
                if (v120[axis]) wl_pointer_send_axis_value120(pointer->resource, axis, v120[axis]);
            } else if (version >= 5) {
                if (steps[axis]) wl_pointer_send_axis_discrete(pointer->resource, axis, steps[axis]);
            }
            wl_pointer_send_axis(pointer->resource, time, axis, wl_fixed_from_double(value[axis]));
        }
        if (version >= 5) wl_pointer_send_frame(pointer->resource);
    }
}

void owl_set_scroll_factor(owl_display *display, float mouse, float touchpad) {
    if (!display) return;
    display->scroll_factor = mouse;
    display->touchpad_scroll_factor = touchpad;
}

