#include "oxwc.h"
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

#define OXWC_CHORD_TIMEOUT_MS 2000
#define OXWC_MIN_FLOAT_SIZE 50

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

void arrange_output(oxwc_server *server, owl_output *output, bool adjust_scroll);
void arrange_all(oxwc_server *server);
static void move_toplevel_to_output(oxwc_server *server, oxwc_toplevel *t, owl_output *out);
static void set_floating(oxwc_server *server, oxwc_toplevel *t, bool floating);
static void update_workspace_states(oxwc_server *server);
static void update_workspace_clients(oxwc_server *server);
static void broadcast_layout(oxwc_server *server);

static uint64_t get_time_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static oxwc_output_state *get_output_state(oxwc_server *server, owl_output *output) {
	for (int i = 0; i < server->output_count; i++) {
		if (server->output_states[i].output == output) {
			return &server->output_states[i];
		}
	}
	return NULL;
}

static oxwc_output_state *get_active_state(oxwc_server *server) {
	return get_output_state(server, server->active_output);
}

static oxwc_toplevel *get_focused(oxwc_server *server) {
	oxwc_output_state *state = get_active_state(server);
	return state ? state->focused : NULL;
}

static int tag_count(oxwc_server *server) {
	int n = server->config.tag_count;
	if (n < 1) n = 1;
	if (n > OXWC_MAX_TAGS) n = OXWC_MAX_TAGS;
	return n;
}

static unsigned int all_tags_mask(oxwc_server *server) {
	return (1u << tag_count(server)) - 1;
}

/**
 * every output has its own tagset (like dwm). the lowest selected tag owns
 * the layout settings
 */
static int tag_index_on(oxwc_server *server, oxwc_output_state *state) {
	if (!state) return 0;
	for (int i = 0; i < tag_count(server); i++) {
		if (state->tagset & (1u << i)) return i;
	}
	return 0;
}

static oxwc_tag_state *tag_state_on(oxwc_server *server, oxwc_output_state *state) {
	static oxwc_tag_state none;
	if (!state) return &none;
	return &state->tag_states[tag_index_on(server, state)];
}

static int current_tag_index(oxwc_server *server) {
	return tag_index_on(server, get_active_state(server));
}

static oxwc_tag_state *current_tag_state(oxwc_server *server) {
	return tag_state_on(server, get_active_state(server));
}

oxwc_layout server_current_layout(oxwc_server *server) {
	return current_tag_state(server)->layout;
}

static void init_output_tags(oxwc_server *server, oxwc_output_state *state) {
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		oxwc_tag_state *ts = &state->tag_states[i];
		ts->layout = server->config.tag_layout_set[i]
			? server->config.tag_layouts[i] : server->config.default_layout;
		ts->mfact = server->config.master_factor;
		ts->nmaster = server->config.num_master;
	}
	if (!state->tagset) {
		state->tagset = 1;
		state->prev_tagset = 1;
	}
}

static void gaps_for(
        oxwc_server *server,
        int tiled_count,
        int *inner,
        int *outer
    ) {
	*inner = server->config.gap_inner;
	*outer = server->config.gap_outer;
	if (!server->gaps_enabled || (server->config.smart_gaps && tiled_count <= 1)) {
		*inner = 0;
		*outer = 0;
	}
	if (*inner < 0) *inner = 0;
	if (*outer < 0) *outer = 0;
}

#define SPRING_STIFFNESS 800.0
#define SPRING_DAMPING_RATIO 1.0
#define SPRING_EPSILON 0.5

static double spring_calc(oxwc_scroll_anim *anim, double t) {
	double stiffness = SPRING_STIFFNESS;
	double beta = SPRING_DAMPING_RATIO * sqrt(stiffness);
	double x0 = anim->from - anim->to;
	double v0 = anim->velocity;
	return anim->to + exp(-beta * t) * (x0 + (beta * x0 + v0) * t);
}

static int anim_tick(void *data);

static void anim_start(
        oxwc_output_state *state,
        oxwc_server *server,
        double from,
        double to,
        double velocity
    ) {
	state->scroll_anim = (oxwc_scroll_anim){
		.active = true,
		.from = from,
		.to = to,
		.velocity = velocity,
		.start_time_ms = get_time_ms(),
	};
	if (!server->anim_timer) {
		struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
		server->anim_timer = wl_event_loop_add_timer(loop, anim_tick, server);
	}
	wl_event_source_timer_update(server->anim_timer, 16);
}

static void anim_stop(oxwc_output_state *state) {
	state->scroll_anim.active = false;
}

static int anim_tick(void *data) {
	oxwc_server *server = data;
	bool any_active = false;

	for (int i = 0; i < server->output_count; i++) {
		oxwc_output_state *state = &server->output_states[i];
		if (!state->scroll_anim.active) continue;

		any_active = true;
		double t = (get_time_ms() - state->scroll_anim.start_time_ms) / 1000.0;
		double pos = spring_calc(&state->scroll_anim, t);
		double diff = fabs(pos - state->scroll_anim.to);

		if (diff < SPRING_EPSILON) {
			state->scroll_offset = (int)state->scroll_anim.to;
			anim_stop(state);
		} else {
			state->scroll_offset = (int)pos;
		}

		arrange_output(server, state->output, false);
	}

	if (any_active) {
		wl_event_source_timer_update(server->anim_timer, 16);
	} else if (server->anim_timer) {
		wl_event_source_timer_update(server->anim_timer, 0);
	}

	owl_display_request_frame(server->display);
	return 0;
}

oxwc_server *g_server = NULL;

static bool is_visible(oxwc_toplevel *toplevel) {
	oxwc_output_state *state = get_output_state(toplevel->server, toplevel->output);
	return state && (toplevel->tags & state->tagset);
}

static bool is_tiled(oxwc_toplevel *toplevel) {
	return is_visible(toplevel) && !toplevel->is_fullscreen && !toplevel->is_floating;
}

static bool is_tiled_on(oxwc_toplevel *toplevel, owl_output *output) {
	return is_tiled(toplevel) && toplevel->output == output;
}

static bool is_focusable_on(oxwc_toplevel *toplevel, owl_output *output) {
	return is_visible(toplevel) && toplevel->output == output && !toplevel->is_fullscreen;
}

/**
 * true if a layer surface is anchored along a whole edge (like a bar)
 */
static bool anchored_to(uint32_t anchor, uint32_t edge) {
	return (anchor & edge) == edge;
}

/**
 * pixel width of a window in the scrolling strip
 * proportion: (area_w - gap) * proportion - gap, fixed: just the fixed value
 */
static int get_win_width(int area_w, int g, oxwc_width width) {
	if (width.type == OXWC_WIDTH_FIXED) {
		return (int) width.value;
	}
	return (int)((area_w - g) * width.value - g);
}

/**
 * returns area minus panels/bars/docks/gaps/borders ('usable area')
 */
static rect get_usable_area(oxwc_server *server, owl_output *output) {
	if (!output) {
		return (rect){0, 0, 0, 0};
	}

	rect area = {output->x, output->y, output->width, output->height};

	int layer_count = 0;
	owl_layer_surface **layers = owl_display_get_layer_surfaces(server->display, &layer_count);

	for (int i = 0; i < layer_count; i++) {
		owl_layer_surface *layer_surface = layers[i];
		if (!layer_surface->mapped) continue;
		if (layer_surface->output != output) continue;

		int exclusive_zone = layer_surface->exclusive_zone;
		if (exclusive_zone <= 0) continue;

		uint32_t anchor = layer_surface->anchor;
		int margin_top = layer_surface->margin_top;
		int margin_right = layer_surface->margin_right;
		int margin_bottom = layer_surface->margin_bottom;
		int margin_left = layer_surface->margin_left;

		if (anchored_to(anchor, OWL_ANCHOR_TOP_EDGE)) {
			area.y += exclusive_zone + margin_top + margin_bottom;
			area.h -= exclusive_zone + margin_top + margin_bottom;
		} else if (anchored_to(anchor, OWL_ANCHOR_BOTTOM_EDGE)) {
			area.h -= exclusive_zone + margin_top + margin_bottom;
		} else if (anchored_to(anchor, OWL_ANCHOR_LEFT_EDGE)) {
			area.x += exclusive_zone + margin_left + margin_right;
			area.w -= exclusive_zone + margin_left + margin_right;
		} else if (anchored_to(anchor, OWL_ANCHOR_RIGHT_EDGE)) {
			area.w -= exclusive_zone + margin_left + margin_right;
		}
	}

	return area;
}

static int count_tiled_on(oxwc_server *server, owl_output *output) {
	int n = 0;
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (is_tiled_on(t, output)) n++;
	}
	return n;
}

