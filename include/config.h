#ifndef OXWC_CONFIG_H
#define OXWC_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include <owl/owl.h>

typedef struct oxwc_server oxwc_server;
typedef struct lua_State lua_State;

#define OXWC_MAX_WINDOW_RULES 64
#define OXWC_MAX_KEYBINDS 256
#define OXWC_MAX_OUTPUT_CONFIGS 8
#define OXWC_MAX_TAGS 12
#define OXWC_MAX_AUTOSTART 32
#define OXWC_MAX_CHORD 4
#define OXWC_MAX_BAR_BLOCKS 16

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
} oxwc_action;

typedef enum {
	OXWC_LAYOUT_ERROR = -1,
	OXWC_LAYOUT_SCROLLING,
	OXWC_LAYOUT_TILING,
	OXWC_LAYOUT_COUNT,
} oxwc_layout;

typedef enum {
	OXWC_FLOAT_CENTER,
	OXWC_FLOAT_TOP_LEFT,
	OXWC_FLOAT_TOP_RIGHT,
	OXWC_FLOAT_BOTTOM_LEFT,
	OXWC_FLOAT_BOTTOM_RIGHT,
	OXWC_FLOAT_TOP_CENTER,
	OXWC_FLOAT_BOTTOM_CENTER,
	OXWC_FLOAT_CENTER_LEFT,
	OXWC_FLOAT_CENTER_RIGHT,
} oxwc_float_position;

typedef struct {
	uint32_t mods;
	xkb_keysym_t key;
	xkb_keysym_t alt;
} oxwc_keypress;

typedef struct {
	oxwc_keypress keys[OXWC_MAX_CHORD];
	int key_count;
	oxwc_action action;
	union {
		char *cmd;
		int32_t i;
		int ref;
	} arg;
	char *description;
} oxwc_keybind;

typedef struct {
	char *app_id;
	char *title;
	bool block_screen_capture;
	bool floating;
	bool fullscreen;
	bool focus;
	int tag;
	float width;
} oxwc_window_rule;

typedef enum {
	OXWC_TRANSFORM_NORMAL,
	OXWC_TRANSFORM_90,
	OXWC_TRANSFORM_180,
	OXWC_TRANSFORM_270,
	OXWC_TRANSFORM_FLIPPED,
	OXWC_TRANSFORM_FLIPPED_90,
	OXWC_TRANSFORM_FLIPPED_180,
	OXWC_TRANSFORM_FLIPPED_270,
} oxwc_transform;

typedef struct {
	char *name;
	int width;
	int height;
	int refresh;
	int x;
	int y;
	float scale;
	oxwc_transform transform;
	bool off;
	bool position_set;
	bool mode_set;
} oxwc_output_config;

typedef struct {
	char *fg;
	char *bg;
	char *underline;
} oxwc_bar_scheme;

typedef struct {
	char *type;
	char *format;
	char *arg;
	char *charging;
	char *discharging;
	char *full;
	char *battery_name;
	char *click;
	char *color;
	int interval;
	bool underline;
} oxwc_bar_block;

typedef struct {
	char *font;
	bool position_bottom;
	int height;
	bool hide_vacant_tags;
	oxwc_bar_scheme scheme_normal;
	oxwc_bar_scheme scheme_selected;
	oxwc_bar_scheme scheme_occupied;
	oxwc_bar_scheme scheme_urgent;
	oxwc_bar_block blocks[OXWC_MAX_BAR_BLOCKS];
	int block_count;
} oxwc_bar_config;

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
	char *autostart[OXWC_MAX_AUTOSTART];
	int autostart_count;

	char *tag_names[OXWC_MAX_TAGS];
	int tag_count;
	bool tag_back_and_forth;
	bool warp_cursor;
	bool warp_cursor_on_send;
	bool focus_follows_mouse;
	bool xwayland_unscaled;

	oxwc_layout default_layout;
	oxwc_layout tag_layouts[OXWC_MAX_TAGS];
	bool tag_layout_set[OXWC_MAX_TAGS];
	char *layout_symbols[OXWC_LAYOUT_COUNT];
	float master_factor;
	int num_master;
	oxwc_float_position floating_position;

	char *xkb_layout;
	char *xkb_variant;
	char *xkb_options;
	bool tap_to_click;
	bool natural_scroll;
	char *accel_profile;
	char *touchpad_accel_profile;
	double pointer_accel;
	double touchpad_pointer_accel;
	float scroll_factor;
	float touchpad_scroll_factor;
	char *cursor_theme;
	int cursor_size;

	oxwc_window_rule window_rules[OXWC_MAX_WINDOW_RULES];
	int window_rule_count;

	oxwc_keybind keybinds[OXWC_MAX_KEYBINDS];
	int keybind_count;

	oxwc_output_config output_configs[OXWC_MAX_OUTPUT_CONFIGS];
	int output_config_count;

	oxwc_bar_config bar;
} oxwc_config;

bool config_init(oxwc_server *server, const char *path);
void config_cleanup(oxwc_server *server);
bool config_reload(oxwc_server *server);
bool config_call_lua(oxwc_server *server, int ref);
const char *config_action_name(oxwc_action action);
oxwc_action config_action_from_name(const char *name);
const char *config_layout_name(oxwc_layout layout);
oxwc_layout config_layout_from_name(const char *name);

#endif
