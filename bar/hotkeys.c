#include "hotkeys.h"
#include <string.h>
#include <xkbcommon/xkbcommon.h>

enum { APPS, SYSTEM, OTHER, WINDOWS, MONITORS, LAYOUT, TAGS, GROUP_COUNT };

static const struct {
	const char *name;
	float accent[3];
} groups[GROUP_COUNT] = {
	[APPS]     = { "Apps & launchers", { .62, .81, .42 } },
	[SYSTEM]   = { "oxwc",             { .96, .46, .56 } },
	[OTHER]    = { "Other",            { .68, .56, .90 } },
	[WINDOWS]  = { "Windows",          { .48, .64, .97 } },
	[MONITORS] = { "Monitors",         { .45, .85, .79 } },
	[LAYOUT]   = { "Layout",           { .88, .69, .41 } },
	[TAGS]     = { "Tags",             { .73, .60, .97 } },
};

static int action_group(const char *action) {
	if (strstr(action, "tag") || strstr(action, "nonempty")) return TAGS;
	if (strstr(action, "monitor") || !strcmp(action, "output-power")) return MONITORS;
	if (strstr(action, "layout") || strstr(action, "master") || !strcmp(action, "toggle-gaps") ||
	    !strcmp(action, "toggle-width") || !strcmp(action, "maximize")) return LAYOUT;
	if (g_str_has_prefix(action, "spawn")) return APPS;
	if (g_str_has_prefix(action, "focus-") || g_str_has_prefix(action, "move-") ||
	    !strcmp(action, "kill") || !strcmp(action, "toggle-fullscreen") ||
	    !strcmp(action, "toggle-floating")) return WINDOWS;
	if (!strcmp(action, "lua")) return OTHER;
	return SYSTEM;
}

// IPC separates modifiers with '+' and successive keys in a chord with spaces.
static void format_keys(char *out, size_t size, const char *keys) {
	while (*keys) {
		size_t n = strcspn(keys, "+ ");
		char name[64];
		g_strlcpy(name, keys, MIN(n + 1, sizeof(name)));
		xkb_keysym_t sym = xkb_keysym_from_name(name, XKB_KEYSYM_NO_FLAGS);
		uint32_t c = xkb_keysym_to_utf32(sym);
		if (c > ' ' && c < 127 && c != '+') {
			name[0] = c;
			name[1] = '\0';
		}
		name[0] = g_ascii_toupper(name[0]);
		g_strlcat(out, g_str_has_prefix(name, "XF86") ? name + 4 : name, size);
		keys += n;
		if (*keys) {
			g_strlcat(out, *keys == '+' ? "+" : " ", size);
			keys++;
		}
	}
}

void hotkeys_add(hotkeys *list, const char *keys, const char *action, const char *arg, const char *desc) {
	if (list->count >= BAR_MAX_KEYBINDS || !*keys) return;
	hotkey *kb = &list->bindings[list->count];
	*kb = (hotkey){ .group = action_group(action) };
	format_keys(kb->keys, sizeof(kb->keys), keys);
	if (*desc) g_strlcpy(kb->label, desc, sizeof(kb->label));
	else g_snprintf(kb->label, sizeof(kb->label), "%s%s%s", action, *arg ? " " : "", arg);

	// Fold consecutive tag digits with identical modifiers and descriptions.
	size_t len = strlen(kb->keys);
	if (kb->group == TAGS && *desc && len && g_ascii_isdigit(kb->keys[len - 1]) &&
	    (len == 1 || kb->keys[len - 2] == '+') && !strchr(kb->keys, ' ') && len + 2 < sizeof(kb->keys)) {
		for (int i = 0; i < list->count; i++) {
			hotkey *prev = &list->bindings[i];
			if (prev->group != TAGS || strcmp(prev->label, desc) ||
			    strncmp(prev->keys, kb->keys, len - 1)) continue;
			size_t last = strlen(prev->keys);
			if (last != len && (last != len + 2 || prev->keys[len] != '-')) continue;
			if (prev->keys[last - 1] + 1 != kb->keys[len - 1]) continue;
			prev->keys[len] = '-';
			prev->keys[len + 1] = kb->keys[len - 1];
			prev->keys[len + 2] = '\0';
			return;
		}
	}
	list->count++;
}

