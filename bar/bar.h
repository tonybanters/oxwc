#ifndef OXWC_BAR_H
#define OXWC_BAR_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include <wayland-client.h>

#define BAR_MAX_BLOCKS 16
#define BAR_MAX_KEYBINDS 256

typedef struct {
	float fg[3];
	float bg[3];
	float underline[3];
} bar_scheme;

typedef enum {
	BLOCK_STATIC,
	BLOCK_DATETIME,
	BLOCK_RAM,
	BLOCK_BATTERY,
	BLOCK_CPU_TEMP,
	BLOCK_SHELL,
} bar_block_type;

typedef struct {
	bar_block_type type;
	char *format;
	char *arg;
	char *charging;
	char *discharging;
	char *full;
	char *battery_name;
	char *click;
	int interval;
	float color[3];
	bool underline;
	char text[512];
	time_t next_update;
	int x;
	int width;
} bar_block;

typedef struct {
	char *font;
	bool position_bottom;
	int height;
	bool hide_vacant_tags;
	bar_scheme scheme_normal;
	bar_scheme scheme_selected;
	bar_scheme scheme_occupied;
	bar_scheme scheme_urgent;
	bar_block blocks[BAR_MAX_BLOCKS];
	int block_count;
} bar_config;

typedef struct {
	char keys[128];
	char action[64];
	char arg[128];
	char desc[128];
} bar_keybind;

void bar_config_defaults(bar_config *config);
void bar_config_free(bar_config *config);
bool bar_config_fetch(bar_config *config);
int bar_ipc_connect(void);

void bar_blocks_update(bar_config *config, time_t now, bool force);
int bar_blocks_ms_until_due(bar_config *config, time_t now);

#endif
