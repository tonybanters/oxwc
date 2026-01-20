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

/**
 * signalfd needs SIGTERM/SIGINT/SIGCHLD blocked and the blocked mask survives
 * fork+exec. call between fork and exec or spawned apps never get those signals
 */
static void reset_child_signals(void) {
	sigset_t mask;
	sigemptyset(&mask);
	sigprocmask(SIG_SETMASK, &mask, NULL);
	signal(SIGPIPE, SIG_DFL);
}

void arrange_output(dwc_server *server, owl_output *output, bool adjust_scroll);
void arrange_all(dwc_server *server);

static dwc_toplevel *get_focused(dwc_server *server) {
}

dwc_server *g_server = NULL;

static bool is_visible(dwc_toplevel *toplevel) {
}

static bool is_tiled(dwc_toplevel *toplevel) {
	return is_visible(toplevel) && !toplevel->is_fullscreen && !toplevel->is_floating;
}

static bool is_tiled_on(dwc_toplevel *toplevel, owl_output *output) {
	return is_tiled(toplevel) && toplevel->output == output;
}

static bool is_focusable_on(dwc_toplevel *toplevel, owl_output *output) {
	return is_visible(toplevel) && toplevel->output == output && !toplevel->is_fullscreen;
}

/**
 * returns area minus panels/bars/docks/gaps/borders ('usable area')
 */
static rect get_usable_area(dwc_server *server, owl_output *output) {
	if (!output) {
		return (rect){0, 0, 0, 0};
	}

	rect area = {output->x, output->y, output->width, output->height};

	int layer_count = 0;

	return area;
}

static int count_tiled_on(dwc_server *server, owl_output *output) {
	int n = 0;
	for (dwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (is_tiled_on(t, output)) n++;
	}
	return n;
}

/**
 * dwm style master/stack layout for one output
 */
static void arrange_tile(
        dwc_server *server,
        owl_output *output,
        dwc_output_state *state,
        rect area,
        int n
    ) {
	int gap_inner, gap_outer;
	state->scroll_offset = 0;

	int left = area.x + gap_outer;
	int top = area.y + gap_outer;
	int width = area.w - 2 * gap_outer;
	int height = area.h - 2 * gap_outer;

	int master_x = left;
	int master_width = width;
	int stack_x = left;
	int stack_width = width;
	int i = 0;
	for (dwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (!is_tiled_on(t, output)) continue;

		owl_window_set_tiled(t->window, true);
		i++;
	}
}

void arrange_output(dwc_server *server, owl_output *output, bool adjust_scroll) {
	if (!output) return;

	rect area = get_usable_area(server, output);

	dwc_toplevel *t;

	for (t = server->toplevels; t; t = t->next) {
		if (t->output != output) continue;
		t->window->output = (t->is_floating && !t->is_fullscreen) ? NULL : output;
		if (!is_visible(t)) {
			owl_window_move(t->window, -9999, -9999);
		}
	}

	for (t = server->toplevels; t; t = t->next) {
		if (t->output == output && is_visible(t) && t->is_fullscreen) {
			owl_window_set_tiled(t->window, false);
			owl_window_move(t->window, output->x, output->y);
			owl_window_resize(t->window, output->width, output->height);
			owl_window_raise(t->window);
			return;
		}
	}

	for (t = server->toplevels; t; t = t->next) {
		if (t->output == output && is_visible(t) && t->is_floating) {
			owl_window_set_tiled(t->window, false);
			owl_window_move(t->window, t->float_x, t->float_y);
			if (t->window->width != t->float_w || t->window->height != t->float_h) {
				owl_window_resize(t->window, t->float_w, t->float_h);
			}
		}
	}

	int n = count_tiled_on(server, output);
	if (n == 0) return;
}

void arrange_all(dwc_server *server) {
	for (int i = 0; i < server->output_count; i++) {
		arrange_output(server, server->output_states[i].output, true);
	}
}

void arrange(dwc_server *server) {
	arrange_all(server);
}

static void set_child_env(dwc_server *server) {
	setenv("WAYLAND_DISPLAY", owl_display_get_socket(server->display), 1);
	setenv("XDG_SESSION_TYPE", "wayland", 1);
	setenv("XDG_CURRENT_DESKTOP", "dwc", 1);
	setenv("TERM", "xterm-256color", 1);
	setenv("COLORTERM", "truecolor", 1);
	if (server->ipc_path) setenv("DWC_SOCKET", server->ipc_path, 1);
}