static bool matches(const char *text, const char *query) {
	if (!*query) return true;
	char *folded = g_utf8_casefold(text, -1);
	bool found = strstr(folded, query) != NULL;
	g_free(folded);
	return found;
}

static bool matches_keys(const hotkey *kb, const char *query) {
	if (matches(kb->keys, query)) return true;
	// Searching for a digit in the middle of a range should still find it.
	const char *dash = strrchr(kb->keys, '-');
	if (kb->group != TAGS || !dash || dash == kb->keys || !g_ascii_isdigit(dash[-1]) ||
	    !g_ascii_isdigit(dash[1]) || dash[2]) return false;
	char keys[sizeof(kb->keys)];
	size_t len = dash - kb->keys;
	g_strlcpy(keys, kb->keys, len + 1);
	for (char digit = dash[-1] + 1; digit <= dash[1]; digit++) {
		keys[len - 1] = digit;
		if (matches(keys, query)) return true;
	}
	return false;
}

typedef struct {
	int group, col, row;
	const hotkey *binding; // NULL for a heading
} line;

// Keep a group together when it fits a column. Repeat its heading on overflow.
static int arrange(const hotkeys *list, const char *query, int rows, line *lines) {
	int n = 0, col = 0, row = 0;
	for (int g = 0; g < GROUP_COUNT; g++) {
		const hotkey *shown[BAR_MAX_KEYBINDS];
		int count = 0;
		bool all = matches(groups[g].name, query);
		for (int i = 0; i < list->count; i++) {
			const hotkey *kb = &list->bindings[i];
			if (kb->group != g) continue;
			if (all || matches_keys(kb, query) || matches(kb->label, query)) shown[count++] = kb;
		}
		if (!count) continue;
		if (row && row + count + 1 > rows) {
			col++;
			row = 0;
		}
		for (int i = 0; i < count; i++) {
			if (row == rows) {
				col++;
				row = 0;
			}
			if (!row || !i) lines[n++] = (line){ g, col, row++, NULL };
			lines[n++] = (line){ g, col, row++, shown[i] };
		}
	}
	return n;
}

static void fill(cairo_t *cr, const float *color, double alpha, int x, int y, int w, int h) {
	cairo_set_source_rgba(cr, color[0], color[1], color[2], alpha);
	cairo_rectangle(cr, x, y, w, h);
	cairo_fill(cr);
}

static int measure(PangoLayout *layout, const char *s) {
	int w;
	pango_layout_set_width(layout, -1);
	pango_layout_set_text(layout, s, -1);
	pango_layout_get_pixel_size(layout, &w, NULL);
	return w;
}

static void text(cairo_t *cr, PangoLayout *layout, const float *fg, const char *s,
                 int x, int y, int w, int h) {
	if (w <= 0) return;
	pango_layout_set_width(layout, w * PANGO_SCALE);
	pango_layout_set_text(layout, s, -1);
	int height;
	pango_layout_get_pixel_size(layout, NULL, &height);
	cairo_set_source_rgb(cr, fg[0], fg[1], fg[2]);
	cairo_move_to(cr, x, y + (h - height) / 2);
	pango_cairo_show_layout(cr, layout);
}

// Passing NULL for cr measures the same badges used for drawing.
static int badges(cairo_t *cr, PangoLayout *layout, const hotkey *kb, const float *fg,
                  int x, int y, int width, int h) {
	int offset = 0;
	char keys[sizeof(kb->keys)];
	g_strlcpy(keys, kb->keys, sizeof(keys));
	char *part = keys;
	while (*part) {
		char *end = part + strcspn(part, "+ ");
		char sep = *end;
		*end = '\0';
		int w = measure(layout, part) + 10;
		if (cr) {
			w = MIN(w, width - offset);
			if (w <= 0) break;
			fill(cr, groups[kb->group].accent, .20, x + offset, y + 2, w, h - 4);
			text(cr, layout, fg, part, x + offset + 5, y, w - 10, h);
		}
		offset += w;
		if (!sep) break;
		offset += sep == ' ' ? 12 : 3;
		part = end + 1;
	}
	return offset;
}

