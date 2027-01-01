#define _GNU_SOURCE
#include "config.h"
#include "types.h"
#include "oxwc.h"
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
#include <owl/owl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <stddef.h>
#include <libgen.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <wayland-server-core.h>

#define CONFIG_RELOAD_DEBOUNCE_MS 100
#define REGISTRY_CONFIG "oxwc.config"
#define REGISTRY_SERVER "oxwc.server"

static const char config_template[] = {
#embed "../templates/config.lua" suffix(, 0)
};

static const char api_template[] = {
#embed "../templates/oxwc.lua" suffix(, 0)
};

static const char luarc_template[] =
	"{\n"
	"  \"runtime.version\": \"Lua 5.4\",\n"
	"  \"workspace.library\": [\"lib\"],\n"
	"  \"diagnostics.globals\": [\"oxwc\"]\n"
	"}\n";

static const struct {
	const char *name;
	uint32_t mod;
} mod_map[] = {
	{"super",   OWL_MOD_SUPER},
	{"mod4",    OWL_MOD_SUPER},
	{"logo",    OWL_MOD_SUPER},
	{"alt",     OWL_MOD_ALT},
	{"mod1",    OWL_MOD_ALT},
	{"shift",   OWL_MOD_SHIFT},
	{"ctrl",    OWL_MOD_CTRL},
	{"control", OWL_MOD_CTRL},
};

static const struct {
	const char *name;
	oxwc_action action;
} action_map[] = {
	{"spawn",                ACTION_SPAWN},
	{"spawn-terminal",       ACTION_SPAWN_TERMINAL},
	{"kill",                 ACTION_KILL},
	{"quit",                 ACTION_QUIT},
	{"reload-config",        ACTION_RELOAD_CONFIG},
	{"focus-next",           ACTION_FOCUS_NEXT},
	{"focus-prev",           ACTION_FOCUS_PREV},
	{"toggle-width",         ACTION_TOGGLE_WIDTH},
	{"maximize",             ACTION_MAXIMIZE},
	{"toggle-floating",      ACTION_TOGGLE_FLOATING},
	{"view-tag",             ACTION_VIEW_TAG},
	{"move-to-tag",          ACTION_MOVE_TO_TAG},
	{"toggle-view-tag",      ACTION_TOGGLE_VIEW_TAG},
	{"toggle-tag",           ACTION_TOGGLE_TAG},
	{"move-next",            ACTION_MOVE_NEXT},
	{"move-prev",            ACTION_MOVE_PREV},
	{"focus-monitor",        ACTION_FOCUS_MONITOR},
	{"move-to-monitor",      ACTION_MOVE_TO_MONITOR},
	{"toggle-fullscreen",    ACTION_TOGGLE_FULLSCREEN},
	{"set-layout",           ACTION_SET_LAYOUT},
	{"cycle-layout",         ACTION_CYCLE_LAYOUT},
	{"adjust-master-factor", ACTION_ADJUST_MASTER_FACTOR},
	{"inc-num-master",       ACTION_INC_NUM_MASTER},
	{"toggle-gaps",          ACTION_TOGGLE_GAPS},
	{"view-next-tag",        ACTION_VIEW_NEXT_TAG},
	{"view-prev-tag",        ACTION_VIEW_PREV_TAG},
	{"view-next-nonempty",   ACTION_VIEW_NEXT_NONEMPTY},
	{"view-prev-nonempty",   ACTION_VIEW_PREV_NONEMPTY},
	{"toggle-bar",           ACTION_TOGGLE_BAR},
	{"show-keybinds",        ACTION_SHOW_KEYBINDS},
	{"output-power",         ACTION_OUTPUT_POWER},
	{"lua",                  ACTION_LUA},
};

static const char *layout_names[OXWC_LAYOUT_COUNT] = {
	[OXWC_LAYOUT_SCROLLING] = "scrolling",
	[OXWC_LAYOUT_TILING] = "tiling",
};

static const char *default_layout_symbols[OXWC_LAYOUT_COUNT] = {
	[OXWC_LAYOUT_SCROLLING] = "[S]",
	[OXWC_LAYOUT_TILING] = "[T]",
};

const char *config_action_name(oxwc_action action) {
	for (size_t i = 0; i < sizeof(action_map)/sizeof(action_map[0]); i++) {
		if (action_map[i].action == action) return action_map[i].name;
	}
	return "none";
}

oxwc_action config_action_from_name(const char *name) {
	if (!name) return ACTION_NONE;
	for (size_t i = 0; i < sizeof(action_map)/sizeof(action_map[0]); i++) {
		if (strcmp(name, action_map[i].name) == 0) return action_map[i].action;
	}
	return ACTION_NONE;
}

const char *config_layout_name(oxwc_layout layout) {
	if (layout < 0 || layout >= OXWC_LAYOUT_COUNT) return "unknown";
	return layout_names[layout];
}

oxwc_layout config_layout_from_name(const char *name) {
	if (!name) return OXWC_LAYOUT_ERROR;
	if (strcasecmp(name, "scrolling") == 0 || strcasecmp(name, "scroll") == 0)
		return OXWC_LAYOUT_SCROLLING;
	if (strcasecmp(name, "tiling") == 0 || strcasecmp(name, "tile") == 0)
		return OXWC_LAYOUT_TILING;
	return OXWC_LAYOUT_ERROR;
}

static void set_string(char **dst, const char *value) {
	free(*dst);
	*dst = value ? strdup(value) : NULL;
}

static bool parse_color(const char *str, float *out) {
	if (!str || str[0] != '#' || strlen(str) != 7) return false;
	unsigned int r, g, b;
	if (sscanf(str + 1, "%02x%02x%02x", &r, &g, &b) != 3) return false;
	out[0] = r / 255.0f;
	out[1] = g / 255.0f;
	out[2] = b / 255.0f;
	out[3] = 1.0f;
	return true;
}

static void set_scheme(
        oxwc_bar_scheme *s,
        const char *fg,
        const char *bg,
        const char *ul
    ) {
	set_string(&s->fg, fg);
	set_string(&s->bg, bg);
	set_string(&s->underline, ul);
}

static void free_scheme(oxwc_bar_scheme *s) {
	free(s->fg);
	free(s->bg);
	free(s->underline);
	memset(s, 0, sizeof(*s));
}

static void free_bar_block(oxwc_bar_block *b) {
	free(b->type);
	free(b->format);
	free(b->arg);
	free(b->charging);
	free(b->discharging);
	free(b->full);
	free(b->battery_name);
	free(b->click);
	free(b->color);
	memset(b, 0, sizeof(*b));
}

