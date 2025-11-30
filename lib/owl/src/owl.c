#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <gbm.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <drm_fourcc.h>

static FILE *debug_log = NULL;

static void debug(const char *fmt, ...) {
	if (!debug_log) {
		const char *path = getenv("OWL_LOG");
		debug_log = fopen(path ? path : "/tmp/owl.log", "w");
	}
	if (debug_log) {
		va_list args;
		va_start(args, fmt);
		vfprintf(debug_log, fmt, args);
		va_end(args);
		fflush(debug_log);
	}
}

static void client_destroyed(struct wl_listener *listener, void *data) {
	free(listener);
}

static void client_created(struct wl_listener *listener, void *data) {
	struct wl_client *client = data;

	struct wl_listener *destroy_listener = malloc(sizeof(struct wl_listener));
	if (destroy_listener) {
		destroy_listener->notify = client_destroyed;
		wl_client_add_destroy_listener(client, destroy_listener);
	}
}

static struct wl_listener client_created_listener = {
	.notify = client_created,
};

/**
 * picks the first card with a monitor plugged in, so an unused igpu on card0
 * doesn't win. falls back to the first usable card if nothing is connected
 */
static int open_drm_device(owl_display *display) {
	const char *drm_paths[] = {
		"/dev/dri/card0", "/dev/dri/card1", "/dev/dri/card2", "/dev/dri/card3", NULL
	};
	int fallback = -1;

	for (int i = 0; drm_paths[i] != NULL; i++) {

		uint64_t has_dumb = 0;
	}

	return fallback;
}

static bool init_gbm(owl_display *display) {
	display->gbm_device = gbm_create_device(display->drm_fd);
	if (!display->gbm_device) {
		fprintf(stderr, "owl: failed to create GBM device\n");
		return false;
	}
	return true;
}

owl_display *owl_display_create(void) {
	owl_display *display = calloc(1, sizeof(owl_display));
	if (!display) return NULL;

	wl_list_init(&display->windows);

	display->wayland_display = wl_display_create();
	if (!display->wayland_display) {
		free(display);
		return NULL;
	}

	display->socket_name = wl_display_add_socket_auto(display->wayland_display);
	if (!display->socket_name) {
		fprintf(stderr, "owl: failed to add wayland socket\n");
		wl_display_destroy(display->wayland_display);
		free(display);
		return NULL;
	}

	fprintf(stderr, "owl: listening on %s\n", display->socket_name);

	display->event_loop = wl_display_get_event_loop(display->wayland_display);

	signal(SIGPIPE, SIG_IGN);

	display->drm_fd = -1;

	display->drm_fd = open_drm_device(display);
	if (display->drm_fd < 0) {
		fprintf(stderr, "owl: failed to open DRM device\n");
		wl_display_destroy(display->wayland_display);
		free(display);
		return NULL;
	}

	if (!init_gbm(display)) {
		wl_display_destroy(display->wayland_display);
		free(display);
		return NULL;
	}

	wl_display_add_client_created_listener(display->wayland_display, &client_created_listener);

	display->running = false;

	return display;
}

void owl_display_destroy(owl_display *display) {
	if (!display) return;

	for (int i = 0; i < 2; i++) {
		if (display->signal_sources[i]) wl_event_source_remove(display->signal_sources[i]);
		display->signal_sources[i] = NULL;
	}

	if (display->wayland_display) wl_display_destroy_clients(display->wayland_display);
	if (display->gbm_device) gbm_device_destroy(display->gbm_device);
	if (display->drm_fd >= 0) {
		display->drm_fd = -1;
	}
	if (display->wayland_display) wl_display_destroy(display->wayland_display);

	free(display);
}

void owl_display_run(owl_display *display) {
	if (!display) return;

	display->running = true;

	while (display->running) {
		wl_display_flush_clients(display->wayland_display);
		wl_event_loop_dispatch(display->event_loop, -1);
	}
}

void owl_display_terminate(owl_display *display) {
	if (!display) return;
	display->running = false;
}

const char *owl_display_get_socket(owl_display *display) {
	return display ? display->socket_name : NULL;
}
