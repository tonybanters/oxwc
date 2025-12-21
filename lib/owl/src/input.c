#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <libudev.h>
#include <libinput.h>
#include <wayland-server-protocol.h>

typedef struct owl_keyboard {
    struct wl_resource *resource;
    struct wl_list link;
} owl_keyboard;

static uint32_t get_time_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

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

    bool handled = false;

    if (!handled) {
        uint32_t wl_state = state == LIBINPUT_KEY_STATE_PRESSED
            ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED;
    }
}

static int handle_libinput_event(int fd, uint32_t mask, void *data) {
    owl_display *display = data;

    if (libinput_dispatch(display->libinput) != 0) {
        fprintf(stderr, "owl: failed to dispatch libinput\n");
        return 0;
    }

    struct libinput_event *event;
    while ((event = libinput_get_event(display->libinput)) != NULL) {
        enum libinput_event_type type = libinput_event_get_type(event);

        switch (type) {
            case LIBINPUT_EVENT_KEYBOARD_KEY:
                handle_keyboard_key(display, libinput_event_get_keyboard_event(event));
                break;
            default:
                break;
        }

        libinput_event_destroy(event);
    }

    return 0;
}

void owl_input_init(owl_display *display) {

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
        }
        libinput_event_destroy(event);
    }

    display->pointer_x = 0;
    display->pointer_y = 0;
}

void owl_input_cleanup(owl_display *display) {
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
}