static void config_set_defaults(oxwc_config *config) {
	memset(config, 0, sizeof(*config));
	config->gap_inner = 5;
	config->gap_outer = 5;
	config->smart_gaps = false;
	config->gaps_enabled = true;
	config->border_width = 2;
	parse_color("#929dcc", config->border_focused);
	parse_color("#4d4d4d", config->border_unfocused);
	config->repeat_rate = 35;
	config->repeat_delay = 200;
	config->modkey = OWL_MOD_SUPER;
	config->terminal = strdup("foot");
	config->tag_count = 9;
	for (int i = 0; i < config->tag_count; i++) {
		char name[16];
		snprintf(name, sizeof(name), "%d", i + 1);
		config->tag_names[i] = strdup(name);
	}
	config->default_layout = OXWC_LAYOUT_SCROLLING;
	for (int i = 0; i < OXWC_LAYOUT_COUNT; i++) {
		config->layout_symbols[i] = strdup(default_layout_symbols[i]);
	}
	config->master_factor = 0.55f;
	config->num_master = 1;
	config->floating_position = OXWC_FLOAT_CENTER;
	config->tap_to_click = true;
	config->natural_scroll = false;
	config->pointer_accel = 0.0;
	config->touchpad_pointer_accel = 0.0;
	config->scroll_factor = 1.0f;
	config->touchpad_scroll_factor = 1.0f;
	config->warp_cursor = true;
	config->warp_cursor_on_send = true;
	config->focus_follows_mouse = true;

	oxwc_bar_config *bar = &config->bar;
	bar->font = strdup("monospace:style=Bold:size=10");
	bar->height = 30;
	set_scheme(&bar->scheme_normal, "#c0cbf5", "#1a1b26", "#1a1b26");
	set_scheme(&bar->scheme_selected, "#1a1b26", "#7aa2f7", "#7aa2f7");
	set_scheme(&bar->scheme_occupied, "#c0cbf5", "#414565", "#414565");
	set_scheme(&bar->scheme_urgent, "#1a1b26", "#f7768e", "#f7768e");
	oxwc_bar_block *b = &bar->blocks[bar->block_count++];
	b->type = strdup("datetime");
	b->format = strdup("{}");
	b->arg = strdup("%a %b %d  %H:%M");
	b->interval = 60;
}

static void config_free_strings(oxwc_config *config) {
	for (int i = 0; i < config->window_rule_count; i++) {
		free(config->window_rules[i].app_id);
		free(config->window_rules[i].title);
	}
	for (int i = 0; i < config->keybind_count; i++) {
		if (config->keybinds[i].action == ACTION_SPAWN)
			free(config->keybinds[i].arg.cmd);
		free(config->keybinds[i].description);
	}
	for (int i = 0; i < config->output_config_count; i++) {
		free(config->output_configs[i].name);
	}
	for (int i = 0; i < config->autostart_count; i++) {
		free(config->autostart[i]);
	}
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		free(config->tag_names[i]);
	}
	for (int i = 0; i < OXWC_LAYOUT_COUNT; i++) {
		free(config->layout_symbols[i]);
	}
	free(config->terminal);
	free(config->startup_cmd);
	free(config->xkb_layout);
	free(config->xkb_variant);
	free(config->xkb_options);
	free(config->accel_profile);
	free(config->touchpad_accel_profile);
	free(config->cursor_theme);

	oxwc_bar_config *bar = &config->bar;
	free(bar->font);
	free_scheme(&bar->scheme_normal);
	free_scheme(&bar->scheme_selected);
	free_scheme(&bar->scheme_occupied);
	free_scheme(&bar->scheme_urgent);
	for (int i = 0; i < bar->block_count; i++) free_bar_block(&bar->blocks[i]);
	memset(config, 0, sizeof(*config));
}

static oxwc_config *cfg(lua_State *L) {
	lua_getfield(L, LUA_REGISTRYINDEX, REGISTRY_CONFIG);
	oxwc_config *config = lua_touserdata(L, -1);
	lua_pop(L, 1);
	return config;
}

static uint32_t mod_from_name(lua_State *L, const char *name) {
	for (size_t i = 0; i < sizeof(mod_map)/sizeof(mod_map[0]); i++) {
		if (strcasecmp(name, mod_map[i].name) == 0) return mod_map[i].mod;
	}
	return luaL_error(L, "unknown modifier '%s'", name);
}

static uint32_t mods_from_table(lua_State *L, int idx) {
	idx = lua_absindex(L, idx);
	if (lua_isstring(L, idx)) return mod_from_name(L, lua_tostring(L, idx));
	luaL_checktype(L, idx, LUA_TTABLE);
	uint32_t mods = 0;
	lua_Integer n = luaL_len(L, idx);
	for (lua_Integer i = 1; i <= n; i++) {
		lua_geti(L, idx, i);
		mods |= mod_from_name(L, luaL_checkstring(L, -1));
		lua_pop(L, 1);
	}
	return mods;
}

static xkb_keysym_t keysym_from_name(lua_State *L, const char *name) {
	xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
	if (sym == XKB_KEY_NoSymbol) sym = xkb_keysym_from_name(name, XKB_KEYSYM_CASE_INSENSITIVE);
	if (sym == XKB_KEY_NoSymbol) return luaL_error(L, "unknown key '%s'", name);
	return xkb_keysym_to_lower(sym);
}

static const char *opt_field_string(lua_State *L, int idx, const char *key) {
	lua_getfield(L, idx, key);
	const char *s = lua_isstring(L, -1) ? lua_tostring(L, -1) : NULL;
	lua_pop(L, 1);
	return s;
}

static bool opt_field_bool(
        lua_State *L,
        int idx,
        const char *key,
        bool fallback
    ) {
	lua_getfield(L, idx, key);
	bool v = lua_isboolean(L, -1) ? lua_toboolean(L, -1) : fallback;
	lua_pop(L, 1);
	return v;
}

static lua_Number opt_field_number(
        lua_State *L,
        int idx,
        const char *key,
        lua_Number fallback
    ) {
	lua_getfield(L, idx, key);
	lua_Number v = lua_isnumber(L, -1) ? lua_tonumber(L, -1) : fallback;
	lua_pop(L, 1);
	return v;
}

static int push_action(
        lua_State *L,
        const char *name,
        bool has_int,
        lua_Integer int_arg,
        const char *str_arg
    ) {
	lua_createtable(L, 0, 2);
	lua_pushstring(L, name);
	lua_setfield(L, -2, "__action");
	if (str_arg) {
		lua_pushstring(L, str_arg);
		lua_setfield(L, -2, "arg");
	} else if (has_int) {
		lua_pushinteger(L, int_arg);
		lua_setfield(L, -2, "arg");
	}
	return 1;
}

static int action_simple(lua_State *L, const char *name) {
	return push_action(L, name, false, 0, NULL);
}

static int action_int(lua_State *L, const char *name, lua_Integer fallback) {
	lua_Integer v = luaL_optinteger(L, 1, fallback);
	return push_action(L, name, true, v, NULL);
}

/**
 * joins a table into one shell command, quoting each element so spaces survive sh -c
 */
