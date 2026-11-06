#define _GNU_SOURCE
#include "bar.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <wayland-client.h>
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#define BAR_PAD 6

typedef struct bar bar;

typedef struct bar_output {
	bar *bar;
	struct wl_output *wl_output;
	uint32_t registry_name;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;
	double scale;
	struct wl_buffer *buffer;
	void *buffer_data;
	size_t buffer_size;
	int width;
	int height;
	bool configured;
	int tag_count;
	int layout_x;
	int layout_width;
	char name[64];
	bool has_state;
	char symbol[64];
	char title[320];
	struct wl_list link;
} bar_output;

struct bar {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_list outputs;
	struct wl_list workspaces;
	struct wl_list toplevels;
	bar_output *pointer_output;
	bool running;
	bool need_redraw;
	bool visible;
	PangoFontDescription *font;
	char layout_symbol[64];

	int ipc_fd;
};

static void draw_output(bar_output *output);
static void output_create_bar(bar_output *output);
static void output_destroy_bar(bar_output *output);

/**
 * turns "family:style=Bold:size=10" into a pango font, plain pango descriptions work too
 */
static PangoFontDescription *font_from_fontconfig(const char *spec) {
	if (!spec || !strchr(spec, ':')) {
		return pango_font_description_from_string(spec ? spec : "monospace 10");
	}

	char copy[256];
	snprintf(copy, sizeof(copy), "%s", spec);
	char desc[320] = "";
	char size[32] = "";
	char *saveptr = NULL;
	char *tok = strtok_r(copy, ":", &saveptr);
	if (tok) snprintf(desc, sizeof(desc), "%s", tok);
	while ((tok = strtok_r(NULL, ":", &saveptr))) {
		if (strncmp(tok, "style=", 6) == 0 || strncmp(tok, "weight=", 7) == 0) {
			strncat(desc, " ", sizeof(desc) - strlen(desc) - 1);
			strncat(desc, strchr(tok, '=') + 1, sizeof(desc) - strlen(desc) - 1);
		} else if (strncmp(tok, "size=", 5) == 0) {
			snprintf(size, sizeof(size), " %s", tok + 5);
		} else if (strncmp(tok, "pixelsize=", 10) == 0) {
			snprintf(size, sizeof(size), " %spx", tok + 10);
		}
	}
	strncat(desc, size[0] ? size : " 10", sizeof(desc) - strlen(desc) - 1);
	return pango_font_description_from_string(desc);
}

static void redraw_all(bar *bar) {
	bar_output *output;
	wl_list_for_each(output, &bar->outputs, link) {
		if (output->configured) {
			draw_output(output);
		}
	}
	bar->need_redraw = false;
}

