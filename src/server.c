#include "dwc.h"
#include "config.h"
#include <signal.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <limits.h>
#include <time.h>
#include <math.h>
#include <linux/input-event-codes.h>
#include <wayland-server-core.h>

static dwc_toplevel *get_focused(dwc_server *server) {
}

dwc_server *g_server = NULL;

static void on_window_create(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
	dwc_toplevel *toplevel = toplevel_create(server, window);
	if (!toplevel) return;

	window->user_data = toplevel;
}

static void on_window_map(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
}

static void on_window_destroy(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
	dwc_toplevel *toplevel = window->user_data;
	if (toplevel) {
		toplevel_destroy(toplevel);
	}
}

bool server_init(dwc_server *server, const char *config_path) {
	memset(server, 0, sizeof(dwc_server));
	server->ipc_fd = -1;

	server->display = owl_display_create();
	if (!server->display) {
		fprintf(stderr, "dwc: failed to create owl display\n");
		return false;
	}

	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_CREATE, on_window_create, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_DESTROY, on_window_destroy, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_MAP, on_window_map, server);

	int output_count = 0;
	owl_output **outputs = owl_display_get_outputs(server->display, &output_count);
	server->active_output = server->output_count > 0 ? outputs[0] : NULL;

	g_server = server;

	return true;
}

void server_run(dwc_server *server, const char *startup_cmd) {
	if (!startup_cmd) {
		startup_cmd = server->config.startup_cmd;
	}

	fprintf(stderr, "dwc: running on %s\n", owl_display_get_socket(server->display));
	owl_display_run(server->display);
}

void server_cleanup(dwc_server *server) {
	owl_display_destroy(server->display);
}

dwc_toplevel *toplevel_create(dwc_server *server, owl_window *window) {
	dwc_toplevel *toplevel = calloc(1, sizeof(dwc_toplevel));
	if (!toplevel) {
		return NULL;
	}

	toplevel->server = server;
	toplevel->window = window;
	toplevel->is_fullscreen = false;
	toplevel->preset_index = 1;
	toplevel->output = server->active_output;

	toplevel->next = server->toplevels;
	if (server->toplevels) {
		server->toplevels->prev = toplevel;
	}
	server->toplevels = toplevel;
	server->toplevel_count++;

	return toplevel;
}

void toplevel_destroy(dwc_toplevel *toplevel) {
	if (!toplevel) {
		return;
	}

	dwc_server *server = toplevel->server;
	if (server->hovered == toplevel) server->hovered = NULL;

	server->toplevel_count--;
	free(toplevel);
}

void toplevel_focus(dwc_toplevel *toplevel) {
	if (!toplevel) {
		return;
	}

	dwc_server *server = toplevel->server;
	owl_window_focus(toplevel->window);
}