static void join_command(lua_State *L, int idx) {
	idx = lua_absindex(L, idx);
	if (lua_isstring(L, idx)) {
		lua_pushvalue(L, idx);
		return;
	}
	luaL_checktype(L, idx, LUA_TTABLE);
	luaL_Buffer b;
	luaL_buffinit(L, &b);
	lua_Integer n = luaL_len(L, idx);
	for (lua_Integer i = 1; i <= n; i++) {
		lua_geti(L, idx, i);
		const char *part = luaL_checkstring(L, -1);
		if (i > 1) luaL_addchar(&b, ' ');
		luaL_addchar(&b, '\'');
		for (const char *p = part; *p; p++) {
			if (*p == '\'') luaL_addstring(&b, "'\\''");
			else luaL_addchar(&b, *p);
		}
		luaL_addchar(&b, '\'');
		lua_pop(L, 1);
	}
	luaL_pushresult(&b);
}

static int l_spawn(lua_State *L) {
	join_command(L, 1);
	const char *cmd = lua_tostring(L, -1);
	push_action(L, "spawn", false, 0, cmd);
	return 1;
}

static int l_spawn_terminal(lua_State *L) { return action_simple(L, "spawn-terminal"); }
static int l_quit(lua_State *L) { return action_simple(L, "quit"); }
static int l_reload(lua_State *L) { return action_simple(L, "reload-config"); }
static int l_toggle_bar(lua_State *L) { return action_simple(L, "toggle-bar"); }
static int l_toggle_gaps(lua_State *L) { return action_simple(L, "toggle-gaps"); }
static int l_show_keybinds(lua_State *L) { return action_simple(L, "show-keybinds"); }
static int l_set_master_factor(lua_State *L) { return action_int(L, "adjust-master-factor", 5); }
static int l_inc_num_master(lua_State *L) { return action_int(L, "inc-num-master", 1); }

static int l_client_kill(lua_State *L) { return action_simple(L, "kill"); }
static int l_client_toggle_fullscreen(lua_State *L) { return action_simple(L, "toggle-fullscreen"); }
static int l_client_toggle_floating(lua_State *L) { return action_simple(L, "toggle-floating"); }
static int l_client_focus_stack(lua_State *L) {
	lua_Integer dir = luaL_optinteger(L, 1, 1);
	return action_simple(L, dir >= 0 ? "focus-next" : "focus-prev");
}
static int l_client_move_stack(lua_State *L) {
	lua_Integer dir = luaL_optinteger(L, 1, 1);
	return action_simple(L, dir >= 0 ? "move-next" : "move-prev");
}

static int l_layout_set(lua_State *L) {
	const char *name = luaL_checkstring(L, 1);
	oxwc_layout layout = config_layout_from_name(name);
	if (layout == OXWC_LAYOUT_ERROR) return luaL_error(L, "unknown layout '%s'", name);
	return push_action(L, "set-layout", true, layout, NULL);
}
static int l_layout_cycle(lua_State *L) { return action_simple(L, "cycle-layout"); }
static int l_layout_cycle_width(lua_State *L) { return action_int(L, "toggle-width", 1); }
static int l_layout_maximize(lua_State *L) { return action_simple(L, "maximize"); }

static int l_tag_view(lua_State *L) { return action_int(L, "view-tag", 0); }
static int l_tag_move_to(lua_State *L) { return action_int(L, "move-to-tag", 0); }
static int l_tag_toggle_view(lua_State *L) { return action_int(L, "toggle-view-tag", 0); }
static int l_tag_toggle(lua_State *L) { return action_int(L, "toggle-tag", 0); }
static int l_tag_view_next(lua_State *L) { return action_simple(L, "view-next-tag"); }
static int l_tag_view_prev(lua_State *L) { return action_simple(L, "view-prev-tag"); }
static int l_tag_view_next_nonempty(lua_State *L) { return action_simple(L, "view-next-nonempty"); }
static int l_tag_view_prev_nonempty(lua_State *L) { return action_simple(L, "view-prev-nonempty"); }

static int l_monitor_focus(lua_State *L) { return action_int(L, "focus-monitor", 1); }
static int l_monitor_tag(lua_State *L) { return action_int(L, "move-to-monitor", 1); }

static int l_output_power(lua_State *L) {
	bool on = lua_isnoneornil(L, 1) ? true : lua_toboolean(L, 1);
	if (lua_isinteger(L, 1)) on = lua_tointeger(L, 1) != 0;
	return push_action(L, "output-power", true, on ? 1 : 0, NULL);
}

static int l_set_terminal(lua_State *L) {
	set_string(&cfg(L)->terminal, luaL_checkstring(L, 1));
	return 0;
}

static int l_set_modkey(lua_State *L) {
	cfg(L)->modkey = mods_from_table(L, 1);
	return 0;
}

static int l_set_tags(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	lua_Integer n = luaL_len(L, 1);
	if (n < 1) return luaL_error(L, "set_tags needs at least one tag");
	if (n > OXWC_MAX_TAGS) return luaL_error(L, "at most %d tags are supported", OXWC_MAX_TAGS);
	for (int i = 0; i < OXWC_MAX_TAGS; i++) {
		free(config->tag_names[i]);
		config->tag_names[i] = NULL;
	}
	config->tag_count = 0;
	for (lua_Integer i = 1; i <= n; i++) {
		lua_geti(L, 1, i);
		config->tag_names[config->tag_count++] = strdup(luaL_checkstring(L, -1));
		lua_pop(L, 1);
	}
	return 0;
}

static int l_set_layout(lua_State *L) {
	const char *name = luaL_checkstring(L, 1);
	oxwc_layout layout = config_layout_from_name(name);
	if (layout == OXWC_LAYOUT_ERROR) return luaL_error(L, "unknown layout '%s'", name);
	cfg(L)->default_layout = layout;
	return 0;
}

static int l_set_tag_layout(lua_State *L) {
	lua_Integer tag = luaL_checkinteger(L, 1);
	const char *name = luaL_checkstring(L, 2);
	if (tag < 1 || tag > OXWC_MAX_TAGS) return luaL_error(L, "tag index %d out of range", (int)tag);
	oxwc_layout layout = config_layout_from_name(name);
	if (layout == OXWC_LAYOUT_ERROR) return luaL_error(L, "unknown layout '%s'", name);
	oxwc_config *config = cfg(L);
	config->tag_layouts[tag - 1] = layout;
	config->tag_layout_set[tag - 1] = true;
	return 0;
}

static int l_set_layout_symbol(lua_State *L) {
	const char *name = luaL_checkstring(L, 1);
	const char *symbol = luaL_checkstring(L, 2);
	oxwc_layout layout = config_layout_from_name(name);
	if (layout == OXWC_LAYOUT_ERROR) return 0;
	set_string(&cfg(L)->layout_symbols[layout], symbol);
	return 0;
}