static int create_shm_fd(size_t size) {
	int fd = memfd_create("oxwc-bar", MFD_CLOEXEC);
	if (fd < 0) return -1;
	if (ftruncate(fd, size) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

static struct wl_buffer *create_shm_buffer(
        bar *bar,
        int width,
        int height,
        void **data_out,
        size_t *size_out
    ) {
	int stride = width * 4;
	size_t size = (size_t)stride * height;
	int fd = create_shm_fd(size);
	if (fd < 0) return NULL;

	void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		close(fd);
		return NULL;
	}

	struct wl_shm_pool *pool = wl_shm_create_pool(bar->shm, fd, size);
	struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	if (!buffer) {
		munmap(data, size);
		return NULL;
	}
	*data_out = data;
	*size_out = size;
	return buffer;
}

static bool create_buffer(bar_output *output, int width, int height) {
	if (output->buffer) {
		wl_buffer_destroy(output->buffer);
		output->buffer = NULL;
	}
	if (output->buffer_data) {
		munmap(output->buffer_data, output->buffer_size);
		output->buffer_data = NULL;
	}
	output->buffer = create_shm_buffer(output->bar, width, height,
	                                   &output->buffer_data, &output->buffer_size);
	return output->buffer != NULL;
}

static void text_size(PangoLayout *layout, const char *text, int *w, int *h) {
	pango_layout_set_width(layout, -1);
	pango_layout_set_text(layout, text, -1);
	pango_layout_get_pixel_size(layout, w, h);
}

static void draw_text(
        cairo_t *cr,
        PangoLayout *layout,
        const char *text,
        int x,
        int height,
        const float *color,
        int max_width
    ) {
	pango_layout_set_width(layout, max_width > 0 ? max_width * PANGO_SCALE : -1);
	pango_layout_set_ellipsize(layout, max_width > 0 ? PANGO_ELLIPSIZE_END : PANGO_ELLIPSIZE_NONE);
	pango_layout_set_text(layout, text, -1);
	int w, h;
	pango_layout_get_pixel_size(layout, &w, &h);
	cairo_set_source_rgb(cr, color[0], color[1], color[2]);
	cairo_move_to(cr, x, (height - h) / 2.0);
	pango_cairo_show_layout(cr, layout);
}

static void draw_output(bar_output *output) {
	bar *bar = output->bar;

	if (output->width <= 0 || output->height <= 0) return;

	int H = output->height;

	int x = 0;
	int index = 0;
	output->tag_count = 0;

	output->layout_x = x;
	output->layout_width = 0;
	const char *symbol = output->has_state ? output->symbol : bar->layout_symbol;
	if (symbol[0]) {
		x += output->layout_width;
	}

	int right = output->width;
	int title_x = x + BAR_PAD;
	int max_width = right - title_x - BAR_PAD;
	wl_surface_attach(output->surface, output->buffer, 0, 0);
	wl_surface_commit(output->surface);
}

static void layer_surface_configure(
        void *data,
        struct zwlr_layer_surface_v1 *layer_surface,
        uint32_t serial,
        uint32_t width,
        uint32_t height
    ) {
	bar_output *output = data;

	zwlr_layer_surface_v1_ack_configure(layer_surface, serial);

	if (width > 0) output->width = width;
	if (height > 0) output->height = height;
	output->configured = true;

	draw_output(output);
}

static void layer_surface_closed(void *data, struct zwlr_layer_surface_v1 *layer_surface) {
	bar_output *output = data;
	output->configured = false;
}

static const struct zwlr_layer_surface_v1_listener layer_surface_listener = {
	.configure = layer_surface_configure,
	.closed = layer_surface_closed,
};

static void output_create_bar(bar_output *output) {
	bar *bar = output->bar;

	if (!bar->compositor || !bar->layer_shell || output->surface || !bar->visible) return;
	output->surface = wl_compositor_create_surface(bar->compositor);
	output->layer_surface = zwlr_layer_shell_v1_get_layer_surface(bar->layer_shell,
		output->surface, output->wl_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "oxwc-bar");

	zwlr_layer_surface_v1_add_listener(output->layer_surface, &layer_surface_listener, output);
	output->configured = false;
	wl_surface_commit(output->surface);
}

static void output_destroy_bar(bar_output *output) {
	if (output->layer_surface) zwlr_layer_surface_v1_destroy(output->layer_surface);
	if (output->surface) wl_surface_destroy(output->surface);
	if (output->buffer) wl_buffer_destroy(output->buffer);
	if (output->buffer_data) munmap(output->buffer_data, output->buffer_size);
	output->layer_surface = NULL;
	output->surface = NULL;
	output->buffer = NULL;
	output->buffer_data = NULL;
	output->configured = false;
	if (output->bar->pointer_output == output) output->bar->pointer_output = NULL;
}

static void output_destroy(bar_output *output) {
	output_destroy_bar(output);
	if (output->wl_output) wl_output_destroy(output->wl_output);
	wl_list_remove(&output->link);
	free(output);
}

static void output_handle_geometry(
        void *data,
        struct wl_output *wl_output,
        int32_t x,
        int32_t y,
        int32_t physical_width,
        int32_t physical_height,
        int32_t subpixel,
        const char *make,
        const char *model,
        int32_t transform
    ) {
}

static void output_handle_mode(
        void *data,
        struct wl_output *wl_output,
        uint32_t flags,
        int32_t width,
        int32_t height,
        int32_t refresh
    ) {
}

static void output_handle_done(void *data, struct wl_output *wl_output) {
}

static void output_handle_scale(void *data, struct wl_output *wl_output, int32_t factor) {
}

static void output_handle_name(void *data, struct wl_output *wl_output, const char *name) {
	bar_output *output = data;
	snprintf(output->name, sizeof(output->name), "%s", name);
}

static void output_handle_description(
        void *data,
        struct wl_output *wl_output,
        const char *description
    ) {
}

static const struct wl_output_listener output_listener = {
	.geometry = output_handle_geometry,
	.mode = output_handle_mode,
	.done = output_handle_done,
	.scale = output_handle_scale,
	.name = output_handle_name,
	.description = output_handle_description,
};

static void registry_handle_global(
        void *data,
        struct wl_registry *registry,
        uint32_t name,
        const char *interface,
        uint32_t version
    ) {
	bar *bar = data;

	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		bar->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		bar->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		bar->layer_shell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 1);
	} else if (strcmp(interface, wl_seat_interface.name) == 0) {
		if (!bar->seat) {
			bar->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
			bar->pointer = wl_seat_get_pointer(bar->seat);
		}
	}
}

static void registry_handle_global_remove(void *data, struct wl_registry *registry, uint32_t name) {
	bar *bar = data;

	bar_output *output, *tmp;
	wl_list_for_each_safe(output, tmp, &bar->outputs, link) {
		if (output->registry_name == name) {
			output_destroy(output);
			return;
		}
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_handle_global,
	.global_remove = registry_handle_global_remove,
};

int main(int argc, char **argv) {
	bar bar = {0};
	bar.running = true;
	bar.visible = true;
	bar.ipc_fd = -1;
	wl_list_init(&bar.outputs);
	wl_list_init(&bar.workspaces);
	wl_list_init(&bar.toplevels);

	bar.display = wl_display_connect(NULL);
	if (!bar.display) {
		fprintf(stderr, "oxwc-bar: failed to connect to wayland display\n");
		return 1;
	}

	bar.registry = wl_display_get_registry(bar.display);
	wl_registry_add_listener(bar.registry, &registry_listener, &bar);
	wl_display_roundtrip(bar.display);

	if (!bar.compositor || !bar.shm || !bar.layer_shell) {
		fprintf(stderr, "oxwc-bar: missing required wayland globals\n");
		return 1;
	}

	bar_output *output;
	wl_list_for_each(output, &bar.outputs, link) {
		output_create_bar(output);
	}
	wl_display_roundtrip(bar.display);

	while (bar.running) {
		while (wl_display_prepare_read(bar.display) != 0) {
			wl_display_dispatch_pending(bar.display);
		}
		if (bar.need_redraw) {
			redraw_all(&bar);
		}
		wl_display_flush(bar.display);

		struct pollfd fds[2] = {
			{ .fd = wl_display_get_fd(bar.display), .events = POLLIN },
			{ .fd = bar.ipc_fd, .events = POLLIN },
		};
		int nfds = bar.ipc_fd >= 0 ? 2 : 1;

		wl_display_cancel_read(bar.display);

		time_t now = time(NULL);

		if (bar.need_redraw) {
			redraw_all(&bar);
		}
	}
	wl_display_disconnect(bar.display);
	return 0;
}
