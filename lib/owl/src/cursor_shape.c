#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <wayland-server-protocol.h>
#include "cursor-shape-v1-protocol.h"

typedef struct cursor_image {
	uint8_t *pixels;
	int width;
	int height;
	int hotspot_x;
	int hotspot_y;
	bool tried;
} cursor_image;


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
	if (display->cursor_shape_manager_global) {
		wl_global_destroy(display->cursor_shape_manager_global);
		display->cursor_shape_manager_global = NULL;
	}
}