static int l_set_floating_position(lua_State *L) {
	static const struct { const char *name; oxwc_float_position pos; } table[] = {
		{"center", OXWC_FLOAT_CENTER},
		{"top-left", OXWC_FLOAT_TOP_LEFT}, {"top_left", OXWC_FLOAT_TOP_LEFT},
		{"top-right", OXWC_FLOAT_TOP_RIGHT}, {"top_right", OXWC_FLOAT_TOP_RIGHT},
		{"bottom-left", OXWC_FLOAT_BOTTOM_LEFT}, {"bottom_left", OXWC_FLOAT_BOTTOM_LEFT},
		{"bottom-right", OXWC_FLOAT_BOTTOM_RIGHT}, {"bottom_right", OXWC_FLOAT_BOTTOM_RIGHT},
		{"top-center", OXWC_FLOAT_TOP_CENTER}, {"top_center", OXWC_FLOAT_TOP_CENTER},
		{"bottom-center", OXWC_FLOAT_BOTTOM_CENTER}, {"bottom_center", OXWC_FLOAT_BOTTOM_CENTER},
		{"center-left", OXWC_FLOAT_CENTER_LEFT}, {"center_left", OXWC_FLOAT_CENTER_LEFT},
		{"center-right", OXWC_FLOAT_CENTER_RIGHT}, {"center_right", OXWC_FLOAT_CENTER_RIGHT},
	};
	const char *name = luaL_checkstring(L, 1);
	for (size_t i = 0; i < sizeof(table)/sizeof(table[0]); i++) {
		if (strcasecmp(name, table[i].name) == 0) {
			cfg(L)->floating_position = table[i].pos;
			return 0;
		}
	}
	return luaL_error(L, "unknown floating position '%s'", name);
}

static int l_set_tag_back_and_forth(lua_State *L) {
	cfg(L)->tag_back_and_forth = lua_toboolean(L, 1);
	return 0;
}

static int l_set_warp_cursor(lua_State *L) {
	cfg(L)->warp_cursor = lua_toboolean(L, 1);
	return 0;
}

static int l_set_warp_cursor_on_send(lua_State *L) {
	cfg(L)->warp_cursor_on_send = lua_toboolean(L, 1);
	return 0;
}

static int l_set_focus_follows_mouse(lua_State *L) {
	cfg(L)->focus_follows_mouse = lua_toboolean(L, 1);
	return 0;
}

static int l_set_xwayland_unscaled(lua_State *L) {
	cfg(L)->xwayland_unscaled = lua_toboolean(L, 1);
	return 0;
}

static int l_set_repeat_rate(lua_State *L) {
	oxwc_config *config = cfg(L);
	config->repeat_rate = (int)luaL_checkinteger(L, 1);
	config->repeat_delay = (int)luaL_optinteger(L, 2, config->repeat_delay);
	return 0;
}

static int l_set_cursor_theme(lua_State *L) {
	oxwc_config *config = cfg(L);
	if (!lua_isnoneornil(L, 1)) set_string(&config->cursor_theme, luaL_checkstring(L, 1));
	if (!lua_isnoneornil(L, 2)) config->cursor_size = (int)luaL_checkinteger(L, 2);
	return 0;
}

static int l_autostart(lua_State *L) {
	oxwc_config *config = cfg(L);
	int top = lua_gettop(L);
	for (int a = 1; a <= top; a++) {
		if (lua_istable(L, a)) {
			lua_Integer n = luaL_len(L, a);
			for (lua_Integer i = 1; i <= n && config->autostart_count < OXWC_MAX_AUTOSTART; i++) {
				lua_geti(L, a, i);
				join_command(L, -1);
				config->autostart[config->autostart_count++] = strdup(lua_tostring(L, -1));
				lua_pop(L, 2);
			}
		} else if (config->autostart_count < OXWC_MAX_AUTOSTART) {
			config->autostart[config->autostart_count++] = strdup(luaL_checkstring(L, a));
		}
	}
	return 0;
}

static int l_set_startup(lua_State *L) {
	join_command(L, 1);
	set_string(&cfg(L)->startup_cmd, lua_tostring(L, -1));
	return 0;
}

static int l_noop(lua_State *L) {
	return 0;
}

static int l_border_set_width(lua_State *L) {
	cfg(L)->border_width = (int)luaL_checkinteger(L, 1);
	return 0;
}

static int l_border_set_focused_color(lua_State *L) {
	const char *s = luaL_checkstring(L, 1);
	if (!parse_color(s, cfg(L)->border_focused)) return luaL_error(L, "bad color '%s', expected #rrggbb", s);
	return 0;
}

static int l_border_set_unfocused_color(lua_State *L) {
	const char *s = luaL_checkstring(L, 1);
	if (!parse_color(s, cfg(L)->border_unfocused)) return luaL_error(L, "bad color '%s', expected #rrggbb", s);
	return 0;
}

static int l_gaps_set_inner(lua_State *L) {
	cfg(L)->gap_inner = (int)luaL_checkinteger(L, 1);
	return 0;
}

static int l_gaps_set_outer(lua_State *L) {
	cfg(L)->gap_outer = (int)luaL_checkinteger(L, 1);
	return 0;
}

static int l_gaps_set(lua_State *L) {
	oxwc_config *config = cfg(L);
	config->gap_inner = (int)luaL_checkinteger(L, 1);
	config->gap_outer = (int)luaL_optinteger(L, 2, config->gap_inner);
	return 0;
}

static int l_gaps_set_smart(lua_State *L) {
	cfg(L)->smart_gaps = lua_toboolean(L, 1);
	return 0;
}

static int l_gaps_set_enabled(lua_State *L) {
	cfg(L)->gaps_enabled = lua_toboolean(L, 1);
	return 0;
}

static int l_layout_set_master_factor(lua_State *L) {
	lua_Number f = luaL_checknumber(L, 1);
	if (f <= 0.05 || f >= 0.95) return luaL_error(L, "master factor must be between 0.05 and 0.95");
	cfg(L)->master_factor = (float)f;
	return 0;
}

static int l_layout_set_num_master(lua_State *L) {
	cfg(L)->num_master = (int)luaL_checkinteger(L, 1);
	return 0;
}

static int l_input_keyboard(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	const char *s;
	if ((s = opt_field_string(L, 1, "layout"))) set_string(&config->xkb_layout, s);
	if ((s = opt_field_string(L, 1, "variant"))) set_string(&config->xkb_variant, s);
	if ((s = opt_field_string(L, 1, "options"))) set_string(&config->xkb_options, s);
	lua_getfield(L, 1, "repeat_rate");
	if (lua_isinteger(L, -1)) config->repeat_rate = (int)lua_tointeger(L, -1);
	lua_pop(L, 1);
	lua_getfield(L, 1, "repeat_delay");
	if (lua_isinteger(L, -1)) config->repeat_delay = (int)lua_tointeger(L, -1);
	lua_pop(L, 1);
	return 0;
}

static int l_input_touchpad(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	config->tap_to_click = opt_field_bool(L, 1, "tap", config->tap_to_click);
	config->natural_scroll = opt_field_bool(L, 1, "natural_scroll", config->natural_scroll);
	config->touchpad_scroll_factor = (float)opt_field_number(L, 1, "scroll_factor",
		config->touchpad_scroll_factor);
	const char *s = opt_field_string(L, 1, "accel_profile");
	if (s) set_string(&config->touchpad_accel_profile, s);
	lua_Number d = opt_field_number(L, 1, "pointer_accel", config->touchpad_pointer_accel);
	if (!(d >= -1.0 && d <= 1.0)) luaL_error(L, "touchpad pointer_accel must be between -1 and 1");
	config->touchpad_pointer_accel = d;
	return 0;
}