static void arrange_scroll(
        oxwc_server *server,
        owl_output *output,
        oxwc_output_state *state,
        rect area,
        int n,
        bool adjust_scroll
    ) {
	int gap_inner, gap_outer;
	gaps_for(server, n, &gap_inner, &gap_outer);
	oxwc_toplevel *t;

	int win_height = area.h - 2 * gap_outer;

	if (n == 1) {
		state->scroll_offset = 0;
	}

	int focused_left = 0;
	int focused_right = 0;
	int pos = gap_outer;
	bool found_focused = false;

	for (t = server->toplevels; t; t = t->next) {
		if (!is_tiled_on(t, output)) continue;

		int win_width = get_win_width(area.w, gap_inner, t->width);
		if (t == state->focused) {
			focused_left = pos;
			focused_right = pos + win_width;
			found_focused = true;
		}
		pos += win_width + gap_inner;
	}

	if (!found_focused) {
		pos = gap_outer;
		for (t = server->toplevels; t; t = t->next) {
			if (!is_tiled_on(t, output)) continue;
			int win_width = get_win_width(area.w, gap_inner, t->width);
			focused_left = pos;
			focused_right = pos + win_width;
			break;
		}
	}

	if (adjust_scroll && !state->gesture_active) {
		int view_left = state->scroll_offset;
		int view_right = state->scroll_offset + area.w;

		if (focused_left < view_left + gap_outer) {
			state->scroll_offset = focused_left - gap_outer;
		} else if (focused_right > view_right - gap_outer) {
			state->scroll_offset = focused_right - area.w + gap_outer;
		}

		if (state->scroll_offset < 0) {
			state->scroll_offset = 0;
		}
	}

	pos = area.x + gap_outer - state->scroll_offset;
	for (t = server->toplevels; t; t = t->next) {
		if (!is_tiled_on(t, output)) continue;

		int win_width = get_win_width(area.w, gap_inner, t->width);
		owl_window_set_tiled(t->window, true);
		owl_window_move(t->window, pos, area.y + gap_outer);
		owl_window_resize(t->window, win_width, win_height);
		pos += win_width + gap_inner;
	}
}

/**
 * dwm style master/stack layout for one output
 */
static void arrange_tile(
        oxwc_server *server,
        owl_output *output,
        oxwc_output_state *state,
        rect area,
        int n
    ) {
	int gap_inner, gap_outer;
	gaps_for(server, n, &gap_inner, &gap_outer);
	oxwc_tag_state *ts = tag_state_on(server, state);
	state->scroll_offset = 0;

	int master_count = ts->nmaster;
	if (master_count < 0) master_count = 0;
	if (master_count > n) master_count = n;
	float mfact = ts->mfact;
	if (mfact < 0.05f) mfact = 0.05f;
	if (mfact > 0.95f) mfact = 0.95f;

	int left = area.x + gap_outer;
	int top = area.y + gap_outer;
	int width = area.w - 2 * gap_outer;
	int height = area.h - 2 * gap_outer;
	if (width <= 0 || height <= 0) return;

	int master_x = left;
	int master_width = width;
	int stack_x = left;
	int stack_width = width;
	if (master_count > 0 && n > master_count) {
		int split = (int)(width * mfact);
		master_width = split - gap_inner / 2;
		stack_x = left + split + (gap_inner - gap_inner / 2);
		stack_width = left + width - stack_x;
	} else if (master_count == 0) {
		master_width = 0;
	}

	int stack_count = n - master_count;
	int i = 0;
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (!is_tiled_on(t, output)) continue;

		bool in_master = i < master_count;
		int count = in_master ? master_count : stack_count;
		int row = in_master ? i : i - master_count;
		int win_x = in_master ? master_x : stack_x;
		int win_width = in_master ? master_width : stack_width;
		int win_height = (height - (count - 1) * gap_inner) / count;
		int win_y = top + row * (win_height + gap_inner);
		if (row == count - 1) win_height = top + height - win_y;
		if (win_width < 1) win_width = 1;
		if (win_height < 1) win_height = 1;

		owl_window_set_tiled(t->window, true);
		owl_window_move(t->window, win_x, win_y);
		owl_window_resize(t->window, win_width, win_height);
		i++;
	}
}

void arrange_output(oxwc_server *server, owl_output *output, bool adjust_scroll) {
	if (!output) return;
	oxwc_output_state *state = get_output_state(server, output);
	if (!state) return;

	rect area = get_usable_area(server, output);
	if (area.w <= 0 || area.h <= 0) return;

	oxwc_toplevel *t;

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
			if (t != state->focused) {
				owl_window_raise(t->window);
			}
		}
	}
	if (state->focused && state->focused->is_floating) {
		owl_window_raise(state->focused->window);
	}

	int n = count_tiled_on(server, output);
	if (n == 0) return;

	if (tag_state_on(server, state)->layout == OXWC_LAYOUT_TILING) {
		arrange_tile(server, output, state, area, n);
	} else {
		arrange_scroll(server, output, state, area, n, adjust_scroll);
	}
}

void arrange_all(oxwc_server *server) {
	for (int i = 0; i < server->output_count; i++) {
		arrange_output(server, server->output_states[i].output, true);
	}
}

/**
 * one line per output for the bars: selected tags, occupied tags, layout
 * symbol and focused title. only sent when something changed unless forced
 */
void server_broadcast_outputs(oxwc_server *server, bool force) {
	static char sent[OXWC_MAX_OUTPUTS][512];

	for (int i = 0; i < server->output_count; i++) {
		oxwc_output_state *state = &server->output_states[i];
		if (!state->output || !state->output->name) continue;

		unsigned int occupied = 0;
		for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (t->output == state->output) occupied |= t->tags;
		}

		oxwc_layout layout = tag_state_on(server, state)->layout;
		const char *symbol = server->config.layout_symbols[layout]
			? server->config.layout_symbols[layout] : "";
		const char *title = "";
		if (state->focused && is_visible(state->focused) && state->focused->window->title) {
			title = state->focused->window->title;
		}

		char line[512];
		snprintf(line, sizeof(line), "output\t%s\t%u\t%u\t%d\t%s\t%.300s",
		         state->output->name, state->tagset, occupied,
		         state->output == server->active_output, symbol, title);
		if (!force && strcmp(line, sent[i]) == 0) continue;
		snprintf(sent[i], sizeof(sent[i]), "%s", line);
		ipc_broadcast(server, "%s", line);
	}
}

void arrange(oxwc_server *server) {
	arrange_all(server);
	server_broadcast_outputs(server, false);
}

static void set_child_env(oxwc_server *server) {
	setenv("WAYLAND_DISPLAY", owl_display_get_socket(server->display), 1);
	setenv("XDG_SESSION_TYPE", "wayland", 1);
	setenv("XDG_CURRENT_DESKTOP", "oxwc", 1);
	setenv("TERM", "xterm-256color", 1);
	setenv("COLORTERM", "truecolor", 1);
	if (server->ipc_path) setenv("OXWC_SOCKET", server->ipc_path, 1);
	const char *x11 = owl_display_get_x11_display(server->display);
	if (x11) setenv("DISPLAY", x11, 1);
}

static void spawn_cmd(oxwc_server *server, const char *cmd) {
	if (!cmd) return;
	if (fork() == 0) {
		setsid();
		reset_child_signals();
		set_child_env(server);
		execl("/bin/sh", "/bin/sh", "-c", cmd, NULL);
		_exit(1);
	}
}

static void spawn_terminal(oxwc_server *server) {
	const char *term = server->config.terminal ? server->config.terminal : "foot";
	spawn_cmd(server, term);
}

void server_notify(oxwc_server *server, const char *title, const char *body) {
	fprintf(stderr, "oxwc: %s: %s\n", title, body ? body : "");
	if (!server || !server->display) return;
	if (fork() == 0) {
		setsid();
		reset_child_signals();
		set_child_env(server);
		execlp("notify-send", "notify-send", "-u", "critical", "-a", "oxwc",
		       title, body ? body : "", (char *)NULL);
		_exit(1);
	}
}

static void killclient(oxwc_server *server) {
	oxwc_toplevel *focused = get_focused(server);
	if (focused) {
		owl_window_close(focused->window);
	}
}

static void update_workspace_states(oxwc_server *server) {
	oxwc_output_state *active = get_active_state(server);
	unsigned int tagset = active ? active->tagset : 0;
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		if (server->workspaces[i]) {
			uint32_t state = (tagset & (1u << i)) ? OWL_WORKSPACE_STATE_ACTIVE : 0;
			owl_workspace_set_state(server->workspaces[i], state);
		}
	}
	owl_workspace_commit(server->display);
}

static void update_workspace_clients(oxwc_server *server) {
	uint32_t clients[OXWC_MAX_TAGS] = {0};

	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (t->output != server->active_output) continue;
		for (int i = 0; i < OXWC_MAX_TAGS; i++) {
			if (t->tags & (1u << i)) {
				clients[i]++;
			}
		}
	}

	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		if (server->workspaces[i]) {
			owl_workspace_set_clients(server->workspaces[i], clients[i]);
		}
	}
	owl_workspace_commit(server->display);
}

/**
 * the bar only knows one set of tags, so it shows the ones of the output
 * that has focus
 */
static void set_active_output(oxwc_server *server, owl_output *output) {
	if (server->active_output == output) return;
	server->active_output = output;
	update_workspace_states(server);
	update_workspace_clients(server);
	broadcast_layout(server);
	server_broadcast_outputs(server, false);
}

