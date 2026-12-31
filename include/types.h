#ifndef OXWC_TYPES_H
#define OXWC_TYPES_H

#include <owl/owl.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include "config.h"

#define OXWC_GESTURE_HISTORY_SIZE 32
#define OXWC_GESTURE_HISTORY_MS 150

typedef struct {
	double dx;
	uint64_t timestamp_ms;
} oxwc_gesture_event;

typedef enum {
	OXWC_CURSOR_PASSTHROUGH,
	OXWC_CURSOR_MOVE,
	OXWC_CURSOR_RESIZE,
} oxwc_cursor_mode;

typedef struct {
	int x, y, w, h;
} rect;

typedef struct oxwc_toplevel oxwc_toplevel;
typedef struct oxwc_server oxwc_server;
typedef struct oxwc_ipc_client oxwc_ipc_client;

typedef enum {
	OXWC_WIDTH_PROPORTION,
	OXWC_WIDTH_FIXED,
} oxwc_width_type;

typedef struct {
	oxwc_width_type type;
	float value;
} oxwc_width;

#define OXWC_PRESET_COUNT 3
static const float oxwc_width_presets[OXWC_PRESET_COUNT] = { 1.0f/3.0f, 0.5f, 2.0f/3.0f };

#define OXWC_FOCUS_STACK_SIZE 64

typedef struct {
	oxwc_toplevel *toplevel;
	int scroll_offset;
} oxwc_focus_entry;

typedef struct {
	bool active;
	double from;
	double to;
	double velocity;
	uint64_t start_time_ms;
} oxwc_scroll_anim;

#define OXWC_MAX_OUTPUTS 8

typedef struct {
	oxwc_layout layout;
	float mfact;
	int nmaster;
} oxwc_tag_state;

typedef struct {
	owl_output *output;
	unsigned int tagset;
	unsigned int prev_tagset;
	oxwc_tag_state tag_states[OXWC_MAX_TAGS];
	int scroll_offset;
	oxwc_toplevel *focused;
	oxwc_scroll_anim scroll_anim;
	bool gesture_active;
	int gesture_start_offset;
	oxwc_toplevel *gesture_start_focused;
	double gesture_cumulative_dx;
	oxwc_gesture_event gesture_history[OXWC_GESTURE_HISTORY_SIZE];
	int gesture_history_len;
} oxwc_output_state;

struct oxwc_toplevel {
	oxwc_server *server;
	owl_window *window;
	owl_output *output;
	unsigned int tags;
	bool is_fullscreen;
	bool is_floating;
	int float_x;
	int float_y;
	int float_w;
	int float_h;
	oxwc_width width;
	int preset_index;
	oxwc_toplevel *next;
	oxwc_toplevel *prev;
};

#define OXWC_MAX_IPC_CLIENTS 32

struct oxwc_ipc_client {
	oxwc_server *server;
	int fd;
	struct wl_event_source *source;
	bool subscribed;
	char buf[1024];
	size_t buf_len;
};

struct oxwc_server {
	bool shutting_down;
	owl_display *display;

	oxwc_config config;
	lua_State *lua;
	char *config_path;
	char *config_dir;
	char *config_basename;
	int inotify_fd;
	int inotify_wd;
	struct wl_event_source *config_event_source;
	struct wl_event_source *config_reload_timer;

	oxwc_toplevel *toplevels;
	int toplevel_count;

	bool gaps_enabled;

	oxwc_output_state output_states[OXWC_MAX_OUTPUTS];
	int output_count;
	owl_output *active_output;

	struct wl_event_source *anim_timer;

	owl_workspace *workspaces[OXWC_MAX_TAGS];

	oxwc_cursor_mode cursor_mode;
	oxwc_toplevel *grabbed;
	oxwc_toplevel *hovered;
	owl_layer_surface *keybind_overlay;
	bool warping;
	double grab_x, grab_y;
	int grab_width, grab_height;
	int grab_pos_x, grab_pos_y;
	uint32_t resize_edges;

	oxwc_focus_entry focus_stack[OXWC_FOCUS_STACK_SIZE];
	int focus_stack_len;

	oxwc_keypress chord_buf[OXWC_MAX_CHORD];
	int chord_len;
	struct wl_event_source *chord_timer;

	int ipc_fd;
	char *ipc_path;
	struct wl_event_source *ipc_source;
	oxwc_ipc_client *ipc_clients[OXWC_MAX_IPC_CLIENTS];
	int ipc_client_count;
};

#endif