static int l_input_mouse(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	config->scroll_factor = (float)opt_field_number(L, 1, "scroll_factor", config->scroll_factor);
	const char *s = opt_field_string(L, 1, "accel_profile");
	if (s) set_string(&config->accel_profile, s);
	lua_Number d = opt_field_number(L, 1, "pointer_accel", config->pointer_accel);
	if (!(d >= -1.0 && d <= 1.0)) luaL_error(L, "mouse pointer_accel must be between -1 and 1");
	config->pointer_accel = d;
	return 0;
}

static int l_rule_add(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	if (config->window_rule_count >= OXWC_MAX_WINDOW_RULES) return luaL_error(L, "too many window rules");

	const char *app_id = opt_field_string(L, 1, "app_id");
	if (!app_id) app_id = opt_field_string(L, 1, "class");
	if (!app_id) app_id = opt_field_string(L, 1, "instance");
	const char *title = opt_field_string(L, 1, "title");
	if (!app_id && !title) return luaL_error(L, "a rule needs app_id or title");

	oxwc_window_rule *wr = &config->window_rules[config->window_rule_count++];
	memset(wr, 0, sizeof(*wr));
	if (app_id) wr->app_id = strdup(app_id);
	if (title) wr->title = strdup(title);
	wr->floating = opt_field_bool(L, 1, "floating", false);
	wr->fullscreen = opt_field_bool(L, 1, "fullscreen", false);
	wr->focus = opt_field_bool(L, 1, "focus", false);
	wr->block_screen_capture = opt_field_bool(L, 1, "block_screen_capture", false);
	wr->tag = (int)opt_field_number(L, 1, "tag", 0);
	wr->width = (float)opt_field_number(L, 1, "width", 0);
	return 0;
}

static void read_action(lua_State *L, int idx, oxwc_keybind *bind) {
	if (lua_isfunction(L, idx)) {
		lua_pushvalue(L, idx);
		bind->action = ACTION_LUA;
		bind->arg.ref = luaL_ref(L, LUA_REGISTRYINDEX);
		return;
	}
	if (lua_isstring(L, idx)) {
		bind->action = config_action_from_name(lua_tostring(L, idx));
		if (bind->action == ACTION_NONE || bind->action == ACTION_LUA)
			luaL_error(L, "unknown action '%s'", lua_tostring(L, idx));
		return;
	}
	if (!lua_istable(L, idx)) luaL_error(L, "action must be an oxwc action, a function or an action name");

	const char *name = opt_field_string(L, idx, "__action");
	if (!name) luaL_error(L, "table is not an oxwc action");
	bind->action = config_action_from_name(name);
	if (bind->action == ACTION_NONE || bind->action == ACTION_LUA) luaL_error(L, "unknown action '%s'", name);

	lua_getfield(L, idx, "arg");
	if (bind->action == ACTION_SPAWN) {
		bind->arg.cmd = strdup(luaL_checkstring(L, -1));
	} else if (lua_isinteger(L, -1)) {
		bind->arg.i = (int32_t)lua_tointeger(L, -1);
	} else if (lua_isnumber(L, -1)) {
		bind->arg.i = (int32_t)(lua_tonumber(L, -1) * 100.0);
	}
	lua_pop(L, 1);
}

static oxwc_keybind *new_keybind(lua_State *L) {
	oxwc_config *config = cfg(L);
	if (config->keybind_count >= OXWC_MAX_KEYBINDS) luaL_error(L, "too many keybinds");
	oxwc_keybind *bind = &config->keybinds[config->keybind_count];
	memset(bind, 0, sizeof(*bind));
	return bind;
}

static int l_key_bind(lua_State *L) {
	oxwc_keybind *bind = new_keybind(L);
	bind->keys[0].mods = mods_from_table(L, 1);
	bind->keys[0].key = keysym_from_name(L, luaL_checkstring(L, 2));
	bind->key_count = 1;
	read_action(L, 3, bind);
	if (lua_isstring(L, 4)) bind->description = strdup(lua_tostring(L, 4));
	cfg(L)->keybind_count++;
	return 0;
}

/**
 * oxwc.key.chord(mods, "x", "f", action [, desc]) where only the first key has mods
 * or oxwc.key.chord({ {mods, "x"}, {mods, "f"} }, action [, desc])
 */
static int l_key_chord(lua_State *L) {
	oxwc_keybind *bind = new_keybind(L);
	int action_idx;

	lua_geti(L, 1, 1);
	bool pair_list = lua_istable(L, -1);
	lua_pop(L, 1);

	if (pair_list) {
		lua_Integer n = luaL_len(L, 1);
		if (n < 1 || n > OXWC_MAX_CHORD) return luaL_error(L, "a chord has 1 to %d keys", OXWC_MAX_CHORD);
		for (lua_Integer i = 1; i <= n; i++) {
			lua_geti(L, 1, i);
			lua_geti(L, -1, 1);
			bind->keys[bind->key_count].mods = mods_from_table(L, -1);
			lua_pop(L, 1);
			lua_geti(L, -1, 2);
			bind->keys[bind->key_count].key = keysym_from_name(L, luaL_checkstring(L, -1));
			lua_pop(L, 2);
			bind->key_count++;
		}
		action_idx = 2;
	} else {
		uint32_t mods = mods_from_table(L, 1);
		int i = 2;
		while (lua_type(L, i) == LUA_TSTRING && bind->key_count < OXWC_MAX_CHORD) {
			if (bind->key_count > 0 && config_action_from_name(lua_tostring(L, i)) != ACTION_NONE) break;
			bind->keys[bind->key_count].mods = bind->key_count == 0 ? mods : 0;
			bind->keys[bind->key_count].key = keysym_from_name(L, lua_tostring(L, i));
			bind->key_count++;
			i++;
		}
		if (bind->key_count == 0) return luaL_error(L, "chord needs at least one key");
		action_idx = i;
	}

	read_action(L, action_idx, bind);
	if (lua_isstring(L, action_idx + 1)) bind->description = strdup(lua_tostring(L, action_idx + 1));
	cfg(L)->keybind_count++;
	return 0;
}

static oxwc_transform transform_from_name(const char *str) {
	if (!str) return OXWC_TRANSFORM_NORMAL;
	if (strcmp(str, "90") == 0) return OXWC_TRANSFORM_90;
	if (strcmp(str, "180") == 0) return OXWC_TRANSFORM_180;
	if (strcmp(str, "270") == 0) return OXWC_TRANSFORM_270;
	if (strcmp(str, "flipped") == 0) return OXWC_TRANSFORM_FLIPPED;
	if (strcmp(str, "flipped-90") == 0) return OXWC_TRANSFORM_FLIPPED_90;
	if (strcmp(str, "flipped-180") == 0) return OXWC_TRANSFORM_FLIPPED_180;
	if (strcmp(str, "flipped-270") == 0) return OXWC_TRANSFORM_FLIPPED_270;
	return OXWC_TRANSFORM_NORMAL;
}

