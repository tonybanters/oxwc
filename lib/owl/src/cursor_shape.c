#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wayland-server-protocol.h>
#include "cursor-shape-v1-protocol.h"

#include <X11/Xcursor/Xcursor.h>

typedef struct cursor_image {
	uint8_t *pixels;
	int width;
	int height;
	int hotspot_x;
	int hotspot_y;
	bool tried;
} cursor_image;

#define CURSOR_SHAPE_MAX WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_RESIZE

static cursor_image xcursor_cache[CURSOR_SHAPE_MAX + 1];
static char *xcursor_theme;
static int xcursor_size;

static const char *const shape_names[CURSOR_SHAPE_MAX + 1][3] = {
	[0] = {"default", "left_ptr"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT] = {"default", "left_ptr"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CONTEXT_MENU] = {"context-menu", "left_ptr"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_HELP] = {"help", "question_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER] = {"pointer", "hand2", "hand1"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_PROGRESS] = {"progress", "left_ptr_watch"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_WAIT] = {"wait", "watch"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CELL] = {"cell", "plus"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_CROSSHAIR] = {"crosshair", "cross"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT] = {"text", "xterm"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_VERTICAL_TEXT] = {"vertical-text", "xterm"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALIAS] = {"alias", "dnd-link"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COPY] = {"copy", "dnd-copy"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_MOVE] = {"move", "dnd-move", "fleur"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NO_DROP] = {"no-drop", "dnd-no-drop", "crossed_circle"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NOT_ALLOWED] = {"not-allowed", "crossed_circle"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRAB] = {"grab", "openhand", "hand1"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_GRABBING] = {"grabbing", "closedhand", "hand1"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE] = {"e-resize", "right_side"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE] = {"n-resize", "top_side"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE] = {"ne-resize", "top_right_corner"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE] = {"nw-resize", "top_left_corner"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE] = {"s-resize", "bottom_side"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE] = {"se-resize", "bottom_right_corner"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE] = {"sw-resize", "bottom_left_corner"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE] = {"w-resize", "left_side"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_EW_RESIZE] = {"ew-resize", "sb_h_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NS_RESIZE] = {"ns-resize", "sb_v_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NESW_RESIZE] = {"nesw-resize", "fd_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NWSE_RESIZE] = {"nwse-resize", "bd_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_COL_RESIZE] = {"col-resize", "sb_h_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ROW_RESIZE] = {"row-resize", "sb_v_double_arrow"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_SCROLL] = {"all-scroll", "fleur"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_IN] = {"zoom-in"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ZOOM_OUT] = {"zoom-out"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DND_ASK] = {"dnd-ask", "copy"},
	[WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_RESIZE] = {"all-resize", "fleur"},
};

static void xcursor_cache_clear(void) {
	for (size_t i = 0; i <= CURSOR_SHAPE_MAX; i++) {
		free(xcursor_cache[i].pixels);
		xcursor_cache[i] = (cursor_image){0};
	}
}

static const char *xcursor_theme_name(void) {
	if (xcursor_theme) return xcursor_theme;
	const char *env = getenv("XCURSOR_THEME");
	return env && *env ? env : NULL;
}

static int xcursor_theme_size(void) {
	if (xcursor_size > 0) return xcursor_size;
	const char *env = getenv("XCURSOR_SIZE");
	int size = env ? atoi(env) : 0;
	return size > 0 ? size : 24;
}

static cursor_image *xcursor_lookup(uint32_t shape) {
	if (shape > CURSOR_SHAPE_MAX) shape = 0;
	cursor_image *img = &xcursor_cache[shape];
	if (img->tried) return img->pixels ? img : NULL;
	img->tried = true;

	const char *theme = xcursor_theme_name();
	int size = xcursor_theme_size();
	for (int i = 0; i < 3 && shape_names[shape][i]; i++) {
		XcursorImages *images = XcursorLibraryLoadImages(shape_names[shape][i], theme, size);
		if (!images) continue;
		if (images->nimage > 0) {
			XcursorImage *x = images->images[0];
			size_t bytes = (size_t)x->width * x->height * 4;
			img->pixels = malloc(bytes);
			if (img->pixels) {
				memcpy(img->pixels, x->pixels, bytes);
				img->width = (int)x->width;
				img->height = (int)x->height;
				img->hotspot_x = (int)x->xhot;
				img->hotspot_y = (int)x->yhot;
			}
		}
		XcursorImagesDestroy(images);
		if (img->pixels) return img;
	}
	return NULL;
}

/**
 * NULL theme / 0 size fall back to XCURSOR_THEME / XCURSOR_SIZE
 * drops the image cache
 */
void owl_set_cursor_theme(owl_display *display, const char *theme, int size) {
	free(xcursor_theme);
	xcursor_theme = theme && *theme ? strdup(theme) : NULL;
	xcursor_size = size;
	xcursor_cache_clear();
	owl_xwayland_cursor_theme_changed(display);
	display->cursor_generation++;
	owl_display_request_frame(display);
}


#define CURSOR_ARROW_WIDTH 12
#define CURSOR_ARROW_HEIGHT 19

