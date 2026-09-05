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
#define REGISTRY_CONFIG "oxwc.config"
#define REGISTRY_SERVER "oxwc.server"

static void set_string(char **dst, const char *value) {
	free(*dst);
	*dst = value ? strdup(value) : NULL;
}

static void config_set_defaults(oxwc_config *config) {
	memset(config, 0, sizeof(*config));
	config->gap_inner = 5;
	config->gap_outer = 5;
	config->smart_gaps = false;
	config->gaps_enabled = true;
	config->border_width = 2;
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
	config->master_factor = 0.55f;
	config->num_master = 1;
	config->floating_position = OXWC_FLOAT_CENTER;
	config->tap_to_click = true;
	config->natural_scroll = false;
	config->warp_cursor = true;
	config->warp_cursor_on_send = true;
}

static void config_free_strings(oxwc_config *config) {
	for (int i = 0; i < config->window_rule_count; i++) {
		free(config->window_rules[i].app_id);
		free(config->window_rules[i].title);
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
	free(config->cursor_theme);
	memset(config, 0, sizeof(*config));
}

static oxwc_config *cfg(lua_State *L) {
	lua_getfield(L, LUA_REGISTRYINDEX, REGISTRY_CONFIG);
	oxwc_config *config = lua_touserdata(L, -1);
	lua_pop(L, 1);
	return config;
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

static int l_set_terminal(lua_State *L) {
	set_string(&cfg(L)->terminal, luaL_checkstring(L, 1));
	return 0;
}

static int l_set_modkey(lua_State *L) {
	return 0;
}

static int l_noop(lua_State *L) {
	return 0;
}

static const luaL_Reg oxwc_funcs[] = {
	{"spawn", l_spawn},
	{"spawn_terminal", l_spawn_terminal},
	{"quit", l_quit},
	{"set_terminal", l_set_terminal},
	{"set_modkey", l_set_modkey},
	{"set_attach_method", l_noop},
	{"auto_tile", l_noop},
	{"tiled_resize_mode", l_noop},
	{NULL, NULL},
};

static void register_module(lua_State *L, const char *name, const luaL_Reg *funcs) {
	lua_newtable(L);
	luaL_setfuncs(L, funcs, 0);
	lua_setfield(L, -2, name);
}

static void register_api(lua_State *L) {
	luaL_newlib(L, oxwc_funcs);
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
		lua_pop(L, 1);
		return false;
	}
	return true;
}

static char *get_default_config_path(void) {
	const char *home = getenv("HOME");
	if (!home) return NULL;

	char *path = NULL;
	if (asprintf(&path, "%s/.config/oxwc/config.lua", home) < 0)
		return NULL;
	return path;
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