static int l_output_set(lua_State *L) {
	const char *name = luaL_checkstring(L, 1);
	luaL_checktype(L, 2, LUA_TTABLE);
	oxwc_config *config = cfg(L);
	if (config->output_config_count >= OXWC_MAX_OUTPUT_CONFIGS) return luaL_error(L, "too many outputs");

	oxwc_output_config *oc = &config->output_configs[config->output_config_count++];
	memset(oc, 0, sizeof(*oc));
	oc->name = strdup(name);
	oc->scale = (float)opt_field_number(L, 2, "scale", 1.0);

	const char *mode = opt_field_string(L, 2, "mode");
	if (mode) {
		float refresh = 0;
		if (sscanf(mode, "%dx%d@%f", &oc->width, &oc->height, &refresh) >= 2) {
			oc->refresh = (int)(refresh * 1000);
			oc->mode_set = true;
		} else {
			return luaL_error(L, "bad mode '%s', expected WIDTHxHEIGHT[@HZ]", mode);
		}
	}

	lua_getfield(L, 2, "position");
	if (lua_istable(L, -1)) {
		oc->x = (int)opt_field_number(L, -1, "x", 0);
		oc->y = (int)opt_field_number(L, -1, "y", 0);
		oc->position_set = true;
	}
	lua_pop(L, 1);
	lua_getfield(L, 2, "x");
	if (lua_isnumber(L, -1)) {
		oc->x = (int)lua_tonumber(L, -1);
		oc->y = (int)opt_field_number(L, 2, "y", 0);
		oc->position_set = true;
	}
	lua_pop(L, 1);

	oc->transform = transform_from_name(opt_field_string(L, 2, "transform"));
	oc->off = opt_field_bool(L, 2, "off", false);
	return 0;
}

static int l_bar_set_font(lua_State *L) {
	set_string(&cfg(L)->bar.font, luaL_checkstring(L, 1));
	return 0;
}

static int l_bar_set_position(lua_State *L) {
	const char *pos = luaL_checkstring(L, 1);
	if (strcasecmp(pos, "top") != 0 && strcasecmp(pos, "bottom") != 0)
		return luaL_error(L, "bar position must be 'top' or 'bottom'");
	cfg(L)->bar.position_bottom = strcasecmp(pos, "bottom") == 0;
	return 0;
}

static int l_bar_set_height(lua_State *L) {
	cfg(L)->bar.height = (int)luaL_checkinteger(L, 1);
	return 0;
}

static int l_bar_set_hide_vacant_tags(lua_State *L) {
	cfg(L)->bar.hide_vacant_tags = lua_toboolean(L, 1);
	return 0;
}

static int bar_scheme(lua_State *L, oxwc_bar_scheme *scheme) {
	const char *fg = luaL_checkstring(L, 1);
	const char *bg = luaL_checkstring(L, 2);
	const char *ul = luaL_optstring(L, 3, bg);
	set_scheme(scheme, fg, bg, ul);
	return 0;
}

static int l_bar_set_scheme_normal(lua_State *L) { return bar_scheme(L, &cfg(L)->bar.scheme_normal); }
static int l_bar_set_scheme_selected(lua_State *L) { return bar_scheme(L, &cfg(L)->bar.scheme_selected); }
static int l_bar_set_scheme_occupied(lua_State *L) { return bar_scheme(L, &cfg(L)->bar.scheme_occupied); }
static int l_bar_set_scheme_urgent(lua_State *L) { return bar_scheme(L, &cfg(L)->bar.scheme_urgent); }

static int l_bar_set_blocks(lua_State *L) {
	luaL_checktype(L, 1, LUA_TTABLE);
	oxwc_bar_config *bar = &cfg(L)->bar;
	for (int i = 0; i < bar->block_count; i++) free_bar_block(&bar->blocks[i]);
	bar->block_count = 0;

	lua_Integer n = luaL_len(L, 1);
	for (lua_Integer i = 1; i <= n && bar->block_count < OXWC_MAX_BAR_BLOCKS; i++) {
		lua_geti(L, 1, i);
		if (!lua_istable(L, -1)) return luaL_error(L, "block %d is not an oxwc.bar.block", (int)i);
		const char *type = opt_field_string(L, -1, "__block");
		if (!type) return luaL_error(L, "block %d is not an oxwc.bar.block", (int)i);

		oxwc_bar_block *b = &bar->blocks[bar->block_count++];
		memset(b, 0, sizeof(*b));
		b->type = strdup(type);
		const char *format = opt_field_string(L, -1, "format");
		b->format = strdup(format ? format : "{}");
		b->interval = (int)opt_field_number(L, -1, "interval", strcmp(type, "datetime") == 0 ? 60 : 5);
		if (b->interval < 1) b->interval = 1;
		b->underline = opt_field_bool(L, -1, "underline", false);
		const char *s;
		if ((s = opt_field_string(L, -1, "color"))) b->color = strdup(s);

		const char *arg = NULL;
		if (strcmp(type, "static") == 0) arg = opt_field_string(L, -1, "text");
		else if (strcmp(type, "datetime") == 0) {
			arg = opt_field_string(L, -1, "date_format");
			if (!arg) arg = "%H:%M";
		} else if (strcmp(type, "shell") == 0) arg = opt_field_string(L, -1, "command");
		if (arg) b->arg = strdup(arg);

		if ((s = opt_field_string(L, -1, "charging"))) b->charging = strdup(s);
		if ((s = opt_field_string(L, -1, "discharging"))) b->discharging = strdup(s);
		if ((s = opt_field_string(L, -1, "full"))) b->full = strdup(s);
		if ((s = opt_field_string(L, -1, "battery_name"))) b->battery_name = strdup(s);

		lua_getfield(L, -1, "click");
		if (lua_isstring(L, -1)) b->click = strdup(lua_tostring(L, -1));
		else if (lua_istable(L, -1) && (s = opt_field_string(L, -1, "command"))) b->click = strdup(s);
		lua_pop(L, 1);

		lua_pop(L, 1);
	}
	return 0;
}

static int bar_block(lua_State *L, const char *type) {
	if (lua_isnoneornil(L, 1)) lua_newtable(L);
	else luaL_checktype(L, 1, LUA_TTABLE);
	lua_pushvalue(L, 1);
	lua_pushstring(L, type);
	lua_setfield(L, -2, "__block");
	return 1;
}

static int l_bar_block_static(lua_State *L) { return bar_block(L, "static"); }
static int l_bar_block_datetime(lua_State *L) { return bar_block(L, "datetime"); }
static int l_bar_block_ram(lua_State *L) { return bar_block(L, "ram"); }
static int l_bar_block_battery(lua_State *L) { return bar_block(L, "battery"); }
static int l_bar_block_cpu_temp(lua_State *L) { return bar_block(L, "cpu_temp"); }
static int l_bar_block_shell(lua_State *L) { return bar_block(L, "shell"); }

