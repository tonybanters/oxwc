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