static void focus_first_visible(oxwc_server *server) {
	oxwc_output_state *state = get_active_state(server);
	if (state && state->focused && is_focusable_on(state->focused, server->active_output)) {
		owl_window_focus(state->focused->window);
		return;
	}
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (is_focusable_on(t, server->active_output)) {
			toplevel_focus(t);
			return;
		}
	}
	if (state) state->focused = NULL;
}

static void set_output_tagset(oxwc_server *server, oxwc_output_state *state, unsigned int tagset) {
	if (!state) return;
	tagset &= all_tags_mask(server);
	if (!tagset || tagset == state->tagset) return;
	state->prev_tagset = state->tagset;
	state->tagset = tagset;
	update_workspace_states(server);
	arrange(server);
	focus_first_visible(server);
	broadcast_layout(server);
}

static void set_tagset(oxwc_server *server, unsigned int tagset) {
	set_output_tagset(server, get_active_state(server), tagset);
}

static void view_tag(oxwc_server *server, int tag_idx) {
	if (tag_idx < 0 || tag_idx >= tag_count(server)) return;
	oxwc_output_state *state = get_active_state(server);
	if (!state) return;
	unsigned int tag = 1u << tag_idx;
	if (tag == state->tagset) {
		if (server->config.tag_back_and_forth && state->prev_tagset) {
			set_tagset(server, state->prev_tagset);
		}
		return;
	}
	set_tagset(server, tag);
}

static bool tag_has_clients(oxwc_server *server, int idx) {
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (t->output == server->active_output && (t->tags & (1u << idx))) return true;
	}
	return false;
}

static void view_relative_tag(oxwc_server *server, int dir, bool nonempty) {
	int n = tag_count(server);
	int cur = current_tag_index(server);
	for (int step = 1; step <= n; step++) {
		int idx = (cur + dir * step % n + n) % n;
		if (idx == cur) break;
		if (nonempty && !tag_has_clients(server, idx)) continue;
		set_tagset(server, 1u << idx);
		return;
	}
}

static void move_to_tag(oxwc_server *server, int tag_idx) {
	if (tag_idx < 0 || tag_idx >= tag_count(server)) return;
	oxwc_toplevel *focused = get_focused(server);
	if (!focused) return;
	focused->tags = 1u << tag_idx;
	arrange(server);
	update_workspace_clients(server);
	if (!is_visible(focused)) {
		oxwc_output_state *state = get_output_state(server, focused->output);
		if (state) state->focused = NULL;
		focus_first_visible(server);
	}
}

static void toggle_view_tag(oxwc_server *server, int tag_idx) {
	if (tag_idx < 0 || tag_idx >= tag_count(server)) return;
	oxwc_output_state *state = get_active_state(server);
	if (!state) return;
	unsigned int newtagset = state->tagset ^ (1u << tag_idx);
	if (newtagset) {
		set_tagset(server, newtagset);
	}
}

static void toggle_tag(oxwc_server *server, int tag_idx) {
	if (tag_idx < 0 || tag_idx >= tag_count(server)) return;
	oxwc_toplevel *focused = get_focused(server);
	if (!focused) return;
	unsigned int newtags = focused->tags ^ (1u << tag_idx);
	if (newtags) {
		focused->tags = newtags;
		arrange(server);
		update_workspace_clients(server);
	}
}

static void focus_next(oxwc_server *server) {
	oxwc_toplevel *focused = get_focused(server);
	if (!focused) {
		focus_first_visible(server);
		return;
	}
	oxwc_toplevel *target = NULL;
	for (oxwc_toplevel *t = focused->next; t; t = t->next) {
		if (is_focusable_on(t, focused->output)) { target = t; break; }
	}
	if (!target) {
		for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (is_focusable_on(t, focused->output)) { target = t; break; }
		}
	}
	if (target && target != focused) {
		toplevel_focus(target);
		arrange(server);
	}
}

static void focus_prev(oxwc_server *server) {
	oxwc_toplevel *focused = get_focused(server);
	if (!focused) {
		focus_first_visible(server);
		return;
	}
	oxwc_toplevel *target = NULL;
	for (oxwc_toplevel *t = focused->prev; t; t = t->prev) {
		if (is_focusable_on(t, focused->output)) { target = t; break; }
	}
	if (!target) {
		for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (is_focusable_on(t, focused->output)) target = t;
		}
	}
	if (target && target != focused) {
		toplevel_focus(target);
		arrange(server);
	}
}

static void list_unlink(oxwc_server *server, oxwc_toplevel *t) {
	if (t->prev) t->prev->next = t->next;
	else server->toplevels = t->next;
	if (t->next) t->next->prev = t->prev;
	t->next = NULL;
	t->prev = NULL;
}

static void list_insert_after(oxwc_toplevel *t, oxwc_toplevel *target) {
	t->prev = target;
	t->next = target->next;
	if (target->next) target->next->prev = t;
	target->next = t;
}

static void list_insert_before(oxwc_server *server, oxwc_toplevel *t, oxwc_toplevel *target) {
	t->next = target;
	t->prev = target->prev;
	if (target->prev) target->prev->next = t;
	else server->toplevels = t;
	target->prev = t;
}

/**
 * moves the focused tiled window one slot along the stack, wraps at both ends
 */
static void move_in_stack(oxwc_server *server, int dir) {
	oxwc_toplevel *t = get_focused(server);
	if (!t || !is_tiled(t)) return;

	oxwc_toplevel *target = NULL;
	if (dir > 0) {
		for (oxwc_toplevel *o = t->next; o; o = o->next) {
			if (is_tiled_on(o, t->output)) { target = o; break; }
		}
		if (target) {
			list_unlink(server, t);
			list_insert_after(t, target);
		} else {
			for (oxwc_toplevel *o = server->toplevels; o; o = o->next) {
				if (o != t && is_tiled_on(o, t->output)) { target = o; break; }
			}
			if (!target) return;
			list_unlink(server, t);
			list_insert_before(server, t, target);
		}
	} else {
		for (oxwc_toplevel *o = t->prev; o; o = o->prev) {
			if (is_tiled_on(o, t->output)) { target = o; break; }
		}
		if (target) {
			list_unlink(server, t);
			list_insert_before(server, t, target);
		} else {
			for (oxwc_toplevel *o = server->toplevels; o; o = o->next) {
				if (o != t && is_tiled_on(o, t->output)) target = o;
			}
			if (!target) return;
			list_unlink(server, t);
			list_insert_after(t, target);
		}
	}
	arrange(server);
}

static owl_output *output_relative(oxwc_server *server, owl_output *from, int dir) {
	if (server->output_count < 2) return NULL;
	int idx = 0;
	for (int i = 0; i < server->output_count; i++) {
		if (server->output_states[i].output == from) { idx = i; break; }
	}
	int next = (idx + dir + server->output_count) % server->output_count;
	return server->output_states[next].output;
}

static void move_toplevel_to_output(oxwc_server *server, oxwc_toplevel *t, owl_output *out) {
	if (!t || !out || t->output == out) return;

	oxwc_output_state *old_state = get_output_state(server, t->output);
	oxwc_output_state *new_state = get_output_state(server, out);
	owl_output *old = t->output;

	if (old_state && old_state->focused == t) {
		old_state->focused = NULL;
		for (oxwc_toplevel *o = server->toplevels; o; o = o->next) {
			if (o != t && is_focusable_on(o, old)) { old_state->focused = o; break; }
		}
	}

	if (t->is_floating && old) {
		t->float_x += out->x - old->x;
		t->float_y += out->y - old->y;
		if (t->float_x + t->float_w > out->x + out->width) t->float_x = out->x + out->width - t->float_w;
		if (t->float_y + t->float_h > out->y + out->height) t->float_y = out->y + out->height - t->float_h;
		if (t->float_x < out->x) t->float_x = out->x;
		if (t->float_y < out->y) t->float_y = out->y;
	}

	t->output = out;
	if (new_state) {
		t->tags = new_state->tagset;
		new_state->focused = t;
	}
	set_active_output(server, out);
	update_workspace_clients(server);
	owl_window_focus(t->window);
}

static void focus_monitor(oxwc_server *server, int dir) {
	owl_output *out = output_relative(server, server->active_output, dir);
	if (!out) return;

	set_active_output(server, out);
	focus_first_visible(server);
	arrange(server);
}

static void move_to_monitor(oxwc_server *server, int dir) {
	oxwc_toplevel *t = get_focused(server);
	if (!t) return;
	owl_output *out = output_relative(server, t->output, dir);
	if (!out) return;
	move_toplevel_to_output(server, t, out);
	arrange(server);
}

static void toggle_fullscreen(oxwc_server *server) {
	oxwc_toplevel *t = get_focused(server);
	if (!t) return;
	owl_window_set_fullscreen(t->window, !t->window->fullscreen);
}

static void toggle_width(oxwc_server *server, int dir) {
	oxwc_toplevel *t = get_focused(server);
	if (!t || t->is_floating) return;

	t->preset_index += dir;
	if (t->preset_index >= OXWC_PRESET_COUNT) t->preset_index = 0;
	if (t->preset_index < 0) t->preset_index = OXWC_PRESET_COUNT - 1;

	t->width.type = OXWC_WIDTH_PROPORTION;
	t->width.value = oxwc_width_presets[t->preset_index];
	arrange(server);
}

