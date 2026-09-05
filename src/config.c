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