static const char *cursor_arrow_rows[CURSOR_ARROW_HEIGHT] = {
	"X           ",
	"XX          ",
	"XoX         ",
	"XooX        ",
	"XoooX       ",
	"XooooX      ",
	"XoooooX     ",
	"XooooooX    ",
	"XoooooooX   ",
	"XooooooooX  ",
	"XooooooooooX",
	"XooooooXXXXX",
	"XoooXooX    ",
	"XooX XooX   ",
	"XoX  XooX   ",
	"XX    XooX  ",
	"      XooX  ",
	"       XX   ",
	"            ",
};

#define CURSOR_TEXT_WIDTH 9
#define CURSOR_TEXT_HEIGHT 17

static const char *cursor_text_rows[CURSOR_TEXT_HEIGHT] = {
	"XXX  XXX ",
	"  XooX   ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"   Xo    ",
	"  XooX   ",
	"XXX  XXX ",
};

static uint8_t cursor_arrow_pixels[CURSOR_ARROW_WIDTH * CURSOR_ARROW_HEIGHT * 4];
static uint8_t cursor_text_pixels[CURSOR_TEXT_WIDTH * CURSOR_TEXT_HEIGHT * 4];
static bool cursor_pixels_ready = false;

static void fill_pixels(
        uint8_t *pixels,
        const char **rows,
        int width,
        int height
    ) {
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			uint8_t *px = &pixels[(y * width + x) * 4];
			char c = rows[y][x];
			if (c == 'X') {
				px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 255;
			} else if (c == 'o') {
				px[0] = 255; px[1] = 255; px[2] = 255; px[3] = 255;
			} else {
				px[0] = 0; px[1] = 0; px[2] = 0; px[3] = 0;
			}
		}
	}
}

/**
 * premultiplied BGRA from the xcursor theme, falls back to the builtin bitmaps
 * then the arrow. never NULL
 */
const uint8_t *owl_cursor_shape_image(
        uint32_t shape,
        int *width,
        int *height,
        int *hotspot_x,
        int *hotspot_y
    ) {
	cursor_image *img = xcursor_lookup(shape);
	if (img) {
		*width = img->width;
		*height = img->height;
		*hotspot_x = img->hotspot_x;
		*hotspot_y = img->hotspot_y;
		return img->pixels;
	}

	if (!cursor_pixels_ready) {
		fill_pixels(cursor_arrow_pixels, cursor_arrow_rows,
		            CURSOR_ARROW_WIDTH, CURSOR_ARROW_HEIGHT);
		fill_pixels(cursor_text_pixels, cursor_text_rows,
		            CURSOR_TEXT_WIDTH, CURSOR_TEXT_HEIGHT);
		cursor_pixels_ready = true;
	}

	if (shape == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT) {
		*width = CURSOR_TEXT_WIDTH;
		*height = CURSOR_TEXT_HEIGHT;
		*hotspot_x = 4;
		*hotspot_y = 8;
		return cursor_text_pixels;
	}

	*width = CURSOR_ARROW_WIDTH;
	*height = CURSOR_ARROW_HEIGHT;
	*hotspot_x = 0;
	*hotspot_y = 0;
	return cursor_arrow_pixels;
}

static void device_set_shape(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial,
        uint32_t shape
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	if (!display) return;
	if (!owl_pointer_focus_is_client(display, client)) return;

	display->cursor_shape = shape;
	display->cursor_surface = NULL;
	display->cursor_hidden = false;
	owl_display_request_frame(display);
}

static void device_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wp_cursor_shape_device_v1_interface device_interface = {
	.destroy = device_destroy,
	.set_shape = device_set_shape,
};

static void manager_get_pointer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *pointer
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	uint32_t version = wl_resource_get_version(resource);
	struct wl_resource *device = wl_resource_create(client,
		&wp_cursor_shape_device_v1_interface, version, id);
	if (!device) {
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(device, &device_interface, display, NULL);
}

static void manager_get_tablet_tool_v2(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *tablet_tool
    ) {
	uint32_t version = wl_resource_get_version(resource);
	struct wl_resource *device = wl_resource_create(client,
		&wp_cursor_shape_device_v1_interface, version, id);
	if (!device) {
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(device, &device_interface, NULL, NULL);
}

static void manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wp_cursor_shape_manager_v1_interface manager_interface = {
	.destroy = manager_destroy,
	.get_pointer = manager_get_pointer,
	.get_tablet_tool_v2 = manager_get_tablet_tool_v2,
};

static void manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 1 ? version : 1;

	struct wl_resource *resource = wl_resource_create(client,
		&wp_cursor_shape_manager_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_interface, display, NULL);
}

void owl_cursor_shape_init(owl_display *display) {
	display->cursor_shape = 0;
	display->cursor_hidden = false;

	display->cursor_shape_manager_global = wl_global_create(display->wayland_display,
		&wp_cursor_shape_manager_v1_interface, 1, display, manager_bind);
	if (!display->cursor_shape_manager_global) {
		fprintf(stderr, "owl: failed to create wp_cursor_shape_manager_v1 global\n");
		return;
	}
}

void owl_cursor_shape_cleanup(owl_display *display) {
	xcursor_cache_clear();
	free(xcursor_theme);
	xcursor_theme = NULL;
	if (display->cursor_shape_manager_global) {
		wl_global_destroy(display->cursor_shape_manager_global);
		display->cursor_shape_manager_global = NULL;
	}
}