static void maximize(oxwc_server *server) {
	oxwc_toplevel *t = get_focused(server);
	if (!t || t->is_floating) return;

	if (t->width.type == OXWC_WIDTH_PROPORTION && t->width.value >= 0.99f) {
		t->preset_index = 1;
		t->width.value = oxwc_width_presets[1];
	} else {
		t->preset_index = -1;
		t->width.type = OXWC_WIDTH_PROPORTION;
		t->width.value = 1.0f;
	}
	arrange(server);
}

static void broadcast_layout(oxwc_server *server) {
	oxwc_layout l = server_current_layout(server);
	const char *sym = server->config.layout_symbols[l] ? server->config.layout_symbols[l] : "";
	ipc_broadcast(server, "layout %s %s", config_layout_name(l), sym);
}

static void set_layout(oxwc_server *server, oxwc_layout layout) {
	if (layout < 0 || layout >= OXWC_LAYOUT_COUNT) return;
	oxwc_output_state *active = get_active_state(server);
	if (!active) return;
	for (int i = 0; i < tag_count(server); i++) {
		if (active->tagset & (1u << i)) active->tag_states[i].layout = layout;
	}
	for (int i = 0; i < server->output_count; i++) {
		server->output_states[i].scroll_offset = 0;
		anim_stop(&server->output_states[i]);
	}
	arrange(server);
	broadcast_layout(server);
}

static void cycle_layout(oxwc_server *server) {
	set_layout(server, (server_current_layout(server) + 1) % OXWC_LAYOUT_COUNT);
}

/**
 * grows/shrinks the master area. in scrolling it resizes the focused column
 * instead (like oxwm)
 */
static void adjust_master_factor(oxwc_server *server, int percent) {
	oxwc_tag_state *ts = current_tag_state(server);
	if (ts->layout == OXWC_LAYOUT_SCROLLING) {
		oxwc_toplevel *t = get_focused(server);
		if (!t || t->is_floating) return;
		float v = t->width.type == OXWC_WIDTH_PROPORTION ? t->width.value : 0.5f;
		v += percent / 100.0f;
		if (v < 0.1f) v = 0.1f;
		if (v > 1.0f) v = 1.0f;
		t->width.type = OXWC_WIDTH_PROPORTION;
		t->width.value = v;
		t->preset_index = -1;
		arrange(server);
		return;
	}
	ts->mfact += percent / 100.0f;
	if (ts->mfact < 0.05f) ts->mfact = 0.05f;
	if (ts->mfact > 0.95f) ts->mfact = 0.95f;
	arrange(server);
}

static void inc_num_master(oxwc_server *server, int delta) {
	oxwc_tag_state *ts = current_tag_state(server);
	ts->nmaster += delta;
	if (ts->nmaster < 0) ts->nmaster = 0;
	if (ts->nmaster > 16) ts->nmaster = 16;
	arrange(server);
}

static void toggle_gaps(oxwc_server *server) {
	server->gaps_enabled = !server->gaps_enabled;
	arrange(server);
}

static void place_floating(oxwc_server *server, oxwc_toplevel *t, rect area) {
	int w = t->float_w;
	int h = t->float_h;
	int x = area.x + (area.w - w) / 2;
	int y = area.y + (area.h - h) / 2;
	switch (server->config.floating_position) {
	case OXWC_FLOAT_TOP_LEFT: x = area.x; y = area.y; break;
	case OXWC_FLOAT_TOP_RIGHT: x = area.x + area.w - w; y = area.y; break;
	case OXWC_FLOAT_BOTTOM_LEFT: x = area.x; y = area.y + area.h - h; break;
	case OXWC_FLOAT_BOTTOM_RIGHT: x = area.x + area.w - w; y = area.y + area.h - h; break;
	case OXWC_FLOAT_TOP_CENTER: y = area.y; break;
	case OXWC_FLOAT_BOTTOM_CENTER: y = area.y + area.h - h; break;
	case OXWC_FLOAT_CENTER_LEFT: x = area.x; break;
	case OXWC_FLOAT_CENTER_RIGHT: x = area.x + area.w - w; break;
	case OXWC_FLOAT_CENTER: break;
	}
	t->float_x = x;
	t->float_y = y;
}

/**
 * a window that starts floating keeps its size (clamped to the usable area)
 * and is placed per floating_position
 */
static void set_floating(oxwc_server *server, oxwc_toplevel *t, bool floating) {
	if (!t || t->is_floating == floating) return;
	t->is_floating = floating;
	if (!floating) return;

	rect area = get_usable_area(server, t->output);
	int w = t->window->width > 0 ? t->window->width : area.w / 2;
	int h = t->window->height > 0 ? t->window->height : area.h / 2;
	if (area.w > 0 && w > area.w) w = area.w;
	if (area.h > 0 && h > area.h) h = area.h;
	t->float_w = w;
	t->float_h = h;
	place_floating(server, t, area);
}

static void float_in_place(oxwc_server *server, oxwc_toplevel *t) {
	if (t->is_floating) return;
	set_floating(server, t, true);
	t->float_x = t->window->x;
	t->float_y = t->window->y;
	t->float_w = t->window->width;
	t->float_h = t->window->height;
	arrange(server);
}

static void togglefloating(oxwc_server *server) {
	oxwc_toplevel *t = get_focused(server);
	if (!t || t->is_fullscreen) return;
	set_floating(server, t, !t->is_floating);
	arrange(server);
}

static oxwc_window_rule *find_window_rule(oxwc_server *server, owl_window *window) {
	for (int i = 0; i < server->config.window_rule_count; i++) {
		oxwc_window_rule *rule = &server->config.window_rules[i];
		if (rule->app_id && (!window->app_id || strcmp(window->app_id, rule->app_id) != 0))
			continue;
		if (rule->title && (!window->title || strcmp(window->title, rule->title) != 0))
			continue;
		if (!rule->app_id && !rule->title)
			continue;
		return rule;
	}
	return NULL;
}

static void on_window_create(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = toplevel_create(server, window);
	if (!toplevel) return;

	window->user_data = toplevel;

	oxwc_window_rule *rule = find_window_rule(server, window);
	if (rule) {
		if (rule->tag >= 1 && rule->tag <= tag_count(server)) toplevel->tags = 1u << (rule->tag - 1);
		if (rule->floating) set_floating(server, toplevel, true);
		if (rule->block_screen_capture) {
			owl_window_set_block_out_from(window, OWL_BLOCK_OUT_SCREEN_CAPTURE);
		}
		if (rule->width > 0.0f) {
			if (rule->width <= 1.0f) {
				toplevel->width.type = OXWC_WIDTH_PROPORTION;
				toplevel->width.value = rule->width;
			} else {
				toplevel->width.type = OXWC_WIDTH_FIXED;
				toplevel->width.value = rule->width;
			}
			toplevel->preset_index = -1;
		}
		if (rule->focus && !is_visible(toplevel)) {
			set_output_tagset(server, get_output_state(server, toplevel->output), toplevel->tags);
		}
	}

	if (is_visible(toplevel)) {
		toplevel_focus(toplevel);
	}
	arrange(server);
	update_workspace_clients(server);

	if (rule && rule->fullscreen) {
		owl_window_set_fullscreen(window, true);
	}
}

static void on_window_fullscreen(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;
	if (!toplevel) return;

	toplevel->is_fullscreen = window->fullscreen;
	if (toplevel->is_fullscreen && is_visible(toplevel)) {
		toplevel_focus(toplevel);
	}
	arrange(server);
}

static void on_window_destroy(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;
	if (toplevel) {
		toplevel_destroy(toplevel);
		arrange(server);
		update_workspace_clients(server);
	}
}

static void on_window_request_move(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;
	if (!toplevel || toplevel->is_fullscreen) return;

	float_in_place(server, toplevel);
	begin_interactive(toplevel, OXWC_CURSOR_MOVE, 0);
}

static void on_window_request_resize(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;
	if (!toplevel || toplevel->is_fullscreen) return;

	float_in_place(server, toplevel);
	begin_interactive(toplevel, OXWC_CURSOR_RESIZE, window->resize_edges);
}

static void on_window_title_change(owl_display *display, owl_window *window, void *data) {
	server_broadcast_outputs(data, false);
}

static void on_window_activate_request(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;
	if (!toplevel) return;

	if (!is_visible(toplevel)) {
		set_output_tagset(server, get_output_state(server, toplevel->output), toplevel->tags);
	}
	toplevel_focus(toplevel);
	arrange(server);
}

static bool on_key_press(owl_display *display, owl_input *input, void *data) {
	oxwc_server *server = data;
	// Let the overlay handle typing, including keys bound without modifiers.
	if (server->keybind_overlay) return false;
	return handle_keybinding(server, input->keysym, input->keysym_base, input->modifiers);
}

/**
 * drives drags and focus follows mouse. focus only changes when the pointer
 * crosses into another window, never during a scroll animation or a warp
 */
