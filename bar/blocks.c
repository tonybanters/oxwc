#define _GNU_SOURCE
#include "bar.h"
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/**
 * expands {} and {name} placeholders. keys is NULL terminated, "" is the bare {}
 */
static void format_replace(
        const char *format,
        char *out,
        size_t out_len,
        const char **keys,
        const char **values
    ) {
	size_t o = 0;
	for (const char *p = format; *p && o + 1 < out_len;) {
		if (*p != '{') {
			out[o++] = *p++;
			continue;
		}
		const char *end = strchr(p, '}');
		if (!end) {
			out[o++] = *p++;
			continue;
		}
		size_t name_len = (size_t)(end - p - 1);
		const char *value = NULL;
		for (int i = 0; keys[i]; i++) {
			if (strlen(keys[i]) == name_len && strncmp(keys[i], p + 1, name_len) == 0) {
				value = values[i];
				break;
			}
		}
		if (!value) {
			out[o++] = *p++;
			continue;
		}
		size_t vlen = strlen(value);
		if (o + vlen >= out_len) vlen = out_len - o - 1;
		memcpy(out + o, value, vlen);
		o += vlen;
		p = end + 1;
	}
	out[o] = '\0';
}

static void update_datetime(bar_block *b, time_t now) {
	struct tm tm_now;
	localtime_r(&now, &tm_now);
	char buf[128];
	strftime(buf, sizeof(buf), b->arg ? b->arg : "%H:%M", &tm_now);
	const char *keys[] = { "", NULL };
	const char *values[] = { buf };
	format_replace(b->format, b->text, sizeof(b->text), keys, values);
}

static void update_static(bar_block *b) {
	const char *keys[] = { "", NULL };
	const char *values[] = { b->arg ? b->arg : "" };
	format_replace(b->format, b->text, sizeof(b->text), keys, values);
}

void bar_blocks_update(bar_config *config, time_t now, bool force) {
	for (int i = 0; i < config->block_count; i++) {
		bar_block *b = &config->blocks[i];
		if (!force && b->next_update > now) continue;
		switch (b->type) {
		case BLOCK_STATIC: update_static(b); break;
		case BLOCK_DATETIME: update_datetime(b, now); break;
		}
		if (b->type == BLOCK_DATETIME && b->interval >= 60) {
			b->next_update = now + (b->interval - now % b->interval);
		} else {
			b->next_update = now + b->interval;
		}
	}
}

int bar_blocks_ms_until_due(bar_config *config, time_t now) {
	long best = 3600;
	for (int i = 0; i < config->block_count; i++) {
		long d = config->blocks[i].next_update - now;
		if (d < best) best = d;
	}
	if (best < 0) best = 0;
	return (int)(best * 1000) + 50;
}