static const luaL_Reg oxwc_funcs[] = {
	{"spawn", l_spawn},
	{"spawn_terminal", l_spawn_terminal},
	{"quit", l_quit},
	{"reload", l_reload},
	{"restart", l_reload},
	{"toggle_bar", l_toggle_bar},
	{"toggle_gaps", l_toggle_gaps},
	{"show_keybinds", l_show_keybinds},
	{"set_master_factor", l_set_master_factor},
	{"inc_num_master", l_inc_num_master},
	{"set_terminal", l_set_terminal},
	{"set_modkey", l_set_modkey},
	{"set_tags", l_set_tags},
	{"set_layout", l_set_layout},
	{"set_tag_layout", l_set_tag_layout},
	{"set_layout_symbol", l_set_layout_symbol},
	{"set_floating_position", l_set_floating_position},
	{"set_tag_back_and_forth", l_set_tag_back_and_forth},
	{"set_warp_cursor", l_set_warp_cursor},
	{"set_warp_cursor_on_send", l_set_warp_cursor_on_send},
	{"set_focus_follows_mouse", l_set_focus_follows_mouse},
	{"set_xwayland_unscaled", l_set_xwayland_unscaled},
	{"set_repeat_rate", l_set_repeat_rate},
	{"set_cursor_theme", l_set_cursor_theme},
	{"autostart", l_autostart},
	{"set_startup", l_set_startup},
	{"set_attach_method", l_noop},
	{"auto_tile", l_noop},
	{"tiled_resize_mode", l_noop},
	{NULL, NULL},
};

static const luaL_Reg client_funcs[] = {
	{"kill", l_client_kill},
	{"toggle_fullscreen", l_client_toggle_fullscreen},
	{"toggle_floating", l_client_toggle_floating},
	{"focus_stack", l_client_focus_stack},
	{"move_stack", l_client_move_stack},
	{NULL, NULL},
};

static const luaL_Reg layout_funcs[] = {
	{"set", l_layout_set},
	{"cycle", l_layout_cycle},
	{"cycle_width", l_layout_cycle_width},
	{"maximize", l_layout_maximize},
	{"set_master_factor", l_layout_set_master_factor},
	{"set_num_master", l_layout_set_num_master},
	{NULL, NULL},
};

static const luaL_Reg tag_funcs[] = {
	{"view", l_tag_view},
	{"move_to", l_tag_move_to},
	{"toggle_view", l_tag_toggle_view},
	{"toggle", l_tag_toggle},
	{"view_next", l_tag_view_next},
	{"view_prev", l_tag_view_prev},
	{"view_next_nonempty", l_tag_view_next_nonempty},
	{"view_prev_nonempty", l_tag_view_prev_nonempty},
	{NULL, NULL},
};

static const luaL_Reg monitor_funcs[] = {
	{"focus", l_monitor_focus},
	{"tag", l_monitor_tag},
	{"warp_cursor", l_set_warp_cursor},
	{"warp_cursor_on_send", l_set_warp_cursor_on_send},
	{NULL, NULL},
};

static const luaL_Reg output_funcs[] = {
	{"set", l_output_set},
	{"power", l_output_power},
	{NULL, NULL},
};

static const luaL_Reg border_funcs[] = {
	{"set_width", l_border_set_width},
	{"set_focused_color", l_border_set_focused_color},
	{"set_unfocused_color", l_border_set_unfocused_color},
	{NULL, NULL},
};

static const luaL_Reg gaps_funcs[] = {
	{"set", l_gaps_set},
	{"set_inner", l_gaps_set_inner},
	{"set_outer", l_gaps_set_outer},
	{"set_smart", l_gaps_set_smart},
	{"set_enabled", l_gaps_set_enabled},
	{NULL, NULL},
};

static const luaL_Reg input_funcs[] = {
	{"keyboard", l_input_keyboard},
	{"touchpad", l_input_touchpad},
	{"mouse", l_input_mouse},
	{NULL, NULL},
};

static const luaL_Reg rule_funcs[] = {
	{"add", l_rule_add},
	{NULL, NULL},
};

static const luaL_Reg key_funcs[] = {
	{"bind", l_key_bind},
	{"chord", l_key_chord},
	{NULL, NULL},
};

static const luaL_Reg scroll_funcs[] = {
	{"set_default_width", l_noop},
	{"set_width_presets", l_noop},
	{"set_gesture_enabled", l_noop},
	{"set_gesture_fingers", l_noop},
	{"set_gesture_speed", l_noop},
	{"set_gesture_natural", l_noop},
	{"set_indicator", l_noop},
	{"set_indicator_width", l_noop},
	{NULL, NULL},
};

static const luaL_Reg bar_funcs[] = {
	{"set_font", l_bar_set_font},
	{"set_position", l_bar_set_position},
	{"set_height", l_bar_set_height},
	{"set_hide_vacant_tags", l_bar_set_hide_vacant_tags},
	{"set_scheme_normal", l_bar_set_scheme_normal},
	{"set_scheme_selected", l_bar_set_scheme_selected},
	{"set_scheme_occupied", l_bar_set_scheme_occupied},
	{"set_scheme_urgent", l_bar_set_scheme_urgent},
	{"set_blocks", l_bar_set_blocks},
	{NULL, NULL},
};

static const luaL_Reg bar_block_funcs[] = {
	{"static", l_bar_block_static},
	{"datetime", l_bar_block_datetime},
	{"ram", l_bar_block_ram},
	{"battery", l_bar_block_battery},
	{"cpu_temp", l_bar_block_cpu_temp},
	{"shell", l_bar_block_shell},
	{NULL, NULL},
};

static void register_module(lua_State *L, const char *name, const luaL_Reg *funcs) {
	lua_newtable(L);
	luaL_setfuncs(L, funcs, 0);
	lua_setfield(L, -2, name);
}

static void register_api(lua_State *L) {
	luaL_newlib(L, oxwc_funcs);
	register_module(L, "client", client_funcs);
	register_module(L, "layout", layout_funcs);
	register_module(L, "tag", tag_funcs);
	register_module(L, "monitor", monitor_funcs);
	register_module(L, "output", output_funcs);
	register_module(L, "border", border_funcs);
	register_module(L, "gaps", gaps_funcs);
	register_module(L, "input", input_funcs);
	register_module(L, "rule", rule_funcs);
	register_module(L, "key", key_funcs);
	register_module(L, "scroll", scroll_funcs);
	luaL_newlib(L, bar_funcs);
	register_module(L, "block", bar_block_funcs);
	lua_setfield(L, -2, "bar");
	lua_setglobal(L, "oxwc");
}

static void add_package_path(lua_State *L, const char *dir) {
	lua_getglobal(L, "package");
	lua_getfield(L, -1, "path");
	const char *old = lua_tostring(L, -1);
	lua_pushfstring(L, "%s/?.lua;%s/lib/?.lua;%s/?/init.lua;%s", dir, dir, dir, old ? old : "");
	lua_setfield(L, -3, "path");
	lua_pop(L, 2);
}

/**
 * runs the config into a scratch config, only swaps it in if the script didn't error
 */