static bool on_pointer_motion(owl_display *display, owl_input *input, void *data) {
	oxwc_server *server = data;
	int x = input->pointer_x;
	int y = input->pointer_y;

	if (server->cursor_mode == OXWC_CURSOR_MOVE) {
		process_cursor_move(server, x, y);
		return true;
	} else if (server->cursor_mode == OXWC_CURSOR_RESIZE) {
		process_cursor_resize(server, x, y);
		return true;
	}

	if (server->keybind_overlay) return false;
	oxwc_toplevel *toplevel = toplevel_at(server, x, y);
	if (toplevel) {
		oxwc_output_state *state = get_output_state(server, toplevel->output);
		if (state && state->scroll_anim.active) return false;
	}
	owl_output *out = owl_output_at(display, x, y);
	bool entered_empty_output = !toplevel && out && out != server->active_output;
	if (toplevel == server->hovered && !entered_empty_output) return false;
	server->hovered = toplevel;
	if (server->warping || !server->config.focus_follows_mouse) return false;

	if (!toplevel) {
		if (entered_empty_output) {
			set_active_output(server, out);
			focus_first_visible(server);
			arrange(server);
		}
		return false;
	}
	if (get_focused(server) == toplevel && server->active_output == toplevel->output) return false;
	set_active_output(server, toplevel->output);
	toplevel_focus(toplevel);
	arrange(server);
	return false;
}

static bool on_button_press(owl_display *display, owl_input *input, void *data) {
	oxwc_server *server = data;
	int x = input->pointer_x;
	int y = input->pointer_y;

	if (server->keybind_overlay || owl_display_popup_at(display, x, y)) return false;

	oxwc_toplevel *toplevel = toplevel_at(server, x, y);
	if (!toplevel) {
		owl_output *out = owl_output_at(display, x, y);
		if (out && out != server->active_output) {
			set_active_output(server, out);
		}
		return false;
	}

	oxwc_output_state *state = get_output_state(server, toplevel->output);
	if (!state || state->focused != toplevel || server->active_output != toplevel->output) {
		set_active_output(server, toplevel->output);
		toplevel_focus(toplevel);
		arrange(server);
	}

	uint32_t relevant_mods = OWL_MOD_SHIFT | OWL_MOD_CTRL | OWL_MOD_ALT | OWL_MOD_SUPER;
	uint32_t mods = input->modifiers & relevant_mods;
	if (!server->config.modkey || mods != server->config.modkey || toplevel->is_fullscreen) {
		return false;
	}

	if (input->button != BTN_LEFT && input->button != BTN_RIGHT) return false;

	float_in_place(server, toplevel);

	if (input->button == BTN_LEFT) {
		begin_interactive(toplevel, OXWC_CURSOR_MOVE, 0);
	} else {
		begin_interactive(toplevel, OXWC_CURSOR_RESIZE, OWL_EDGE_BOTTOM | OWL_EDGE_RIGHT);
	}
	return true;
}

static bool on_button_release(owl_display *display, owl_input *input, void *data) {
	oxwc_server *server = data;
	if (server->cursor_mode == OXWC_CURSOR_PASSTHROUGH) return false;
	reset_cursor_mode(server);
	return true;
}

static void on_workspace_activate(owl_display *display, owl_workspace *workspace, void *data) {
	oxwc_server *server = data;
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		if (server->workspaces[i] == workspace) {
			view_tag(server, i);
			return;
		}
	}
}

static void on_workspace_deactivate(owl_display *display, owl_workspace *workspace, void *data) {
}

static void on_layer_surface_map(owl_display *display, owl_layer_surface *surface, void *data) {
	oxwc_server *server = data;
	if (surface->keyboard_interactivity == OWL_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
	    surface->namespace && strcmp(surface->namespace, "oxwc-bar-keybinds") == 0) {
		server->keybind_overlay = surface;
	}
	arrange(server);
}

static void on_layer_surface_unmap(owl_display *display, owl_layer_surface *surface, void *data) {
	oxwc_server *server = data;
	if (server->keybind_overlay == surface) server->keybind_overlay = NULL;
	arrange(server);

	oxwc_toplevel *focused = get_focused(server);
	if (focused) {
		owl_window_focus(focused->window);
	}
}

static void on_render_window(owl_display *display, owl_window *window, void *data) {
	oxwc_server *server = data;
	oxwc_toplevel *toplevel = window->user_data;

	if (!toplevel || toplevel->is_fullscreen) return;

	int x = window->x;
	int y = window->y;
	int w = window->width;
	int h = window->height;
	int bw = server->config.border_width;

	oxwc_output_state *state = get_output_state(server, toplevel->output);
	bool is_focused = state && toplevel == state->focused;
	const float *color = is_focused ? server->config.border_focused : server->config.border_unfocused;

	owl_render_rect(x - bw, y - bw, w + 2 * bw, bw, color[0], color[1], color[2], color[3]);
	owl_render_rect(x - bw, y + h, w + 2 * bw, bw, color[0], color[1], color[2], color[3]);
	owl_render_rect(x - bw, y, bw, h, color[0], color[1], color[2], color[3]);
	owl_render_rect(x + w, y, bw, h, color[0], color[1], color[2], color[3]);
}

static bool gestures_active(oxwc_server *server) {
	return server_current_layout(server) == OXWC_LAYOUT_SCROLLING;
}

static void on_gesture_begin(owl_display *display, owl_gesture *gesture, void *data) {
	oxwc_server *server = data;

	if (gesture->fingers == 3 && gestures_active(server)) {
		oxwc_output_state *state = get_active_state(server);
		if (!state) return;
		state->gesture_active = true;
		state->gesture_start_offset = state->scroll_offset;
		state->gesture_start_focused = state->focused;
		state->gesture_cumulative_dx = 0;
		state->gesture_history_len = 0;
	}
}

static void on_gesture_update(owl_display *display, owl_gesture *gesture, void *data) {
	oxwc_server *server = data;

	if (gesture->fingers == 3) {
		oxwc_output_state *state = get_active_state(server);
		if (!state || !state->output || !state->gesture_active) return;

		rect area = get_usable_area(server, state->output);
		int n = count_tiled_on(server, state->output);
		int gap_inner, gap_outer;
		gaps_for(server, n, &gap_inner, &gap_outer);

		int total_width = gap_outer;
		for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (is_tiled_on(t, state->output)) {
				total_width += get_win_width(area.w, gap_inner, t->width) + gap_inner;
			}
		}

		state->scroll_offset += (int)(gesture->dx * 2.0);
		state->gesture_cumulative_dx += gesture->dx * 2.0;

		uint64_t now = get_time_ms();

		if (state->gesture_history_len < OXWC_GESTURE_HISTORY_SIZE) {
			state->gesture_history[state->gesture_history_len++] = (oxwc_gesture_event){
				.dx = gesture->dx * 2.0,
				.timestamp_ms = now,
			};
		} else {
			memmove(&state->gesture_history[0], &state->gesture_history[1],
			        (OXWC_GESTURE_HISTORY_SIZE - 1) * sizeof(oxwc_gesture_event));
			state->gesture_history[OXWC_GESTURE_HISTORY_SIZE - 1] = (oxwc_gesture_event){
				.dx = gesture->dx * 2.0,
				.timestamp_ms = now,
			};
		}

		int min_scroll = -area.w;
		int max_scroll = total_width;
		if (state->scroll_offset < min_scroll) state->scroll_offset = min_scroll;
		if (state->scroll_offset > max_scroll) state->scroll_offset = max_scroll;

		arrange_output(server, state->output, false);
	}
}

static double calculate_gesture_velocity(oxwc_output_state *state) {
	if (state->gesture_history_len < 2) return 0.0;

	uint64_t now = get_time_ms();
	uint64_t cutoff = now - OXWC_GESTURE_HISTORY_MS;

	double total_delta = 0.0;
	uint64_t first_time = 0;
	uint64_t last_time = 0;
	bool found_first = false;

	for (int i = 0; i < state->gesture_history_len; i++) {
		oxwc_gesture_event *ev = &state->gesture_history[i];
		if (ev->timestamp_ms >= cutoff) {
			total_delta += ev->dx;
			if (!found_first) {
				first_time = ev->timestamp_ms;
				found_first = true;
			}
			last_time = ev->timestamp_ms;
		}
	}

	uint64_t time_diff = last_time - first_time;
	if (time_diff == 0) return 0.0;

	return (total_delta / (double)time_diff) * 1000.0;
}

#define DECELERATION_TOUCHPAD 0.997

static void on_gesture_end(owl_display *display, owl_gesture *gesture, void *data) {
	oxwc_server *server = data;

	if (gesture->fingers == 3) {
		oxwc_output_state *state = get_active_state(server);
		if (!state || !state->output || !state->gesture_active) return;

		state->gesture_active = false;

		rect area = get_usable_area(server, state->output);
		int n = count_tiled_on(server, state->output);
		int gap_inner, gap_outer;
		gaps_for(server, n, &gap_inner, &gap_outer);
		double velocity = calculate_gesture_velocity(state);

		double decel = 1000.0 * log(DECELERATION_TOUCHPAD);
		double projected_offset = state->scroll_offset - (velocity / decel);

		oxwc_toplevel *best = NULL;
		double best_snap = 0;
		double best_dist = 1e9;
		int pos = gap_outer;

		for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
			if (!is_tiled_on(t, state->output)) continue;

			int w = get_win_width(area.w, gap_inner, t->width);
			double snap = pos - gap_outer;

			double dist = fabs(snap - projected_offset);
			if (dist < best_dist) {
				best_dist = dist;
				best_snap = snap;
				best = t;
			}

			pos += w + gap_inner;
		}

		if (!best) {
			arrange_output(server, state->output, true);
			return;
		}

		if (best_snap < 0) best_snap = 0;

		state->focused = best;
		owl_window_focus(best->window);

		anim_start(state, server, state->scroll_offset, best_snap, velocity);
	}
}

