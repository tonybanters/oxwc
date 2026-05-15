#ifndef DWC_TYPES_H
#define DWC_TYPES_H

#include <owl/owl.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include "config.h"

#define DWC_GESTURE_HISTORY_SIZE 32
#define DWC_GESTURE_HISTORY_MS 100

typedef struct {
	double dx;
	uint64_t timestamp_ms;
} dwc_gesture_event;

typedef enum {
	DWC_CURSOR_PASSTHROUGH,
	DWC_CURSOR_MOVE,
	DWC_CURSOR_RESIZE,
} dwc_cursor_mode;

typedef struct {
	int x, y, w, h;
} rect;

typedef struct dwc_toplevel dwc_toplevel;
typedef struct dwc_server dwc_server;

typedef enum {
	DWC_WIDTH_PROPORTION,
	DWC_WIDTH_FIXED,
} dwc_width_type;

typedef struct {
	dwc_width_type type;
	float value;
} dwc_width;

#define DWC_PRESET_COUNT 3
static const float dwc_width_presets[DWC_PRESET_COUNT] = { 1.0f/3.0f, 0.5f, 2.0f/3.0f };

#define DWC_FOCUS_STACK_SIZE 64

typedef struct {
	dwc_toplevel *toplevel;
	int scroll_offset;
} dwc_focus_entry;

typedef struct {
	bool active;
	double from;
	double to;
	double velocity;
	uint64_t start_time_ms;
} dwc_scroll_anim;

#define DWC_MAX_OUTPUTS 8

typedef struct {
	dwc_layout layout;
	float mfact;
	int nmaster;
} dwc_tag_state;

typedef struct {
	owl_output *output;
	unsigned int tagset;
	dwc_tag_state tag_states[DWC_MAX_TAGS];
	int scroll_offset;
	dwc_toplevel *focused;
	dwc_scroll_anim scroll_anim;
	bool gesture_active;
	int gesture_start_offset;
	dwc_toplevel *gesture_start_focused;
	double gesture_cumulative_dx;
	dwc_gesture_event gesture_history[DWC_GESTURE_HISTORY_SIZE];
	int gesture_history_len;
} dwc_output_state;

struct dwc_toplevel {
	dwc_server *server;
	owl_window *window;
	owl_output *output;
	unsigned int tags;
	bool is_fullscreen;
	bool is_floating;
	int float_x;
	int float_y;
	int float_w;
	int float_h;
	dwc_width width;
	int preset_index;
	dwc_toplevel *next;
	dwc_toplevel *prev;
};

struct dwc_server {
	owl_display *display;

	dwc_config config;

	dwc_toplevel *toplevels;
	int toplevel_count;

	bool gaps_enabled;

	dwc_output_state output_states[DWC_MAX_OUTPUTS];
	int output_count;
	owl_output *active_output;

	struct wl_event_source *anim_timer;

	owl_workspace *workspaces[DWC_MAX_TAGS];

	dwc_cursor_mode cursor_mode;
	dwc_toplevel *grabbed;
	dwc_toplevel *hovered;
	double grab_x, grab_y;
	int grab_width, grab_height;
	int grab_pos_x, grab_pos_y;
	uint32_t resize_edges;

	dwc_focus_entry focus_stack[DWC_FOCUS_STACK_SIZE];
	int focus_stack_len;

	int ipc_fd;
	char *ipc_path;
};

#endif
