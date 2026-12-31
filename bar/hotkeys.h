#ifndef OXWC_HOTKEYS_H
#define OXWC_HOTKEYS_H

#include "bar.h"
#include <pango/pangocairo.h>

typedef struct {
	char keys[256];
	char label[256];
	int group;
	int badge_width;
} hotkey;

typedef struct {
	hotkey bindings[BAR_MAX_KEYBINDS];
	int count;
	char query[128];
	int page, pages;
	int x, y, width, height;
} hotkeys;

void hotkeys_add(hotkeys *list, const char *keys, const char *action, const char *arg, const char *desc);
void hotkeys_draw(hotkeys *list, const bar_config *cfg, cairo_t *cr, PangoLayout *layout, int width, int height);

#endif