static oxwc_output_config *find_output_config(oxwc_server *server, const char *name) {
	for (int i = 0; i < server->config.output_config_count; i++) {
		if (strcasecmp(server->config.output_configs[i].name, name) == 0) {
			return &server->config.output_configs[i];
		}
	}
	return NULL;
}

static void apply_output_config(oxwc_server *server, owl_output *output) {
	oxwc_output_config *cfg = find_output_config(server, output->name);
	if (!cfg) return;

	if (cfg->off) {
		fprintf(stderr, "oxwc: output %s disabled by config\n", output->name);
		return;
	}

	if (cfg->mode_set) {
		if (owl_output_set_mode(output, cfg->width, cfg->height, cfg->refresh)) {
			fprintf(stderr, "oxwc: output %s mode set to %dx%d\n",
				output->name, cfg->width, cfg->height);
		} else {
			fprintf(stderr, "oxwc: output %s mode %dx%d not found\n",
				output->name, cfg->width, cfg->height);
		}
	}

	owl_output_set_scale(output, cfg->scale);

	if (cfg->position_set) {
		owl_output_set_position(output, cfg->x, cfg->y);
	}
}

static void on_output_connect(owl_display *display, owl_output *output, void *data) {
	oxwc_server *server = data;

	apply_output_config(server, output);

	if (server->output_count < OXWC_MAX_OUTPUTS) {
		for (int i = 0; i < server->output_count; i++) {
			if (server->output_states[i].output == output) return;
		}
		memset(&server->output_states[server->output_count], 0, sizeof(oxwc_output_state));
		server->output_states[server->output_count].output = output;
		init_output_tags(server, &server->output_states[server->output_count]);
		server->output_count++;

		if (!server->active_output) {
			set_active_output(server, output);
		}

		arrange_output(server, output, true);
	}
}

static void on_output_disconnect(owl_display *display, owl_output *output, void *data) {
	oxwc_server *server = data;
	if (server->shutting_down) return;

	for (int i = 0; i < server->output_count; i++) {
		if (server->output_states[i].output == output) {
			memmove(&server->output_states[i], &server->output_states[i + 1],
			        (server->output_count - i - 1) * sizeof(oxwc_output_state));
			server->output_count--;
			break;
		}
	}

	if (server->active_output == output) {
		server->active_output = server->output_count > 0
			? server->output_states[0].output : NULL;
	}

	oxwc_output_state *fallback = get_active_state(server);
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (t->output == output) {
			t->output = server->active_output;
			if (fallback) t->tags = fallback->tagset;
		}
	}
	update_workspace_states(server);
	update_workspace_clients(server);

	arrange(server);
}

static void init_tag_states(oxwc_server *server) {
	for (int i = 0; i < server->output_count; i++) {
		init_output_tags(server, &server->output_states[i]);
	}
	server->gaps_enabled = server->config.gaps_enabled;
}

/**
 * recreates the ext-workspace list when tags change on reload
 * windows on removed tags go to the first tag
 */
static void sync_workspaces(oxwc_server *server) {
	int n = tag_count(server);
	bool changed = false;
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		owl_workspace *ws = server->workspaces[i];
		const char *want = i < n ? server->config.tag_names[i] : NULL;
		if ((ws == NULL) != (want == NULL)) { changed = true; break; }
		if (ws && want && (!ws->name || strcmp(ws->name, want) != 0)) { changed = true; break; }
	}
	if (!changed) return;

	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		if (server->workspaces[i]) {
			owl_workspace_destroy(server->workspaces[i]);
			server->workspaces[i] = NULL;
		}
	}
	for (int i = 0; i < n; i++) {
		server->workspaces[i] = owl_workspace_create(server->display, server->config.tag_names[i]);
	}

	unsigned int mask = all_tags_mask(server);
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		if (!(t->tags & mask)) t->tags = 1;
	}
	for (int i = 0; i < server->output_count; i++) {
		oxwc_output_state *state = &server->output_states[i];
		if (!(state->tagset & mask)) state->tagset = 1;
		state->prev_tagset &= mask;
	}

	update_workspace_states(server);
	update_workspace_clients(server);
}

static void apply_device_config(oxwc_server *server) {
	owl_set_keyboard_repeat(server->display, server->config.repeat_rate, server->config.repeat_delay);
	owl_set_keyboard_layout(server->display, server->config.xkb_layout,
	                        server->config.xkb_variant, server->config.xkb_options);
	owl_set_touchpad_config(server->display, server->config.tap_to_click,
	                        server->config.natural_scroll, server->config.accel_profile);
	owl_set_scroll_factor(server->display, server->config.scroll_factor,
	                      server->config.touchpad_scroll_factor);
	if (server->config.cursor_theme) setenv("XCURSOR_THEME", server->config.cursor_theme, 1);
	if (server->config.cursor_size > 0) {
		char size[16];
		snprintf(size, sizeof(size), "%d", server->config.cursor_size);
		setenv("XCURSOR_SIZE", size, 1);
	}
	owl_set_cursor_theme(server->display, server->config.cursor_theme, server->config.cursor_size);
	owl_display_set_xwayland_unscaled(server->display, server->config.xwayland_unscaled);
}

void server_apply_config(oxwc_server *server) {
	apply_device_config(server);

	for (int i = 0; i < server->output_count; i++) {
		apply_output_config(server, server->output_states[i].output);
	}

	init_tag_states(server);
	sync_workspaces(server);
	arrange(server);
	broadcast_layout(server);
	ipc_broadcast(server, "config reloaded");
}

bool server_init(oxwc_server *server, const char *config_path) {
	memset(server, 0, sizeof(oxwc_server));
	server->ipc_fd = -1;

	server->display = owl_display_create();
	if (!server->display) {
		fprintf(stderr, "oxwc: failed to create owl display\n");
		return false;
	}

	config_init(server, config_path);
	ipc_init(server);

	apply_device_config(server);

	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_CREATE, on_window_create, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_DESTROY, on_window_destroy, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_FULLSCREEN, on_window_fullscreen, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_TITLE_CHANGE, on_window_title_change, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_REQUEST_MOVE, on_window_request_move, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_REQUEST_RESIZE, on_window_request_resize, server);
	owl_set_window_callback(server->display, OWL_WINDOW_EVENT_ACTIVATE_REQUEST, on_window_activate_request, server);

	owl_set_input_callback(server->display, OWL_INPUT_EVENT_KEY_PRESS, on_key_press, server);
	owl_set_input_callback(server->display, OWL_INPUT_EVENT_POINTER_MOTION, on_pointer_motion, server);
	owl_set_input_callback(server->display, OWL_INPUT_EVENT_BUTTON_PRESS, on_button_press, server);
	owl_set_input_callback(server->display, OWL_INPUT_EVENT_BUTTON_RELEASE, on_button_release, server);

	owl_set_workspace_callback(server->display, OWL_WORKSPACE_EVENT_ACTIVATE, on_workspace_activate, server);
	owl_set_workspace_callback(server->display, OWL_WORKSPACE_EVENT_DEACTIVATE, on_workspace_deactivate, server);

	owl_set_layer_surface_callback(server->display, OWL_LAYER_SURFACE_EVENT_MAP, on_layer_surface_map, server);
	owl_set_layer_surface_callback(server->display, OWL_LAYER_SURFACE_EVENT_UNMAP, on_layer_surface_unmap, server);

	owl_set_output_callback(server->display, OWL_OUTPUT_EVENT_CONNECT, on_output_connect, server);
	owl_set_output_callback(server->display, OWL_OUTPUT_EVENT_DISCONNECT, on_output_disconnect, server);

	owl_set_gesture_callback(server->display, OWL_GESTURE_SWIPE_BEGIN, on_gesture_begin, server);
	owl_set_gesture_callback(server->display, OWL_GESTURE_SWIPE_UPDATE, on_gesture_update, server);
	owl_set_gesture_callback(server->display, OWL_GESTURE_SWIPE_END, on_gesture_end, server);

	owl_set_render_callback(server->display, on_render_window, server);

	server->cursor_mode = OXWC_CURSOR_PASSTHROUGH;

	int output_count = 0;
	owl_output **outputs = owl_display_get_outputs(server->display, &output_count);
	server->output_count = output_count < OXWC_MAX_OUTPUTS ? output_count : OXWC_MAX_OUTPUTS;
	for (int i = 0; i < server->output_count; i++) {
		memset(&server->output_states[i], 0, sizeof(oxwc_output_state));
		server->output_states[i].output = outputs[i];
		init_output_tags(server, &server->output_states[i]);
		apply_output_config(server, outputs[i]);
	}
	server->active_output = server->output_count > 0 ? outputs[0] : NULL;

	sync_workspaces(server);

	g_server = server;

	return true;
}