void hotkeys_draw(hotkeys *list, const bar_config *cfg, cairo_t *cr, PangoLayout *layout, int width, int height) {
	const float *fg = cfg->scheme_normal.fg, *bg = cfg->scheme_normal.bg;
	pango_layout_set_single_paragraph_mode(layout, true);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	pango_layout_set_text(layout, "Ag", -1);
	int font_h;
	pango_layout_get_pixel_size(layout, NULL, &font_h);
	int pad = MAX(8, font_h * 3 / 4);
	int keys = 0, labels = 0;
	for (int i = 0; i < list->count; i++) {
		hotkey *kb = &list->bindings[i];
		kb->badge_width = badges(NULL, layout, kb, fg, 0, 0, 0, 0);
		keys = MAX(keys, kb->badge_width);
		int w = measure(layout, kb->label);
		labels = MAX(labels, w);
	}

	// Use the full list to size the panel so filtering never moves it.
	int col_w = keys + MIN(labels, 360) + 3 * pad;
	int cols = CLAMP(width * 95 / 100 / (col_w - 2 * pad), 1, 4);
	int h = font_h + (cols < 3 ? 6 : 10);
	int max_rows = MAX(2, (height * 95 / 100 - 3 * pad - h) / h);
	line lines[2 * BAR_MAX_KEYBINDS];
	int rows = MAX(2, list->count / cols), n;
	for (rows = MIN(rows, max_rows); ; rows++) {
		n = arrange(list, "", rows, lines);
		if (!n || lines[n - 1].col < cols || rows == max_rows) break;
	}
	if (n) cols = MIN(cols, lines[n - 1].col + 1);
	list->width = MIN(width * 95 / 100, MAX(cols * col_w, 400));
	list->height = (rows + 1) * h + 3 * pad;
	list->x = (width - list->width) / 2;
	list->y = (height - list->height) / 2;
	col_w = list->width / cols;

	char *query = g_utf8_casefold(list->query, -1);
	n = arrange(list, g_strstrip(query), rows, lines);
	g_free(query);
	list->pages = n ? lines[n - 1].col / cols + 1 : 1;
	list->page = CLAMP(list->page, 0, list->pages - 1);
	int column_keys[4] = {0};
	for (int i = 0; i < n; i++) {
		line *l = &lines[i];
		if (!l->binding || l->col / cols != list->page) continue;
		int col = l->col % cols;
		column_keys[col] = MAX(column_keys[col], l->binding->badge_width);
	}

	cairo_translate(cr, list->x, list->y);
	int w = list->width;
	fill(cr, cfg->scheme_selected.bg, 1, 0, 0, w, list->height);
	fill(cr, bg, 1, 1, 1, w - 2, list->height - 2);
	char title[64] = "Keybindings";
	if (list->pages > 1)
		g_snprintf(title, sizeof(title), "Keybindings  %d/%d%s", list->page + 1, list->pages,
		           w > 600 ? "   PgUp / PgDn" : "");
	int field = MIN(w / 2, 320);
	text(cr, layout, fg, title, pad, pad / 2, w - field - 3 * pad, h);
	fill(cr, fg, .10, w - field - pad, pad / 2, field, h);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_START);
	text(cr, layout, fg, *list->query ? list->query : "Type to filter",
	     w - field - pad / 2, pad / 2, field - pad, h);
	pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
	fill(cr, fg, .28, pad, h + pad, w - 2 * pad, 1);

	if (!n) text(cr, layout, fg, "No matching keybindings", pad, h + 2 * pad, w - 2 * pad, h);
	for (int i = 0; i < n; i++) {
		line *l = &lines[i];
		if (l->col / cols != list->page) continue;
		int x = l->col % cols * col_w + pad, y = (l->row + 1) * h + 2 * pad;
		if (!l->binding) {
			const float *accent = groups[l->group].accent;
			fill(cr, accent, 1, x, y + h / 5, 3, h - 2 * (h / 5));
			text(cr, layout, accent, groups[l->group].name, x + 10, y, col_w - 2 * pad - 10, h);
		} else {
			keys = MIN(column_keys[l->col % cols], col_w * 3 / 5);
			badges(cr, layout, l->binding, fg, x, y, keys, h);
			text(cr, layout, fg, l->binding->label, x + keys + pad, y, col_w - keys - 3 * pad, h);
		}
	}
}
