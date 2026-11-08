#define _GNU_SOURCE
#include "bar.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

static void set_color(float *out, const char *str) {
	if (!str || str[0] != '#' || strlen(str) != 7) return;
	unsigned int r, g, b;
	if (sscanf(str + 1, "%02x%02x%02x", &r, &g, &b) != 3) return;
	out[0] = r / 255.0f;
	out[1] = g / 255.0f;
	out[2] = b / 255.0f;
}

static void set_scheme(
        bar_scheme *s,
        const char *fg,
        const char *bg,
        const char *ul
    ) {
	set_color(s->fg, fg);
	set_color(s->bg, bg);
	set_color(s->underline, ul);
}

void bar_config_defaults(bar_config *config) {
	memset(config, 0, sizeof(*config));
	config->font = strdup("monospace:style=Bold:size=10");
	config->height = 30;
	set_scheme(&config->scheme_normal, "#c0cbf5", "#1a1b26", "#1a1b26");
	set_scheme(&config->scheme_selected, "#1a1b26", "#7aa2f7", "#7aa2f7");
	set_scheme(&config->scheme_occupied, "#c0cbf5", "#414565", "#414565");
	set_scheme(&config->scheme_urgent, "#1a1b26", "#f7768e", "#f7768e");

	bar_block *b = &config->blocks[config->block_count++];
	b->type = BLOCK_DATETIME;
	b->format = strdup("{}");
	b->arg = strdup("%a %b %d  %H:%M");
	b->interval = 60;
	set_color(b->color, "#c0cbf5");
}

static void free_block(bar_block *b) {
	free(b->format);
	free(b->arg);
	free(b->charging);
	free(b->discharging);
	free(b->full);
	free(b->battery_name);
	free(b->click);
}

void bar_config_free(bar_config *config) {
	free(config->font);
	for (int i = 0; i < config->block_count; i++) free_block(&config->blocks[i]);
	memset(config, 0, sizeof(*config));
}

int bar_ipc_connect(void) {
	const char *path = getenv("OXWC_SOCKET");
	char buf[108];
	if (!path) {
		const char *runtime = getenv("XDG_RUNTIME_DIR");
		const char *display = getenv("WAYLAND_DISPLAY");
		if (!runtime || !display) return -1;
		snprintf(buf, sizeof(buf), "%s/oxwc-%s.sock", runtime, display);
		path = buf;
	}

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static bool parse_block_type(const char *s, bar_block_type *out) {
	if (!s) return false;
	if (strcasecmp(s, "static") == 0) { *out = BLOCK_STATIC; return true; }
	if (strcasecmp(s, "datetime") == 0) { *out = BLOCK_DATETIME; return true; }
	if (strcasecmp(s, "ram") == 0) { *out = BLOCK_RAM; return true; }
	if (strcasecmp(s, "battery") == 0) { *out = BLOCK_BATTERY; return true; }
	if (strcasecmp(s, "cpu_temp") == 0 || strcasecmp(s, "cpu-temp") == 0) { *out = BLOCK_CPU_TEMP; return true; }
	if (strcasecmp(s, "shell") == 0) { *out = BLOCK_SHELL; return true; }
	return false;
}

static char *dup_or_null(const char *s) {
	return s && *s ? strdup(s) : NULL;
}

static void parse_block(bar_config *config, char *rest, bool *blocks_reset) {
	if (!*blocks_reset) {
		for (int i = 0; i < config->block_count; i++) free_block(&config->blocks[i]);
		config->block_count = 0;
		*blocks_reset = true;
	}
	if (config->block_count >= BAR_MAX_BLOCKS) return;

	char *fields[11] = {0};
	for (int i = 0; i < 11 && rest; i++) fields[i] = strsep(&rest, "\t");

	bar_block_type type;
	if (!parse_block_type(fields[0], &type)) return;

	bar_block *b = &config->blocks[config->block_count];
	memset(b, 0, sizeof(*b));
	b->type = type;
	b->format = strdup(fields[1] && *fields[1] ? fields[1] : "{}");
	b->arg = dup_or_null(fields[2]);
	b->interval = fields[3] ? atoi(fields[3]) : 5;
	if (b->interval < 1) b->interval = 1;
	memcpy(b->color, config->scheme_normal.fg, sizeof(b->color));
	set_color(b->color, fields[4]);
	b->underline = fields[5] && atoi(fields[5]) != 0;
	b->charging = dup_or_null(fields[6]);
	b->discharging = dup_or_null(fields[7]);
	b->full = dup_or_null(fields[8]);
	b->battery_name = dup_or_null(fields[9]);
	b->click = dup_or_null(fields[10]);
	config->block_count++;
}

/**
 * sends "bar" over ipc and reads "bar\tkey\t..." lines until "end"
 * false if the compositor could not be reached
 */
bool bar_config_fetch(bar_config *config) {
	int fd = bar_ipc_connect();
	if (fd < 0) return false;
	if (write(fd, "bar\n", 4) < 0) {
		close(fd);
		return false;
	}
	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return false;
	}

	bool blocks_reset = false;
	char line[2048];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = '\0';
		if (strcmp(line, "end") == 0) break;
		if (strncmp(line, "bar\t", 4) != 0) continue;

		char *rest = line + 4;
		char *key = strsep(&rest, "\t");
		if (!key || !rest) continue;

		if (strcmp(key, "font") == 0 && *rest) {
			free(config->font);
			config->font = strdup(rest);
		} else if (strcmp(key, "position") == 0) {
			config->position_bottom = strcasecmp(rest, "bottom") == 0;
		} else if (strcmp(key, "height") == 0) {
			config->height = atoi(rest);
			if (config->height < 10) config->height = 10;
		} else if (strcmp(key, "hide_vacant") == 0) {
			config->hide_vacant_tags = atoi(rest) != 0;
		} else if (strcmp(key, "scheme") == 0) {
			char *name = strsep(&rest, "\t");
			char *fg = rest ? strsep(&rest, "\t") : NULL;
			char *bg = rest ? strsep(&rest, "\t") : NULL;
			char *ul = rest ? strsep(&rest, "\t") : NULL;
			bar_scheme *s = NULL;
			if (name && strcmp(name, "normal") == 0) s = &config->scheme_normal;
			else if (name && strcmp(name, "selected") == 0) s = &config->scheme_selected;
			else if (name && strcmp(name, "occupied") == 0) s = &config->scheme_occupied;
			else if (name && strcmp(name, "urgent") == 0) s = &config->scheme_urgent;
			if (s) set_scheme(s, fg, bg, ul);
		} else if (strcmp(key, "block") == 0) {
			parse_block(config, rest, &blocks_reset);
		}
	}
	fclose(f);
	return true;
}