/**
 * lets autostart find oxwc-bar next to the binary when running from the source tree
 */
static void prepend_exe_dir_to_path(void) {
	char exe[PATH_MAX];
	ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
	if (n <= 0) return;
	exe[n] = '\0';
	char *slash = strrchr(exe, '/');
	if (!slash) return;
	*slash = '\0';

	const char *old = getenv("PATH");
	char path[PATH_MAX * 4];
	snprintf(path, sizeof(path), "%s:%s", exe, old ? old : "/usr/bin:/bin");
	setenv("PATH", path, 1);
}

void server_run(oxwc_server *server, const char *startup_cmd) {
	prepend_exe_dir_to_path();
	if (!startup_cmd) {
		startup_cmd = server->config.startup_cmd;
	}
	spawn_cmd(server, startup_cmd);
	for (int i = 0; i < server->config.autostart_count; i++) {
		spawn_cmd(server, server->config.autostart[i]);
	}

	fprintf(stderr, "oxwc: running on %s\n", owl_display_get_socket(server->display));
	owl_display_run(server->display);
}

void server_cleanup(oxwc_server *server) {
	server->shutting_down = true;
	ipc_cleanup(server);
	config_cleanup(server);
	owl_display_destroy(server->display);
}

static int focus_stack_remove(oxwc_server *server, oxwc_toplevel *toplevel) {
	for (int i = 0; i < server->focus_stack_len; i++) {
		if (server->focus_stack[i].toplevel == toplevel) {
			int saved_scroll = server->focus_stack[i].scroll_offset;
			memmove(&server->focus_stack[i], &server->focus_stack[i + 1],
			        (server->focus_stack_len - i - 1) * sizeof(oxwc_focus_entry));
			server->focus_stack_len--;
			return saved_scroll;
		}
	}
	oxwc_output_state *state = toplevel ? get_output_state(server, toplevel->output) : NULL;
	return state ? state->scroll_offset : 0;
}

static void focus_stack_push(oxwc_server *server, oxwc_toplevel *toplevel) {
	focus_stack_remove(server, toplevel);

	if (server->focus_stack_len >= OXWC_FOCUS_STACK_SIZE) {
		memmove(&server->focus_stack[0], &server->focus_stack[1],
		        (OXWC_FOCUS_STACK_SIZE - 1) * sizeof(oxwc_focus_entry));
		server->focus_stack_len = OXWC_FOCUS_STACK_SIZE - 1;
	}

	oxwc_output_state *state = get_output_state(server, toplevel->output);
	server->focus_stack[server->focus_stack_len++] = (oxwc_focus_entry){
		.toplevel = toplevel,
		.scroll_offset = state ? state->scroll_offset : 0,
	};
}

static oxwc_focus_entry *focus_stack_get_previous(oxwc_server *server) {
	for (int i = server->focus_stack_len - 1; i >= 0; i--) {
		oxwc_focus_entry *entry = &server->focus_stack[i];
		if (entry->toplevel && is_visible(entry->toplevel)) {
			return entry;
		}
	}
	return NULL;
}

oxwc_toplevel *toplevel_create(oxwc_server *server, owl_window *window) {
	oxwc_toplevel *toplevel = calloc(1, sizeof(oxwc_toplevel));
	if (!toplevel) {
		return NULL;
	}

	toplevel->server = server;
	toplevel->window = window;
	oxwc_output_state *active = get_active_state(server);
	toplevel->tags = active ? active->tagset : 1;
	toplevel->is_fullscreen = false;
	toplevel->preset_index = 1;
	toplevel->width.type = OXWC_WIDTH_PROPORTION;
	toplevel->width.value = oxwc_width_presets[1];
	toplevel->output = server->active_output;

	oxwc_output_state *state = get_output_state(server, toplevel->output);
	oxwc_toplevel *focused = state ? state->focused : NULL;

	if (focused) {
		toplevel->prev = focused;
		toplevel->next = focused->next;
		if (focused->next) {
			focused->next->prev = toplevel;
		}
		focused->next = toplevel;
	} else {
		toplevel->next = server->toplevels;
		if (server->toplevels) {
			server->toplevels->prev = toplevel;
		}
		server->toplevels = toplevel;
	}
	server->toplevel_count++;

	return toplevel;
}

void toplevel_destroy(oxwc_toplevel *toplevel) {
	if (!toplevel) {
		return;
	}

	oxwc_server *server = toplevel->server;
	oxwc_output_state *state = get_output_state(server, toplevel->output);

	int saved_scroll = focus_stack_remove(server, toplevel);

	if (state && state->focused == toplevel) {
		state->focused = NULL;
		oxwc_focus_entry *entry = focus_stack_get_previous(server);
		if (entry && entry->toplevel->output == toplevel->output) {
			state->focused = entry->toplevel;
			state->scroll_offset = saved_scroll;
			owl_window_focus(entry->toplevel->window);
		}
	}
	for (int i = 0; i < server->output_count; i++) {
		if (server->output_states[i].gesture_start_focused == toplevel) {
			server->output_states[i].gesture_start_focused = NULL;
		}
	}
	if (server->grabbed == toplevel) {
		server->grabbed = NULL;
		server->cursor_mode = OXWC_CURSOR_PASSTHROUGH;
	}
	if (server->hovered == toplevel) server->hovered = NULL;

	list_unlink(server, toplevel);

	server->toplevel_count--;
	free(toplevel);
}

void toplevel_focus(oxwc_toplevel *toplevel) {
	if (!toplevel) {
		return;
	}

	oxwc_server *server = toplevel->server;
	oxwc_output_state *state = get_output_state(server, toplevel->output);

	if (state && state->focused == toplevel && toplevel->window->focused) {
		return;
	}

	if (state) {
		state->focused = toplevel;
	}
	focus_stack_push(server, toplevel);
	owl_window_focus(toplevel->window);
	server_broadcast_outputs(server, false);
}

static bool toplevel_contains(oxwc_toplevel *toplevel, int x, int y) {
	int wx = toplevel->window->x;
	int wy = toplevel->window->y;
	int ww = toplevel->window->width;
	int wh = toplevel->window->height;
	return x >= wx && x < wx + ww && y >= wy && y < wy + wh;
}

/**
 * checks fullscreen first, then floating, then tiled
 */
