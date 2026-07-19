#ifndef DWC_CONFIG_H
#define DWC_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include <owl/owl.h>

typedef struct dwc_server dwc_server;

#define DWC_MAX_WINDOW_RULES 64
#define DWC_MAX_TAGS 12

typedef enum {
	ACTION_NONE,
	ACTION_SPAWN,
	ACTION_SPAWN_TERMINAL,
	ACTION_KILL,
	ACTION_QUIT,
	ACTION_RELOAD_CONFIG,
	ACTION_FOCUS_NEXT,
	ACTION_FOCUS_PREV,
	ACTION_TOGGLE_WIDTH,
	ACTION_MAXIMIZE,
	ACTION_TOGGLE_FLOATING,
	ACTION_VIEW_TAG,
	ACTION_MOVE_TO_TAG,
	ACTION_TOGGLE_VIEW_TAG,
	ACTION_TOGGLE_TAG,
	ACTION_MOVE_NEXT,
	ACTION_MOVE_PREV,
	ACTION_FOCUS_MONITOR,
	ACTION_MOVE_TO_MONITOR,
	ACTION_TOGGLE_FULLSCREEN,
	ACTION_SET_LAYOUT,
	ACTION_CYCLE_LAYOUT,
	ACTION_ADJUST_MASTER_FACTOR,
	ACTION_INC_NUM_MASTER,
	ACTION_TOGGLE_GAPS,
	ACTION_VIEW_NEXT_TAG,
	ACTION_VIEW_PREV_TAG,
	ACTION_VIEW_NEXT_NONEMPTY,
	ACTION_VIEW_PREV_NONEMPTY,
	ACTION_TOGGLE_BAR,
	ACTION_SHOW_KEYBINDS,
	ACTION_OUTPUT_POWER,
	ACTION_LUA,
	ACTION_COUNT,
} dwc_action;

typedef enum {
	DWC_LAYOUT_ERROR = -1,
	DWC_LAYOUT_SCROLLING,
	DWC_LAYOUT_TILING,
	DWC_LAYOUT_COUNT,
} dwc_layout;

typedef enum {
	DWC_FLOAT_CENTER,
	DWC_FLOAT_TOP_LEFT,
	DWC_FLOAT_TOP_RIGHT,
	DWC_FLOAT_BOTTOM_LEFT,
	DWC_FLOAT_BOTTOM_RIGHT,
	DWC_FLOAT_TOP_CENTER,
	DWC_FLOAT_BOTTOM_CENTER,
	DWC_FLOAT_CENTER_LEFT,
	DWC_FLOAT_CENTER_RIGHT,
} dwc_float_position;

typedef struct {
	char *app_id;
	char *title;
	bool block_screen_capture;
	bool floating;
	bool fullscreen;
	bool focus;
	int tag;
	float width;
} dwc_window_rule;

typedef struct {
	int gap_inner;
	int gap_outer;
	bool smart_gaps;
	bool gaps_enabled;
	int border_width;
	float border_focused[4];
	float border_unfocused[4];
	int repeat_rate;
	int repeat_delay;
	uint32_t modkey;

	char *terminal;
	char *startup_cmd;

	char *tag_names[DWC_MAX_TAGS];
	int tag_count;
	bool warp_cursor;
	bool warp_cursor_on_send;

	dwc_layout default_layout;
	dwc_layout tag_layouts[DWC_MAX_TAGS];
	bool tag_layout_set[DWC_MAX_TAGS];
	float master_factor;
	int num_master;
	dwc_float_position floating_position;
	bool tap_to_click;
	bool natural_scroll;
	char *accel_profile;

	dwc_window_rule window_rules[DWC_MAX_WINDOW_RULES];
	int window_rule_count;
} dwc_config;

#endif
