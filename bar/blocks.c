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

static bool read_first_line(const char *path, char *buf, size_t len) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	bool ok = fgets(buf, (int)len, f) != NULL;
	fclose(f);
	if (!ok) return false;
	buf[strcspn(buf, "\n")] = '\0';
	return true;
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

static void update_shell(bar_block *b) {
	char buf[256] = "";
	if (b->arg) {
		FILE *p = popen(b->arg, "r");
		if (p) {
			if (!fgets(buf, sizeof(buf), p)) buf[0] = '\0';
			pclose(p);
			buf[strcspn(buf, "\n")] = '\0';
		}
	}
	const char *keys[] = { "", NULL };
	const char *values[] = { buf };
	format_replace(b->format, b->text, sizeof(b->text), keys, values);
}

static void update_ram(bar_block *b) {
	long total_kb = 0, avail_kb = 0;
	FILE *f = fopen("/proc/meminfo", "r");
	if (f) {
		char line[128];
		while (fgets(line, sizeof(line), f)) {
			if (sscanf(line, "MemTotal: %ld kB", &total_kb) == 1) continue;
			if (sscanf(line, "MemAvailable: %ld kB", &avail_kb) == 1) continue;
		}
		fclose(f);
	}
	double total_gb = total_kb / 1048576.0;
	double used_gb = (total_kb - avail_kb) / 1048576.0;
	int percent = total_kb > 0 ? (int)((total_kb - avail_kb) * 100 / total_kb) : 0;

	char used[32], total[32], pct[16], bare[64];
	snprintf(used, sizeof(used), "%.1f", used_gb);
	snprintf(total, sizeof(total), "%.1f", total_gb);
	snprintf(pct, sizeof(pct), "%d", percent);
	snprintf(bare, sizeof(bare), "%.1f/%.1f GB", used_gb, total_gb);
	const char *keys[] = { "", "used", "total", "percent", NULL };
	const char *values[] = { bare, used, total, pct };
	format_replace(b->format, b->text, sizeof(b->text), keys, values);
}

static bool find_battery(bar_block *b, char *dir, size_t len) {
	if (b->battery_name) {
		snprintf(dir, len, "/sys/class/power_supply/%.200s", b->battery_name);
		return true;
	}
	DIR *d = opendir("/sys/class/power_supply");
	if (!d) return false;
	struct dirent *e;
	bool found = false;
	while ((e = readdir(d))) {
		if (strncmp(e->d_name, "BAT", 3) == 0) {
			snprintf(dir, len, "/sys/class/power_supply/%.200s", e->d_name);
			found = true;
			break;
		}
	}
	closedir(d);
	return found;
}

static void update_battery(bar_block *b) {
	char dir[256];
	if (!find_battery(b, dir, sizeof(dir))) {
		snprintf(b->text, sizeof(b->text), "%s", "");
		return;
	}

	char path[768], cap[16] = "0", status[32] = "Unknown";
	snprintf(path, sizeof(path), "%s/capacity", dir);
	read_first_line(path, cap, sizeof(cap));
	snprintf(path, sizeof(path), "%s/status", dir);
	read_first_line(path, status, sizeof(status));

	const char *fmt = b->format;
	if (strcmp(status, "Charging") == 0) {
		if (b->charging) fmt = b->charging;
	} else if (strcmp(status, "Full") == 0 || strcmp(status, "Not charging") == 0) {
		if (b->full) fmt = b->full;
	} else if (b->discharging) {
		fmt = b->discharging;
	}

	const char *keys[] = { "", "percent", "status", NULL };
	const char *values[] = { cap, cap, status };
	format_replace(fmt, b->text, sizeof(b->text), keys, values);
}

static void update_cpu_temp(bar_block *b) {
	char buf[32] = "0";
	const char *path = b->arg ? b->arg : "/sys/class/thermal/thermal_zone0/temp";
	read_first_line(path, buf, sizeof(buf));
	int milli = atoi(buf);
	char temp[16], bare[32];
	snprintf(temp, sizeof(temp), "%d", milli / 1000);
	snprintf(bare, sizeof(bare), "%d°C", milli / 1000);
	const char *keys[] = { "", "temp", NULL };
	const char *values[] = { bare, temp };
	format_replace(b->format, b->text, sizeof(b->text), keys, values);
}

void bar_blocks_update(bar_config *config, time_t now, bool force) {
	for (int i = 0; i < config->block_count; i++) {
		bar_block *b = &config->blocks[i];
		if (!force && b->next_update > now) continue;
		switch (b->type) {
		case BLOCK_STATIC: update_static(b); break;
		case BLOCK_DATETIME: update_datetime(b, now); break;
		case BLOCK_RAM: update_ram(b); break;
		case BLOCK_BATTERY: update_battery(b); break;
		case BLOCK_CPU_TEMP: update_cpu_temp(b); break;
		case BLOCK_SHELL: update_shell(b); break;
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