oxwc_toplevel *toplevel_at(oxwc_server *server, int x, int y) {
	owl_output *output = owl_output_at(server->display, x, y);
	oxwc_toplevel *toplevel;
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (toplevel->output != output) continue;
		if (is_visible(toplevel) && toplevel->is_fullscreen && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (is_visible(toplevel) && toplevel->is_floating && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	for (toplevel = server->toplevels; toplevel; toplevel = toplevel->next) {
		if (toplevel->output != output) continue;
		if (is_tiled(toplevel) && toplevel_contains(toplevel, x, y))
			return toplevel;
	}
	return NULL;
}

/**
 * warps to where the scroll animation is heading, not where the window is right now
 */
static void warp_to_focused(oxwc_server *server) {
	oxwc_toplevel *t = get_focused(server);
	owl_output *output = t ? t->output : server->active_output;
	if (!output) return;

	int cx = output->x + output->width / 2;
	int cy = output->y + output->height / 2;
	if (t && t->window) {
		owl_window *w = t->window;
		int x = w->x;
		oxwc_output_state *state = get_output_state(server, t->output);
		if (state && state->scroll_anim.active) {
			x += state->scroll_offset - (int)state->scroll_anim.to;
		}
		cx = x + w->width / 2;
		cy = w->y + w->height / 2;
		if (cx < output->x) cx = output->x;
		if (cx >= output->x + output->width) cx = output->x + output->width - 1;
		if (cy < output->y) cy = output->y;
		if (cy >= output->y + output->height) cy = output->y + output->height - 1;
	}
	server->warping = true;
	owl_display_warp_pointer(server->display, cx, cy);
	server->warping = false;
}

static bool action_moves_focus(oxwc_action action) {
	switch (action) {
	case ACTION_FOCUS_NEXT:
	case ACTION_FOCUS_PREV:
	case ACTION_FOCUS_MONITOR:
	case ACTION_MOVE_NEXT:
	case ACTION_MOVE_PREV:
		return true;
	default:
		return false;
	}
}


bool server_dispatch(
        oxwc_server *server,
        oxwc_action action,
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
	case ACTION_RELOAD_CONFIG:
		if (config_reload(server)) server_apply_config(server);
		break;
	case ACTION_FOCUS_NEXT:
		focus_next(server);
		break;
	case ACTION_FOCUS_PREV:
		focus_prev(server);
		break;
	case ACTION_TOGGLE_WIDTH:
		toggle_width(server, int_arg);
		break;
	case ACTION_MAXIMIZE:
		maximize(server);
		break;
	case ACTION_TOGGLE_FLOATING:
		togglefloating(server);
		break;
	case ACTION_VIEW_TAG:
		view_tag(server, int_arg);
		break;
	case ACTION_MOVE_TO_TAG:
		move_to_tag(server, int_arg);
		break;
	case ACTION_TOGGLE_VIEW_TAG:
		toggle_view_tag(server, int_arg);
		break;
	case ACTION_TOGGLE_TAG:
		toggle_tag(server, int_arg);
		break;
	case ACTION_MOVE_NEXT:
		move_in_stack(server, 1);
		break;
	case ACTION_MOVE_PREV:
		move_in_stack(server, -1);
		break;
	case ACTION_FOCUS_MONITOR:
		focus_monitor(server, int_arg >= 0 ? 1 : -1);
		break;
	case ACTION_MOVE_TO_MONITOR:
		move_to_monitor(server, int_arg >= 0 ? 1 : -1);
		break;
	case ACTION_TOGGLE_FULLSCREEN:
		toggle_fullscreen(server);
		break;
	case ACTION_SET_LAYOUT:
		if (str_arg) {
			oxwc_layout l = config_layout_from_name(str_arg);
			if (l == OXWC_LAYOUT_ERROR) return false;
			set_layout(server, l);
		} else {
			set_layout(server, (oxwc_layout)int_arg);
		}
		break;
	case ACTION_CYCLE_LAYOUT:
		cycle_layout(server);
		break;
	case ACTION_ADJUST_MASTER_FACTOR:
		adjust_master_factor(server, int_arg);
		break;
	case ACTION_INC_NUM_MASTER:
		inc_num_master(server, int_arg);
		break;
	case ACTION_TOGGLE_GAPS:
		toggle_gaps(server);
		break;
	case ACTION_VIEW_NEXT_TAG:
		view_relative_tag(server, 1, false);
		break;
	case ACTION_VIEW_PREV_TAG:
		view_relative_tag(server, -1, false);
		break;
	case ACTION_VIEW_NEXT_NONEMPTY:
		view_relative_tag(server, 1, true);
		break;
	case ACTION_VIEW_PREV_NONEMPTY:
		view_relative_tag(server, -1, true);
		break;
	case ACTION_TOGGLE_BAR:
		ipc_broadcast(server, "bar toggle");
		break;
	case ACTION_SHOW_KEYBINDS:
		ipc_broadcast(server, "keybinds toggle");
		break;
	case ACTION_OUTPUT_POWER:
		for (int i = 0; i < server->output_count; i++) {
			owl_output_set_power(server->output_states[i].output, int_arg != 0);
		}
		break;
	case ACTION_LUA:
	case ACTION_NONE:
	case ACTION_COUNT:
		return false;
	}

	if (server->config.warp_cursor && action_moves_focus(action)) warp_to_focused(server);
	if (server->config.warp_cursor_on_send && action == ACTION_MOVE_TO_MONITOR) warp_to_focused(server);
	return true;
}

static void run_keybind(oxwc_server *server, oxwc_keybind *kb) {
	if (kb->action == ACTION_LUA) {
		config_call_lua(server, kb->arg.ref);
	} else if (kb->action == ACTION_SPAWN) {
		server_dispatch(server, kb->action, 0, kb->arg.cmd);
	} else {
		server_dispatch(server, kb->action, kb->arg.i, NULL);
	}
}

static bool is_modifier_keysym(uint32_t keysym) {
	return keysym >= XKB_KEY_Shift_L && keysym <= XKB_KEY_Hyper_R;
}

static int on_chord_timeout(void *data) {
	oxwc_server *server = data;
	server->chord_len = 0;
	return 0;
}

static void chord_reset(oxwc_server *server) {
	server->chord_len = 0;
	if (server->chord_timer) wl_event_source_timer_update(server->chord_timer, 0);
}

/**
 * multi key bindings are chords: presses are buffered while some chord still
 * matches. buffer clears on timeout, a completed chord, or a miss
 */
bool handle_keybinding(
        oxwc_server *server,
        uint32_t keysym,
        uint32_t keysym_base,
        uint32_t modifiers
    ) {
	uint32_t relevant_mods = OWL_MOD_SHIFT | OWL_MOD_CTRL | OWL_MOD_ALT | OWL_MOD_SUPER;
	uint32_t mods = modifiers & relevant_mods;

	if (is_modifier_keysym(keysym)) return false;

	oxwc_keypress seq[OXWC_MAX_CHORD + 1];
	int seq_len = server->chord_len;
	memcpy(seq, server->chord_buf, seq_len * sizeof(oxwc_keypress));
	seq[seq_len].mods = mods;
	seq[seq_len].key = xkb_keysym_to_lower(keysym);
	seq[seq_len].alt = keysym_base;
	seq_len++;

	bool prefix_match = false;
	for (int i = 0; i < server->config.keybind_count; i++) {
		oxwc_keybind *kb = &server->config.keybinds[i];
		if (kb->key_count < seq_len) continue;
		bool match = true;
		for (int k = 0; k < seq_len; k++) {
			bool key_match = kb->keys[k].key == seq[k].key || kb->keys[k].key == seq[k].alt;
			if (!key_match || kb->keys[k].mods != seq[k].mods) {
				match = false;
				break;
			}
		}
		if (!match) continue;
		if (kb->key_count == seq_len) {
			chord_reset(server);
			run_keybind(server, kb);
			return true;
		}
		prefix_match = true;
	}

	if (prefix_match && seq_len <= OXWC_MAX_CHORD) {
		memcpy(server->chord_buf, seq, seq_len * sizeof(oxwc_keypress));
		server->chord_len = seq_len;
		if (!server->chord_timer) {
			struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
			server->chord_timer = wl_event_loop_add_timer(loop, on_chord_timeout, server);
		}
		wl_event_source_timer_update(server->chord_timer, OXWC_CHORD_TIMEOUT_MS);
		return true;
	}

	if (server->chord_len > 0) {
		chord_reset(server);
		return true;
	}
	return false;
}

void begin_interactive(oxwc_toplevel *toplevel, oxwc_cursor_mode mode, uint32_t edges) {
	oxwc_server *server = toplevel->server;

	if (edges == 0 && mode == OXWC_CURSOR_RESIZE) {
		edges = OWL_EDGE_BOTTOM | OWL_EDGE_RIGHT;
	}

	server->grabbed = toplevel;
	server->cursor_mode = mode;
	server->resize_edges = edges;

	int px, py;
	owl_display_get_pointer(server->display, &px, &py);
	server->grab_x = px;
	server->grab_y = py;
	server->grab_pos_x = toplevel->float_x;
	server->grab_pos_y = toplevel->float_y;
	server->grab_width = toplevel->float_w;
	server->grab_height = toplevel->float_h;
}

void reset_cursor_mode(oxwc_server *server) {
	oxwc_toplevel *toplevel = server->grabbed;
	server->cursor_mode = OXWC_CURSOR_PASSTHROUGH;
	server->grabbed = NULL;
	if (!toplevel) return;

	int px, py;
	owl_display_get_pointer(server->display, &px, &py);
	owl_output *out = owl_output_at(server->display, px, py);
	if (out && out != toplevel->output) {
		move_toplevel_to_output(server, toplevel, out);
	}
	arrange(server);
}

void process_cursor_move(oxwc_server *server, int x, int y) {
	oxwc_toplevel *toplevel = server->grabbed;
	if (!toplevel) {
		return;
	}

	toplevel->float_x = server->grab_pos_x + (x - (int)server->grab_x);
	toplevel->float_y = server->grab_pos_y + (y - (int)server->grab_y);

	owl_window_move(toplevel->window, toplevel->float_x, toplevel->float_y);
	owl_display_request_frame(server->display);
}

void process_cursor_resize(oxwc_server *server, int x, int y) {
	oxwc_toplevel *toplevel = server->grabbed;
	if (!toplevel) {
		return;
	}

	int dx = x - (int)server->grab_x;
	int dy = y - (int)server->grab_y;
	uint32_t edges = server->resize_edges;

	int new_x = server->grab_pos_x;
	int new_y = server->grab_pos_y;
	int new_w = server->grab_width;
	int new_h = server->grab_height;

	if (edges & OWL_EDGE_LEFT) {
		new_x += dx;
		new_w -= dx;
	} else if (edges & OWL_EDGE_RIGHT) {
		new_w += dx;
	}
	if (edges & OWL_EDGE_TOP) {
		new_y += dy;
		new_h -= dy;
	} else if (edges & OWL_EDGE_BOTTOM) {
		new_h += dy;
	}

	if (new_w < OXWC_MIN_FLOAT_SIZE) {
		if (edges & OWL_EDGE_LEFT) new_x -= OXWC_MIN_FLOAT_SIZE - new_w;
		new_w = OXWC_MIN_FLOAT_SIZE;
	}
	if (new_h < OXWC_MIN_FLOAT_SIZE) {
		if (edges & OWL_EDGE_TOP) new_y -= OXWC_MIN_FLOAT_SIZE - new_h;
		new_h = OXWC_MIN_FLOAT_SIZE;
	}

	toplevel->float_x = new_x;
	toplevel->float_y = new_y;
	toplevel->float_w = new_w;
	toplevel->float_h = new_h;

	owl_window_move(toplevel->window, new_x, new_y);
	owl_window_resize(toplevel->window, new_w, new_h);
	owl_display_request_frame(server->display);
}