static void spawn_cmd(dwc_server *server, const char *cmd) {
	if (!cmd) return;
	if (fork() == 0) {
		setsid();
		reset_child_signals();
		set_child_env(server);
		execl("/bin/sh", "/bin/sh", "-c", cmd, NULL);
		_exit(1);
	}
}

static void spawn_terminal(dwc_server *server) {
	const char *term = server->config.terminal ? server->config.terminal : "foot";
	spawn_cmd(server, term);
}

static void killclient(dwc_server *server) {
	dwc_toplevel *focused = get_focused(server);
	if (focused) {
		owl_window_close(focused->window);
	}
}

static void focus_next(dwc_server *server) {
	dwc_toplevel *focused = get_focused(server);
	dwc_toplevel *target = NULL;
	for (dwc_toplevel *t = focused->next; t; t = t->next) {
		if (is_focusable_on(t, focused->output)) { target = t; break; }
	}
	if (!target) {
		for (dwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (is_focusable_on(t, focused->output)) { target = t; break; }
		}
	}
	if (target && target != focused) {
		toplevel_focus(target);
		arrange(server);
	}
}

static void focus_prev(dwc_server *server) {
	dwc_toplevel *focused = get_focused(server);
	dwc_toplevel *target = NULL;
	for (dwc_toplevel *t = focused->prev; t; t = t->prev) {
		if (is_focusable_on(t, focused->output)) { target = t; break; }
	}
	if (!target) {
		for (dwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (is_focusable_on(t, focused->output)) target = t;
		}
	}
	if (target && target != focused) {
		toplevel_focus(target);
		arrange(server);
	}
}

static void on_window_create(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
	dwc_toplevel *toplevel = toplevel_create(server, window);
	if (!toplevel) return;

	window->user_data = toplevel;

	if (is_visible(toplevel)) {
		toplevel_focus(toplevel);
	}
	arrange(server);
}

static void on_window_map(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
}

static void on_window_destroy(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
	dwc_toplevel *toplevel = window->user_data;
	if (toplevel) {
		toplevel_destroy(toplevel);
		arrange(server);
	}
}

static bool handle_test_keys(
        dwc_server *server,
        uint32_t keysym,
        uint32_t keysym_base,
        uint32_t modifiers
    ) {
	if (!(modifiers & OWL_MOD_ALT)) return false;
	bool shift = modifiers & OWL_MOD_SHIFT;

	if (keysym_base >= XKB_KEY_1 && keysym_base <= XKB_KEY_9) {
		if (shift) return server_dispatch(server, ACTION_MOVE_TO_TAG, keysym_base - XKB_KEY_1, NULL);
		return server_dispatch(server, ACTION_VIEW_TAG, keysym_base - XKB_KEY_1, NULL);
	}

	switch (xkb_keysym_to_lower(keysym)) {
	case XKB_KEY_Return:
		return server_dispatch(server, ACTION_SPAWN_TERMINAL, 0, NULL);
	case XKB_KEY_q:
		if (shift) return server_dispatch(server, ACTION_QUIT, 0, NULL);
		return server_dispatch(server, ACTION_KILL, 0, NULL);
	case XKB_KEY_j:
		if (shift) return server_dispatch(server, ACTION_MOVE_NEXT, 0, NULL);
		return server_dispatch(server, ACTION_FOCUS_NEXT, 0, NULL);
	case XKB_KEY_k:
		if (shift) return server_dispatch(server, ACTION_MOVE_PREV, 0, NULL);
		return server_dispatch(server, ACTION_FOCUS_PREV, 0, NULL);
	case XKB_KEY_h:
		return server_dispatch(server, ACTION_ADJUST_MASTER_FACTOR, -5, NULL);
	case XKB_KEY_l:
		return server_dispatch(server, ACTION_ADJUST_MASTER_FACTOR, 5, NULL);
	case XKB_KEY_i:
		return server_dispatch(server, ACTION_INC_NUM_MASTER, 1, NULL);
	case XKB_KEY_d:
		return server_dispatch(server, ACTION_INC_NUM_MASTER, -1, NULL);
	case XKB_KEY_f:
		return server_dispatch(server, ACTION_TOGGLE_FULLSCREEN, 0, NULL);
	case XKB_KEY_space:
		return server_dispatch(server, ACTION_TOGGLE_FLOATING, 0, NULL);
	case XKB_KEY_comma:
		if (shift) return server_dispatch(server, ACTION_MOVE_TO_MONITOR, -1, NULL);
		return server_dispatch(server, ACTION_FOCUS_MONITOR, -1, NULL);
	case XKB_KEY_period:
		if (shift) return server_dispatch(server, ACTION_MOVE_TO_MONITOR, 1, NULL);
		return server_dispatch(server, ACTION_FOCUS_MONITOR, 1, NULL);
	case XKB_KEY_g:
		return server_dispatch(server, ACTION_TOGGLE_GAPS, 0, NULL);
	case XKB_KEY_n:
		return server_dispatch(server, ACTION_CYCLE_LAYOUT, 0, NULL);
	case XKB_KEY_r:
		return server_dispatch(server, ACTION_TOGGLE_WIDTH, 1, NULL);
	case XKB_KEY_m:
		return server_dispatch(server, ACTION_MAXIMIZE, 0, NULL);
	default:
		return false;
	}
}
static bool on_key_press(owl_display *display, owl_input *input, void *data) {
	dwc_server *server = data;
	return handle_test_keys(server, input->keysym, input->keysym_base, input->modifiers);
}