static bool config_load_lua(oxwc_server *server) {
	oxwc_config *fresh = calloc(1, sizeof(oxwc_config));
	if (!fresh) return false;
	config_set_defaults(fresh);

	lua_State *L = luaL_newstate();
	if (!L) {
		config_free_strings(fresh);
		free(fresh);
		return false;
	}
	luaL_openlibs(L);
	add_package_path(L, server->config_dir);
	lua_pushlightuserdata(L, fresh);
	lua_setfield(L, LUA_REGISTRYINDEX, REGISTRY_CONFIG);
	lua_pushlightuserdata(L, server);
	lua_setfield(L, LUA_REGISTRYINDEX, REGISTRY_SERVER);
	register_api(L);

	if (luaL_dofile(L, server->config_path) != LUA_OK) {
		const char *err = lua_tostring(L, -1);
		fprintf(stderr, "oxwc: config error: %s\n", err ? err : "unknown error");
		server_notify(server, "oxwc config error", err ? err : "unknown error");
		lua_close(L);
		config_free_strings(fresh);
		free(fresh);
		return false;
	}

	config_free_strings(&server->config);
	if (server->lua) lua_close(server->lua);
	server->config = *fresh;
	free(fresh);
	server->lua = L;
	lua_pushlightuserdata(L, &server->config);
	lua_setfield(L, LUA_REGISTRYINDEX, REGISTRY_CONFIG);

	fprintf(stderr, "oxwc: loaded config (gaps=%d/%d, border=%d, keybinds=%d, outputs=%d, tags=%d)\n",
		server->config.gap_inner, server->config.gap_outer, server->config.border_width,
		server->config.keybind_count, server->config.output_config_count, server->config.tag_count);
	return true;
}

bool config_call_lua(oxwc_server *server, int ref) {
	lua_State *L = server->lua;
	if (!L) return false;
	lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
	if (!lua_isfunction(L, -1)) {
		lua_pop(L, 1);
		return false;
	}
	if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
		const char *err = lua_tostring(L, -1);
		fprintf(stderr, "oxwc: keybind error: %s\n", err ? err : "unknown error");
		server_notify(server, "oxwc keybind error", err ? err : "unknown error");
		lua_pop(L, 1);
		return false;
	}
	return true;
}

static int on_reload_timer(void *data) {
	oxwc_server *server = data;
	fprintf(stderr, "oxwc: config file changed, reloading\n");
	if (config_reload(server)) {
		server_apply_config(server);
	}
	return 0;
}

static int on_config_change(int fd, uint32_t mask, void *data) {
	oxwc_server *server = data;

	char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t len = read(fd, buf, sizeof(buf));
	if (len <= 0) return 0;

	bool changed = false;
	for (char *ptr = buf; ptr < buf + len;) {
		struct inotify_event *event = (struct inotify_event *)ptr;
		if (event->len > 0) {
			size_t n = strlen(event->name);
			bool lua = n > 4 && strcmp(event->name + n - 4, ".lua") == 0;
			if (lua && event->name[0] != '.') changed = true;
		}
		ptr += sizeof(struct inotify_event) + event->len;
	}

	if (changed && server->config_reload_timer) {
		wl_event_source_timer_update(server->config_reload_timer, CONFIG_RELOAD_DEBOUNCE_MS);
	}
	return 0;
}

static char *get_default_config_path(void) {
	const char *home = getenv("HOME");
	if (!home) return NULL;

	char *path = NULL;
	if (asprintf(&path, "%s/.config/oxwc/config.lua", home) < 0)
		return NULL;
	return path;
}

static bool write_file(const char *path, const char *content) {
	FILE *f = fopen(path, "w");
	if (!f) return false;
	fputs(content, f);
	fclose(f);
	return true;
}

/**
 * writes config.lua if missing, always refreshes lib/oxwc.lua and .luarc.json
 * for the lua lsp
 */
static void install_templates(const char *dir, const char *config_path) {
	char path[4096];
	mkdir(dir, 0755);
	snprintf(path, sizeof(path), "%s/lib", dir);
	mkdir(path, 0755);

	if (access(config_path, F_OK) != 0) {
		if (write_file(config_path, config_template))
			fprintf(stderr, "oxwc: wrote default config to %s\n", config_path);
	}
	snprintf(path, sizeof(path), "%s/lib/oxwc.lua", dir);
	write_file(path, api_template);
	snprintf(path, sizeof(path), "%s/.luarc.json", dir);
	if (access(path, F_OK) != 0) write_file(path, luarc_template);
}

bool config_init(oxwc_server *server, const char *path) {
	config_set_defaults(&server->config);
	server->lua = NULL;
	server->inotify_fd = -1;
	server->inotify_wd = -1;
	server->config_event_source = NULL;
	server->config_reload_timer = NULL;

	bool default_path = path == NULL;
	server->config_path = path ? strdup(path) : get_default_config_path();
	if (!server->config_path) {
		fprintf(stderr, "oxwc: could not determine config path\n");
		return false;
	}

	char *dir_copy = strdup(server->config_path);
	char *base_copy = strdup(server->config_path);
	server->config_dir = strdup(dirname(dir_copy));
	server->config_basename = strdup(basename(base_copy));
	free(dir_copy);
	free(base_copy);

	if (default_path) install_templates(server->config_dir, server->config_path);

	if (access(server->config_path, R_OK) == 0) {
		if (!config_load_lua(server)) {
			fprintf(stderr, "oxwc: failed to load config, using defaults\n");
		}
	} else {
		fprintf(stderr, "oxwc: config file not found: %s, using defaults\n", server->config_path);
	}

	server->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (server->inotify_fd < 0) {
		fprintf(stderr, "oxwc: inotify_init failed, hot reload disabled\n");
		return true;
	}

	server->inotify_wd = inotify_add_watch(server->inotify_fd, server->config_dir,
	                                       IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
	if (server->inotify_wd < 0) {
		fprintf(stderr, "oxwc: inotify_add_watch failed, hot reload disabled\n");
		close(server->inotify_fd);
		server->inotify_fd = -1;
		return true;
	}

	struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
	server->config_event_source = wl_event_loop_add_fd(loop, server->inotify_fd,
	                                                   WL_EVENT_READABLE, on_config_change, server);
	server->config_reload_timer = wl_event_loop_add_timer(loop, on_reload_timer, server);

	return true;
}

void config_cleanup(oxwc_server *server) {
	if (server->config_reload_timer) {
		wl_event_source_remove(server->config_reload_timer);
		server->config_reload_timer = NULL;
	}
	if (server->config_event_source) {
		wl_event_source_remove(server->config_event_source);
		server->config_event_source = NULL;
	}
	if (server->inotify_wd >= 0) {
		inotify_rm_watch(server->inotify_fd, server->inotify_wd);
		server->inotify_wd = -1;
	}
	if (server->inotify_fd >= 0) {
		close(server->inotify_fd);
		server->inotify_fd = -1;
	}
	config_free_strings(&server->config);
	if (server->lua) {
		lua_close(server->lua);
		server->lua = NULL;
	}
	free(server->config_path);
	free(server->config_dir);
	free(server->config_basename);
	server->config_path = NULL;
	server->config_dir = NULL;
	server->config_basename = NULL;
}

bool config_reload(oxwc_server *server) {
	if (!server->config_path) return false;
	return config_load_lua(server);
}
