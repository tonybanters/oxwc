#define _GNU_SOURCE
#include "internal.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <libseat.h>
#include <libinput.h>
#include <xf86drm.h>
#include <wayland-server-core.h>

#define OWL_MAX_SESSION_DEVICES 64

typedef struct {
	int fd;
	int device_id;
} owl_session_device;

struct owl_session {
	struct libseat *seat;
	struct wl_event_source *event_source;
	bool active;
	bool needs_redraw;
	owl_session_device devices[OWL_MAX_SESSION_DEVICES];
	int device_count;
};

/**
 * restores drm master and resumes libinput. another vt may have set its own
 * modes, so every output drops its buffers and the next frame sets the mode
 * again. on the first activation none of this exists yet so it only sets active
 */
static void on_enable_seat(struct libseat *seat, void *userdata) {
	owl_display *display = userdata;
	if (!display->session) return;

	display->session->active = true;
	if (display->drm_fd >= 0) drmSetMaster(display->drm_fd);
	if (display->libinput) libinput_resume(display->libinput);

	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i]) {
			owl_output_drop_buffers(display->outputs[i]);
		}
	}
	display->session->needs_redraw = true;
}

/**
 * suspends libinput, drops drm master, then acks so the seat can go to another vt
 */
static void on_disable_seat(struct libseat *seat, void *userdata) {
	owl_display *display = userdata;
	if (!display->session) return;

	if (display->libinput) libinput_suspend(display->libinput);
	if (display->drm_fd >= 0) drmDropMaster(display->drm_fd);
	display->session->active = false;
	libseat_disable_seat(seat);
}

static const struct libseat_seat_listener seat_listener = {
	.enable_seat = on_enable_seat,
	.disable_seat = on_disable_seat,
};

static int handle_seat_event(int fd, uint32_t mask, void *data) {
	owl_display *display = data;
	if (!display->session || !display->session->seat) return 0;
	if (libseat_dispatch(display->session->seat, 0) < 0) {
		fprintf(stderr, "owl: libseat_dispatch failed: %s\n", strerror(errno));
	}
	return 0;
}

bool owl_session_init(owl_display *display) {
	owl_session *s = calloc(1, sizeof(*s));
	if (!s) return false;

	s->seat = libseat_open_seat(&seat_listener, display);
	if (!s->seat) {
		fprintf(stderr, "owl: libseat_open_seat failed: %s\n", strerror(errno));
		free(s);
		return false;
	}
	display->session = s;

	while (!s->active) {
		if (libseat_dispatch(s->seat, -1) < 0) {
			fprintf(stderr, "owl: libseat_dispatch (init) failed: %s\n", strerror(errno));
			libseat_close_seat(s->seat);
			free(s);
			display->session = NULL;
			return false;
		}
	}
	s->needs_redraw = false;

	int seat_fd = libseat_get_fd(s->seat);
	s->event_source = wl_event_loop_add_fd(display->event_loop, seat_fd,
		WL_EVENT_READABLE, handle_seat_event, display);

	return true;
}

void owl_session_cleanup(owl_display *display) {
	if (!display || !display->session) return;
	owl_session *s = display->session;

	if (s->event_source) wl_event_source_remove(s->event_source);

	while (s->device_count > 0) {
		int i = s->device_count - 1;
		libseat_close_device(s->seat, s->devices[i].device_id);
		close(s->devices[i].fd);
		s->device_count--;
	}

	if (s->seat) libseat_close_seat(s->seat);
	free(s);
	display->session = NULL;
}

/**
 * opens a device through libseat. the fd is tracked so close_device can
 * find the device_id
 */
int owl_session_open_device(owl_display *display, const char *path) {
	if (!display || !display->session || !display->session->seat) {
		errno = EINVAL;
		return -1;
	}
	owl_session *s = display->session;
	if (s->device_count >= OWL_MAX_SESSION_DEVICES) {
		errno = ENOMEM;
		return -1;
	}

	int fd = -1;
	int id = libseat_open_device(s->seat, path, &fd);
	if (id < 0) return -1;

	s->devices[s->device_count].fd = fd;
	s->devices[s->device_count].device_id = id;
	s->device_count++;
	return fd;
}

void owl_session_close_device(owl_display *display, int fd) {
	if (!display || !display->session || fd < 0) return;
	owl_session *s = display->session;

	for (int i = 0; i < s->device_count; i++) {
		if (s->devices[i].fd != fd) continue;
		libseat_close_device(s->seat, s->devices[i].device_id);
		close(s->devices[i].fd);
		s->devices[i] = s->devices[--s->device_count];
		return;
	}
}

bool owl_session_is_active(owl_display *display) {
	return display && display->session && display->session->active;
}

bool owl_session_take_needs_redraw(owl_display *display) {
	if (!display || !display->session) return false;
	if (!display->session->needs_redraw) return false;
	display->session->needs_redraw = false;
	return true;
}

void owl_vt_switch(owl_display *display, int vt) {
	if (!display || !display->session || !display->session->seat) return;
	if (vt < 1 || vt > 12) return;
	if (libseat_switch_session(display->session->seat, vt) < 0) {
		fprintf(stderr, "owl: vt switch failed: %s\n", strerror(errno));
	}
}