static bool on_button_press(owl_display *display, owl_input *input, void *data) {
	dwc_server *server = data;
	int x = input->pointer_x;
	int y = input->pointer_y;

	dwc_toplevel *toplevel = toplevel_at(server, x, y);

	uint32_t relevant_mods = OWL_MOD_SHIFT | OWL_MOD_CTRL | OWL_MOD_ALT | OWL_MOD_SUPER;
	uint32_t mods = input->modifiers & relevant_mods;
	if (!server->config.modkey || mods != server->config.modkey || toplevel->is_fullscreen) {
		return false;
	}
	return true;
}

static void on_render_window(owl_display *display, owl_window *window, void *data) {
	dwc_server *server = data;
	dwc_toplevel *toplevel = window->user_data;

	if (!toplevel || toplevel->is_fullscreen) return;

	int x = window->x;
	int y = window->y;
	int w = window->width;
	int h = window->height;
	int bw = server->config.border_width;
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

	owl_set_input_callback(server->display, OWL_INPUT_EVENT_KEY_PRESS, on_key_press, server);
	owl_set_input_callback(server->display, OWL_INPUT_EVENT_BUTTON_PRESS, on_button_press, server);

	owl_set_render_callback(server->display, on_render_window, server);

	int output_count = 0;
	owl_output **outputs = owl_display_get_outputs(server->display, &output_count);
	server->output_count = output_count < DWC_MAX_OUTPUTS ? output_count : DWC_MAX_OUTPUTS;
	for (int i = 0; i < server->output_count; i++) {
		memset(&server->output_states[i], 0, sizeof(dwc_output_state));
		server->output_states[i].output = outputs[i];
	}
	server->active_output = server->output_count > 0 ? outputs[0] : NULL;

	g_server = server;

	return true;
}

void server_run(dwc_server *server, const char *startup_cmd) {
	if (!startup_cmd) {
		startup_cmd = server->config.startup_cmd;
	}
	spawn_cmd(server, startup_cmd);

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
	for (int i = 0; i < server->output_count; i++) {
		if (server->output_states[i].gesture_start_focused == toplevel) {
			server->output_states[i].gesture_start_focused = NULL;
		}
	}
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

static bool toplevel_contains(dwc_toplevel *toplevel, int x, int y) {
	int wx = toplevel->window->x;
	int wy = toplevel->window->y;
	int ww = toplevel->window->width;
	int wh = toplevel->window->height;
	return x >= wx && x < wx + ww && y >= wy && y < wy + wh;
}

/**
 * checks fullscreen first, then floating, then tiled
 */
dwc_toplevel *toplevel_at(dwc_server *server, int x, int y) {
	dwc_toplevel *toplevel;
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (is_visible(toplevel) && toplevel->is_fullscreen && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (is_visible(toplevel) && toplevel->is_floating && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (is_tiled(toplevel) && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	return NULL;
}


bool server_dispatch(
        dwc_server *server,
        dwc_action action,
        int32_t int_arg,
        const char *str_arg
    ) {
	switch (action) {
	case ACTION_SPAWN:
		spawn_cmd(server, str_arg);
		break;
	case ACTION_SPAWN_TERMINAL:
		spawn_terminal(server);
		break;
	case ACTION_KILL:
		killclient(server);
		break;
	case ACTION_QUIT:
		owl_display_terminate(server->display);
		break;
	case ACTION_FOCUS_NEXT:
		focus_next(server);
		break;
	case ACTION_FOCUS_PREV:
		focus_prev(server);
		break;
	case ACTION_LUA:
	case ACTION_NONE:
	case ACTION_COUNT:
		return false;
	}
	return true;
}
