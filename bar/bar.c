#define _GNU_SOURCE
#include "bar.h"
#include "hotkeys.h"
#include <xkbcommon/xkbcommon.h>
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
#include "ext-workspace-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#define BTN_LEFT 0x110
#define BAR_PAD 8
#define TAG_PAD 7
#define UNDERLINE_H 2
#define IPC_RETRY_MS 3000
#define MAX_TAG_SLOTS 16

typedef struct bar bar;

typedef struct {
	int x;
	int width;
	struct ext_workspace_handle_v1 *handle;
} tag_slot;

typedef struct bar_output {
	bar *bar;
	struct wl_output *wl_output;
	uint32_t registry_name;
	struct wl_surface *surface;
	struct zwlr_layer_surface_v1 *layer_surface;
	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fractional_scale;
	double scale;
	struct wl_buffer *buffer;
	void *buffer_data;
	size_t buffer_size;
	int width;
	int height;
	bool configured;
	tag_slot tags[MAX_TAG_SLOTS];
	int tag_count;
	int layout_x;
	int layout_width;
	char name[64];
	bool has_state;
	bool focused;
	uint32_t tagset;
	uint32_t occupied;
	char symbol[64];
	char title[320];
	struct wl_list link;
} bar_output;

typedef struct bar_workspace {
	bar *bar;
	struct ext_workspace_handle_v1 *handle;
	char name[32];
	uint32_t state;
	uint32_t clients;
	struct wl_list link;
} bar_workspace;

typedef struct bar_toplevel {
	bar *bar;
	struct zwlr_foreign_toplevel_handle_v1 *handle;
	char title[256];
	bool activated;
	struct wl_list link;
} bar_toplevel;

struct bar {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	struct zwlr_layer_shell_v1 *layer_shell;
	struct wp_viewporter *viewporter;
	struct wp_fractional_scale_manager_v1 *fractional_scale_manager;
	struct ext_workspace_manager_v1 *workspace_manager;
	struct zwlr_foreign_toplevel_manager_v1 *toplevel_manager;
	struct wl_seat *seat;
	struct wl_pointer *pointer;
	struct wl_keyboard *keyboard;
	struct xkb_state *xkb;
	struct wl_list outputs;
	struct wl_list workspaces;
	struct wl_list toplevels;
	bar_output *pointer_output;
	bool pointer_on_overlay;
	double pointer_x, pointer_y;
	bool running;
	bool need_redraw;
	bool visible;

	bar_config config;
	bool config_synced;
	PangoFontDescription *font;
	char layout_symbol[64];

	int ipc_fd;
	char ipc_buf[2048];
	size_t ipc_buf_len;
	struct timespec ipc_retry_at;

	hotkeys shortcuts;
	bool overlay_visible;
	bar_output *overlay_output;
	struct wl_surface *overlay_surface;
	struct zwlr_layer_surface_v1 *overlay_layer;
	struct wl_buffer *overlay_buffer;
	void *overlay_data;
	size_t overlay_size;
	int overlay_width;
	int overlay_height;
};

static void draw_output(bar_output *output);
static void output_create_bar(bar_output *output);
static void output_destroy_bar(bar_output *output);
static void overlay_destroy(bar *bar);
static void overlay_toggle(bar *bar);
static void reload_config(bar *bar);

static void spawn(const char *cmd) {
	if (!cmd) return;
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		signal(SIGPIPE, SIG_DFL);
		execl("/bin/sh", "/bin/sh", "-c", cmd, (char *)NULL);
		_exit(1);
	}
}

static void reap_children(int sig) {
	while (waitpid(-1, NULL, WNOHANG) > 0) {}
}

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

static const char *active_title(bar *bar) {
	bar_toplevel *toplevel;
	wl_list_for_each(toplevel, &bar->toplevels, link) {
		if (toplevel->activated && toplevel->title[0]) {
			return toplevel->title;
		}
	}
	return "";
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
	bar_config *cfg = &bar->config;

	if (output->width <= 0 || output->height <= 0) return;
	double scale = output->viewport && output->scale > 0 ? output->scale : 1.0;
	int buffer_width = (int)(output->width * scale + 0.5);
	int buffer_height = (int)(output->height * scale + 0.5);
	if (!create_buffer(output, buffer_width, buffer_height)) return;

	cairo_surface_t *cairo_surface = cairo_image_surface_create_for_data(
		output->buffer_data, CAIRO_FORMAT_ARGB32,
		buffer_width, buffer_height, buffer_width * 4);
	cairo_t *cr = cairo_create(cairo_surface);
	cairo_scale(cr, scale, scale);
	PangoLayout *layout = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(layout, bar->font);

	int H = output->height;
	cairo_set_source_rgb(cr, cfg->scheme_normal.bg[0], cfg->scheme_normal.bg[1], cfg->scheme_normal.bg[2]);
	cairo_paint(cr);

	int x = 0;
	int index = 0;
	output->tag_count = 0;
	bar_workspace *workspace;
	wl_list_for_each(workspace, &bar->workspaces, link) {
		bool active = workspace->state & EXT_WORKSPACE_HANDLE_V1_STATE_ACTIVE;
		bool urgent = workspace->state & EXT_WORKSPACE_HANDLE_V1_STATE_URGENT;
		bool occupied = workspace->clients > 0;
		if (output->has_state) {
			active = output->tagset & (1u << index);
			occupied = output->occupied & (1u << index);
		}
		index++;
		if (cfg->hide_vacant_tags && !active && !occupied && !urgent) continue;

		bar_scheme *scheme = &cfg->scheme_normal;
		if (urgent) scheme = &cfg->scheme_urgent;
		else if (active) scheme = &cfg->scheme_selected;
		else if (occupied) scheme = &cfg->scheme_occupied;

		int tw, th;
		text_size(layout, workspace->name, &tw, &th);
		int w = tw + 2 * TAG_PAD;

		cairo_set_source_rgb(cr, scheme->bg[0], scheme->bg[1], scheme->bg[2]);
		cairo_rectangle(cr, x, 0, w, H);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, scheme->underline[0], scheme->underline[1], scheme->underline[2]);
		cairo_rectangle(cr, x, H - UNDERLINE_H, w, UNDERLINE_H);
		cairo_fill(cr);
		draw_text(cr, layout, workspace->name, x + TAG_PAD, H, scheme->fg, 0);

		if (output->tag_count < MAX_TAG_SLOTS) {
			output->tags[output->tag_count++] = (tag_slot){ .x = x, .width = w, .handle = workspace->handle };
		}
		x += w;
	}

	output->layout_x = x;
	output->layout_width = 0;
	const char *symbol = output->has_state ? output->symbol : bar->layout_symbol;
	if (symbol[0]) {
		int tw, th;
		text_size(layout, symbol, &tw, &th);
		output->layout_width = tw + 2 * TAG_PAD;
		draw_text(cr, layout, symbol, x + TAG_PAD, H, cfg->scheme_normal.fg, 0);
		x += output->layout_width;
	}

	int right = output->width;
	for (int i = cfg->block_count - 1; i >= 0; i--) {
		bar_block *b = &cfg->blocks[i];
		if (!b->text[0]) {
			b->x = 0;
			b->width = 0;
			continue;
		}
		int tw, th;
		text_size(layout, b->text, &tw, &th);
		int w = tw + 2 * BAR_PAD;
		right -= w;
		b->x = right;
		b->width = w;
		if (b->underline) {
			cairo_set_source_rgb(cr, b->color[0], b->color[1], b->color[2]);
			cairo_rectangle(cr, right + BAR_PAD, H - UNDERLINE_H, tw, UNDERLINE_H);
			cairo_fill(cr);
		}
		draw_text(cr, layout, b->text, right + BAR_PAD, H, b->color, 0);
	}

	const char *title = output->has_state ? output->title : active_title(bar);
	int title_x = x + BAR_PAD;
	int max_width = right - title_x - BAR_PAD;
	if (title[0] && max_width > 20) {
		draw_text(cr, layout, title, title_x, H, cfg->scheme_normal.fg, max_width);
	}

	g_object_unref(layout);
	cairo_destroy(cr);
	cairo_surface_flush(cairo_surface);
	cairo_surface_destroy(cairo_surface);

	if (output->viewport) {
		wp_viewport_set_destination(output->viewport, output->width, output->height);
	}
	wl_surface_attach(output->surface, output->buffer, 0, 0);
	wl_surface_damage_buffer(output->surface, 0, 0, buffer_width, buffer_height);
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

static void fractional_scale_preferred(
        void *data,
        struct wp_fractional_scale_v1 *fractional_scale,
        uint32_t scale
    ) {
	bar_output *output = data;
	double wanted = scale / 120.0;
	if (output->scale == wanted) return;
	output->scale = wanted;
	if (output->configured) draw_output(output);
}

static const struct wp_fractional_scale_v1_listener fractional_scale_listener = {
	.preferred_scale = fractional_scale_preferred,
};

/**
 * fractional scale + viewport so the bar isn't stretched on scaled monitors
 */
static void output_watch_scale(bar_output *output) {
	bar *bar = output->bar;
	if (!output->surface || output->viewport) return;
	if (!bar->viewporter || !bar->fractional_scale_manager) return;

	output->viewport = wp_viewporter_get_viewport(bar->viewporter, output->surface);
	output->fractional_scale = wp_fractional_scale_manager_v1_get_fractional_scale(
		bar->fractional_scale_manager, output->surface);
	wp_fractional_scale_v1_add_listener(output->fractional_scale,
		&fractional_scale_listener, output);
}

static void output_create_bar(bar_output *output) {
	bar *bar = output->bar;

	if (!bar->compositor || !bar->layer_shell || output->surface || !bar->visible) return;

	int height = bar->config.height;
	output->surface = wl_compositor_create_surface(bar->compositor);
	output->layer_surface = zwlr_layer_shell_v1_get_layer_surface(bar->layer_shell,
		output->surface, output->wl_output, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "oxwc-bar");

	zwlr_layer_surface_v1_add_listener(output->layer_surface, &layer_surface_listener, output);
	zwlr_layer_surface_v1_set_size(output->layer_surface, 0, height);
	uint32_t edge = bar->config.position_bottom
		? ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM : ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
	zwlr_layer_surface_v1_set_anchor(output->layer_surface,
		edge | ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_exclusive_zone(output->layer_surface, height);

	output->height = height;
	output->configured = false;
	output_watch_scale(output);
	wl_surface_commit(output->surface);
}

static void output_destroy_bar(bar_output *output) {
	if (output->fractional_scale) wp_fractional_scale_v1_destroy(output->fractional_scale);
	if (output->viewport) wp_viewport_destroy(output->viewport);
	output->fractional_scale = NULL;
	output->viewport = NULL;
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
	if (output->bar->overlay_output == output) overlay_destroy(output->bar);
	output_destroy_bar(output);
	if (output->wl_output) wl_output_destroy(output->wl_output);
	wl_list_remove(&output->link);
	free(output);
}

static void recreate_bars(bar *bar) {
	bar_output *output;
	wl_list_for_each(output, &bar->outputs, link) {
		output_destroy_bar(output);
		output_create_bar(output);
	}
}

static void workspace_handle_id(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        const char *id
    ) {
}

static void workspace_handle_name(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        const char *name
    ) {
	bar_workspace *workspace = data;
	snprintf(workspace->name, sizeof(workspace->name), "%s", name);
	workspace->bar->need_redraw = true;
}

static void workspace_handle_coordinates(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        struct wl_array *coordinates
    ) {
}

static void workspace_handle_state(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        uint32_t state
    ) {
	bar_workspace *workspace = data;
	workspace->state = state;
	workspace->bar->need_redraw = true;
}

static void workspace_handle_clients(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        uint32_t count
    ) {
	bar_workspace *workspace = data;
	workspace->clients = count;
	workspace->bar->need_redraw = true;
}

static void workspace_handle_capabilities(
        void *data,
        struct ext_workspace_handle_v1 *handle,
        uint32_t capabilities
    ) {
}

static void workspace_handle_removed(void *data, struct ext_workspace_handle_v1 *handle) {
	bar_workspace *workspace = data;
	workspace->bar->need_redraw = true;
	wl_list_remove(&workspace->link);
	ext_workspace_handle_v1_destroy(handle);
	free(workspace);
}

static const struct ext_workspace_handle_v1_listener workspace_listener = {
	.id = workspace_handle_id,
	.name = workspace_handle_name,
	.coordinates = workspace_handle_coordinates,
	.state = workspace_handle_state,
	.clients = workspace_handle_clients,
	.capabilities = workspace_handle_capabilities,
	.removed = workspace_handle_removed,
};

static void workspace_group_handle_capabilities(
        void *data,
        struct ext_workspace_group_handle_v1 *group,
        uint32_t capabilities
    ) {
}

static void workspace_group_handle_output_enter(
        void *data,
        struct ext_workspace_group_handle_v1 *group,
        struct wl_output *output
    ) {
}

static void workspace_group_handle_output_leave(
        void *data,
        struct ext_workspace_group_handle_v1 *group,
        struct wl_output *output
    ) {
}

static void workspace_group_handle_workspace_enter(
        void *data,
        struct ext_workspace_group_handle_v1 *group,
        struct ext_workspace_handle_v1 *workspace
    ) {
}

static void workspace_group_handle_workspace_leave(
        void *data,
        struct ext_workspace_group_handle_v1 *group,
        struct ext_workspace_handle_v1 *workspace
    ) {
}

static void workspace_group_handle_removed(
        void *data,
        struct ext_workspace_group_handle_v1 *group
    ) {
	ext_workspace_group_handle_v1_destroy(group);
}

static const struct ext_workspace_group_handle_v1_listener workspace_group_listener = {
	.capabilities = workspace_group_handle_capabilities,
	.output_enter = workspace_group_handle_output_enter,
	.output_leave = workspace_group_handle_output_leave,
	.workspace_enter = workspace_group_handle_workspace_enter,
	.workspace_leave = workspace_group_handle_workspace_leave,
	.removed = workspace_group_handle_removed,
};

static void workspace_manager_workspace_group(
        void *data,
        struct ext_workspace_manager_v1 *manager,
        struct ext_workspace_group_handle_v1 *group
    ) {
	ext_workspace_group_handle_v1_add_listener(group, &workspace_group_listener, data);
}

static void workspace_manager_workspace(
        void *data,
        struct ext_workspace_manager_v1 *manager,
        struct ext_workspace_handle_v1 *handle
    ) {
	bar *bar = data;

	bar_workspace *workspace = calloc(1, sizeof(bar_workspace));
	if (!workspace) return;

	workspace->bar = bar;
	workspace->handle = handle;
	wl_list_insert(bar->workspaces.prev, &workspace->link);
	ext_workspace_handle_v1_add_listener(handle, &workspace_listener, workspace);
}

static void workspace_manager_done(void *data, struct ext_workspace_manager_v1 *manager) {
	bar *bar = data;
	bar->need_redraw = true;
}

static void workspace_manager_finished(void *data, struct ext_workspace_manager_v1 *manager) {
	ext_workspace_manager_v1_destroy(manager);
}

static const struct ext_workspace_manager_v1_listener workspace_manager_listener = {
	.workspace_group = workspace_manager_workspace_group,
	.workspace = workspace_manager_workspace,
	.done = workspace_manager_done,
	.finished = workspace_manager_finished,
};

static void toplevel_handle_title(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        const char *title
    ) {
	bar_toplevel *toplevel = data;
	snprintf(toplevel->title, sizeof(toplevel->title), "%s", title);
}

static void toplevel_handle_app_id(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        const char *app_id
    ) {
}

static void toplevel_handle_output_enter(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        struct wl_output *output
    ) {
}

static void toplevel_handle_output_leave(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        struct wl_output *output
    ) {
}

static void toplevel_handle_state(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        struct wl_array *state
    ) {
	bar_toplevel *toplevel = data;
	toplevel->activated = false;

	uint32_t *entry;
	wl_array_for_each(entry, state) {
		if (*entry == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED) {
			toplevel->activated = true;
		}
	}
}

static void toplevel_handle_done(void *data, struct zwlr_foreign_toplevel_handle_v1 *handle) {
	bar_toplevel *toplevel = data;
	toplevel->bar->need_redraw = true;
}

static void toplevel_handle_closed(void *data, struct zwlr_foreign_toplevel_handle_v1 *handle) {
	bar_toplevel *toplevel = data;
	toplevel->bar->need_redraw = true;
	wl_list_remove(&toplevel->link);
	zwlr_foreign_toplevel_handle_v1_destroy(handle);
	free(toplevel);
}

static void toplevel_handle_parent(
        void *data,
        struct zwlr_foreign_toplevel_handle_v1 *handle,
        struct zwlr_foreign_toplevel_handle_v1 *parent
    ) {
}

static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
	.title = toplevel_handle_title,
	.app_id = toplevel_handle_app_id,
	.output_enter = toplevel_handle_output_enter,
	.output_leave = toplevel_handle_output_leave,
	.state = toplevel_handle_state,
	.done = toplevel_handle_done,
	.closed = toplevel_handle_closed,
	.parent = toplevel_handle_parent,
};

static void toplevel_manager_toplevel(
        void *data,
        struct zwlr_foreign_toplevel_manager_v1 *manager,
        struct zwlr_foreign_toplevel_handle_v1 *handle
    ) {
	bar *bar = data;

	bar_toplevel *toplevel = calloc(1, sizeof(bar_toplevel));
	if (!toplevel) return;

	toplevel->bar = bar;
	toplevel->handle = handle;
	wl_list_insert(&bar->toplevels, &toplevel->link);
	zwlr_foreign_toplevel_handle_v1_add_listener(handle, &toplevel_listener, toplevel);
}

static void toplevel_manager_finished(
        void *data,
        struct zwlr_foreign_toplevel_manager_v1 *manager
    ) {
	zwlr_foreign_toplevel_manager_v1_destroy(manager);
}

static const struct zwlr_foreign_toplevel_manager_v1_listener toplevel_manager_listener = {
	.toplevel = toplevel_manager_toplevel,
	.finished = toplevel_manager_finished,
};

static void ipc_send_oneshot(const char *line) {
	int fd = bar_ipc_connect();
	if (fd < 0) return;
	if (write(fd, line, strlen(line)) < 0 || write(fd, "\n", 1) < 0) {
		close(fd);
		return;
	}
	char buf[256];
	while (read(fd, buf, sizeof(buf)) > 0) {}
	close(fd);
}

static void ipc_subscribe(bar *bar) {
	if (bar->ipc_fd >= 0) return;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (now.tv_sec < bar->ipc_retry_at.tv_sec ||
	    (now.tv_sec == bar->ipc_retry_at.tv_sec && now.tv_nsec < bar->ipc_retry_at.tv_nsec)) {
		return;
	}
	bar->ipc_retry_at = now;
	bar->ipc_retry_at.tv_sec += IPC_RETRY_MS / 1000;

	int fd = bar_ipc_connect();
	if (fd < 0) return;
	if (write(fd, "subscribe\n", 10) < 0) {
		close(fd);
		return;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	bar->ipc_fd = fd;
	bar->ipc_buf_len = 0;
	if (!bar->config_synced) {
		bar->config_synced = true;
		reload_config(bar);
	}
}

static void ipc_disconnect(bar *bar) {
	if (bar->ipc_fd >= 0) close(bar->ipc_fd);
	bar->ipc_fd = -1;
	bar->ipc_buf_len = 0;
}

static void reload_config(bar *bar) {
	overlay_destroy(bar);
	bar_config_free(&bar->config);
	bar_config_defaults(&bar->config);
	bar_config_fetch(&bar->config);
	if (bar->font) pango_font_description_free(bar->font);
	bar->font = font_from_fontconfig(bar->config.font);
	bar_blocks_update(&bar->config, time(NULL), true);
	recreate_bars(bar);
	bar->need_redraw = true;
}

/**
 * "output\tname\ttagset\toccupied\tfocused\tsymbol\ttitle", one per monitor, so
 * every bar shows its own monitor and not just the focused one
 */
static void ipc_handle_output(bar *bar, char *line) {
	char *fields[7] = {0};
	int n = 0;
	char *rest = line;
	while (n < 6 && rest) {
		fields[n++] = strsep(&rest, "\t");
	}
	fields[n++] = rest ? rest : "";
	if (n < 7) return;

	bar_output *output;
	wl_list_for_each(output, &bar->outputs, link) {
		if (strcmp(output->name, fields[1]) != 0) continue;
		output->has_state = true;
		output->tagset = (uint32_t)strtoul(fields[2], NULL, 10);
		output->occupied = (uint32_t)strtoul(fields[3], NULL, 10);
		output->focused = atoi(fields[4]) != 0;
		snprintf(output->symbol, sizeof(output->symbol), "%s", fields[5]);
		snprintf(output->title, sizeof(output->title), "%s", fields[6]);
		bar->need_redraw = true;
	}
}

static void ipc_handle_event(bar *bar, char *line) {
	if (strncmp(line, "output\t", 7) == 0) {
		ipc_handle_output(bar, line);
	} else if (strncmp(line, "layout ", 7) == 0) {
		char *name = line + 7;
		char *symbol = strchr(name, ' ');
		if (symbol) {
			symbol++;
			snprintf(bar->layout_symbol, sizeof(bar->layout_symbol), "%s", symbol);
		} else {
			snprintf(bar->layout_symbol, sizeof(bar->layout_symbol), "[%c]", name[0] ? name[0] : '?');
		}
		bar->need_redraw = true;
	} else if (strcmp(line, "bar toggle") == 0) {
		bar->visible = !bar->visible;
		recreate_bars(bar);
	} else if (strcmp(line, "keybinds toggle") == 0) {
		overlay_toggle(bar);
	} else if (strcmp(line, "config reloaded") == 0) {
		reload_config(bar);
	}
}

static void ipc_read(bar *bar) {
	char chunk[512];
	ssize_t n = read(bar->ipc_fd, chunk, sizeof(chunk));
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
		ipc_disconnect(bar);
		return;
	}
	if (bar->ipc_buf_len + (size_t)n >= sizeof(bar->ipc_buf)) bar->ipc_buf_len = 0;
	memcpy(bar->ipc_buf + bar->ipc_buf_len, chunk, (size_t)n);
	bar->ipc_buf_len += (size_t)n;
	bar->ipc_buf[bar->ipc_buf_len] = '\0';

	char *start = bar->ipc_buf;
	char *nl;
	while ((nl = strchr(start, '\n'))) {
		*nl = '\0';
		ipc_handle_event(bar, start);
		start = nl + 1;
	}
	size_t remaining = bar->ipc_buf_len - (size_t)(start - bar->ipc_buf);
	memmove(bar->ipc_buf, start, remaining);
	bar->ipc_buf_len = remaining;
	if (bar->ipc_buf_len >= sizeof(bar->ipc_buf) - 1) bar->ipc_buf_len = 0;
}

/**
 * reads "bind\tkeys\taction\targ\tdesc" lines over a fresh connection until "end"
 */
static void fetch_keybinds(bar *bar) {
	bar->shortcuts = (hotkeys){0};
	int fd = bar_ipc_connect();
	if (fd < 0) return;
	if (write(fd, "keybinds\n", 9) < 0) {
		close(fd);
		return;
	}

	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return;
	}
	char line[1024];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = '\0';
		if (strcmp(line, "end") == 0) break;
		if (strncmp(line, "bind\t", 5) != 0) continue;
		char *rest = line + 5;
		char *keys = strsep(&rest, "\t");
		char *action = rest ? strsep(&rest, "\t") : NULL;
		char *arg = rest ? strsep(&rest, "\t") : NULL;
		if (keys && action && arg) hotkeys_add(&bar->shortcuts, keys, action, arg, rest ? rest : "");
	}
	fclose(f);
}

static void overlay_draw(bar *bar) {
	if (!bar->overlay_surface || bar->overlay_width <= 0 || bar->overlay_height <= 0) return;

	if (bar->overlay_buffer) {
		wl_buffer_destroy(bar->overlay_buffer);
		bar->overlay_buffer = NULL;
	}
	if (bar->overlay_data) {
		munmap(bar->overlay_data, bar->overlay_size);
		bar->overlay_data = NULL;
	}
	bar->overlay_buffer = create_shm_buffer(bar, bar->overlay_width, bar->overlay_height,
	                                        &bar->overlay_data, &bar->overlay_size);
	if (!bar->overlay_buffer) {
		overlay_destroy(bar);
		return;
	}

	cairo_surface_t *cs = cairo_image_surface_create_for_data(bar->overlay_data, CAIRO_FORMAT_ARGB32,
		bar->overlay_width, bar->overlay_height, bar->overlay_width * 4);
	cairo_t *cr = cairo_create(cs);
	PangoLayout *layout = pango_cairo_create_layout(cr);
	pango_layout_set_font_description(layout, bar->font);

	hotkeys_draw(&bar->shortcuts, &bar->config, cr, layout, bar->overlay_width, bar->overlay_height);

	g_object_unref(layout);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);

	wl_surface_attach(bar->overlay_surface, bar->overlay_buffer, 0, 0);
	wl_surface_damage_buffer(bar->overlay_surface, 0, 0, bar->overlay_width, bar->overlay_height);
	wl_surface_commit(bar->overlay_surface);
}

static void overlay_configure(
        void *data,
        struct zwlr_layer_surface_v1 *layer_surface,
        uint32_t serial,
        uint32_t width,
        uint32_t height
    ) {
	bar *bar = data;
	zwlr_layer_surface_v1_ack_configure(layer_surface, serial);
	if (width > 0) bar->overlay_width = width;
	if (height > 0) bar->overlay_height = height;
	overlay_draw(bar);
}

static void overlay_closed(void *data, struct zwlr_layer_surface_v1 *layer_surface) {
	overlay_destroy(data);
}

static const struct zwlr_layer_surface_v1_listener overlay_listener = {
	.configure = overlay_configure,
	.closed = overlay_closed,
};

static void overlay_destroy(bar *bar) {
	if (bar->overlay_layer) zwlr_layer_surface_v1_destroy(bar->overlay_layer);
	if (bar->overlay_surface) wl_surface_destroy(bar->overlay_surface);
	if (bar->overlay_buffer) wl_buffer_destroy(bar->overlay_buffer);
	if (bar->overlay_data) munmap(bar->overlay_data, bar->overlay_size);
	bar->overlay_layer = NULL;
	bar->overlay_surface = NULL;
	bar->overlay_buffer = NULL;
	bar->overlay_data = NULL;
	bar->overlay_output = NULL;
	bar->overlay_visible = false;
	bar->pointer_on_overlay = false;
}

static void overlay_toggle(bar *bar) {
	if (bar->overlay_visible) {
		overlay_destroy(bar);
		return;
	}
	if (!bar->compositor || !bar->layer_shell) return;

	fetch_keybinds(bar);
	if (!bar->shortcuts.count) return;

	bar_output *target = bar->pointer_output;
	bar_output *output;
	wl_list_for_each(output, &bar->outputs, link) {
		if (output->focused) {
			target = output;
			break;
		}
	}
	if (!target && !wl_list_empty(&bar->outputs)) {
		target = wl_container_of(bar->outputs.next, target, link);
	}
	if (!target) return;

	bar->overlay_output = target;
	bar->overlay_surface = wl_compositor_create_surface(bar->compositor);
	bar->overlay_layer = zwlr_layer_shell_v1_get_layer_surface(bar->layer_shell,
		bar->overlay_surface, target->wl_output, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "oxwc-bar-keybinds");
	zwlr_layer_surface_v1_add_listener(bar->overlay_layer, &overlay_listener, bar);
	zwlr_layer_surface_v1_set_size(bar->overlay_layer, 0, 0);
	zwlr_layer_surface_v1_set_anchor(bar->overlay_layer,
		ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
		ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
	zwlr_layer_surface_v1_set_keyboard_interactivity(bar->overlay_layer,
		ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
	zwlr_layer_surface_v1_set_exclusive_zone(bar->overlay_layer, -1);
	bar->overlay_width = bar->overlay_height = 0;
	bar->overlay_visible = true;
	wl_surface_commit(bar->overlay_surface);
}

static void overlay_page(bar *bar, int direction) {
	hotkeys *list = &bar->shortcuts;
	int next = list->page + direction;
	if (next < 0 || next >= list->pages) return;
	list->page = next;
	overlay_draw(bar);
}

static void keyboard_keymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int fd, uint32_t size) {
	bar *bar = data;
	xkb_state_unref(bar->xkb);
	bar->xkb = NULL;
	if (format == WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 && size > 0) {
		char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
		if (map != MAP_FAILED) {
			struct xkb_context *ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
			struct xkb_keymap *keymap = ctx ? xkb_keymap_new_from_buffer(ctx, map, size - 1,
				XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS) : NULL;
			if (keymap) bar->xkb = xkb_state_new(keymap);
			xkb_keymap_unref(keymap);
			xkb_context_unref(ctx);
			munmap(map, size);
		}
	}
	close(fd);
}

static void keyboard_enter(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys) {
}

static void keyboard_leave(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                           struct wl_surface *surface) {
	bar *bar = data;
	if (surface && surface == bar->overlay_surface) overlay_destroy(bar);
}

static void keyboard_modifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                               uint32_t depressed, uint32_t latched, uint32_t locked, uint32_t group) {
	bar *bar = data;
	if (bar->xkb) xkb_state_update_mask(bar->xkb, depressed, latched, locked, 0, 0, group);
}

static void keyboard_key(void *data, struct wl_keyboard *keyboard, uint32_t serial,
                         uint32_t time, uint32_t key, uint32_t state) {
	bar *bar = data;
	if (!bar->overlay_visible || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	if (!bar->xkb) {
		overlay_destroy(bar);
		return;
	}
	xkb_keycode_t code = key + 8;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(bar->xkb, code);
	if (sym >= XKB_KEY_Shift_L && sym <= XKB_KEY_Hyper_R) return;
	if (sym == XKB_KEY_Escape || sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter ||
	    xkb_state_mod_names_are_active(bar->xkb, XKB_STATE_MODS_EFFECTIVE,
	        XKB_STATE_MATCH_ANY | XKB_STATE_MATCH_NON_EXCLUSIVE,
	        XKB_MOD_NAME_LOGO, XKB_MOD_NAME_CTRL, XKB_MOD_NAME_ALT, NULL) > 0) {
		overlay_destroy(bar);
		return;
	}
	if (sym == XKB_KEY_Page_Up || sym == XKB_KEY_Page_Down) {
		overlay_page(bar, sym == XKB_KEY_Page_Up ? -1 : 1);
		return;
	}

	char *query = bar->shortcuts.query;
	size_t len = strlen(query);
	if (sym == XKB_KEY_BackSpace) {
		if (!len) return;
		*g_utf8_prev_char(query + len) = '\0';
	} else {
		uint32_t c = xkb_state_key_get_utf32(bar->xkb, code);
		if (!g_unichar_isprint(c) || len + g_unichar_to_utf8(c, NULL) >= sizeof(bar->shortcuts.query)) return;
		len += g_unichar_to_utf8(c, query + len);
		query[len] = '\0';
	}
	bar->shortcuts.page = 0;
	overlay_draw(bar);
}

static const struct wl_keyboard_listener keyboard_listener = {
	.keymap = keyboard_keymap,
	.enter = keyboard_enter,
	.leave = keyboard_leave,
	.key = keyboard_key,
	.modifiers = keyboard_modifiers,
};

static void pointer_handle_enter(
        void *data,
        struct wl_pointer *pointer,
        uint32_t serial,
        struct wl_surface *surface,
        wl_fixed_t x,
        wl_fixed_t y
    ) {
	bar *bar = data;

	bar->pointer_output = NULL;
	bar->pointer_on_overlay = surface && surface == bar->overlay_surface;
	bar_output *output;
	wl_list_for_each(output, &bar->outputs, link) {
		if (output->surface == surface) {
			bar->pointer_output = output;
			break;
		}
	}
	bar->pointer_x = wl_fixed_to_double(x);
	bar->pointer_y = wl_fixed_to_double(y);
}

static void pointer_handle_leave(
        void *data,
        struct wl_pointer *pointer,
        uint32_t serial,
        struct wl_surface *surface
    ) {
	bar *bar = data;
	bar->pointer_output = NULL;
	bar->pointer_on_overlay = false;
}

static void pointer_handle_motion(
        void *data,
        struct wl_pointer *pointer,
        uint32_t time,
        wl_fixed_t x,
        wl_fixed_t y
    ) {
	bar *bar = data;
	bar->pointer_x = wl_fixed_to_double(x);
	bar->pointer_y = wl_fixed_to_double(y);
}

static void pointer_handle_button(
        void *data,
        struct wl_pointer *pointer,
        uint32_t serial,
        uint32_t time,
        uint32_t button,
        uint32_t state
    ) {
	bar *bar = data;

	if (state != WL_POINTER_BUTTON_STATE_PRESSED) return;

	if (bar->overlay_visible) {
		hotkeys *panel = &bar->shortcuts;
		if (!bar->pointer_on_overlay || bar->pointer_x < panel->x || bar->pointer_y < panel->y ||
		    bar->pointer_x >= panel->x + panel->width || bar->pointer_y >= panel->y + panel->height)
			overlay_destroy(bar);
		return;
	}

	bar_output *output = bar->pointer_output;
	if (!output || button != BTN_LEFT) return;

	int x = (int)bar->pointer_x;
	for (int i = 0; i < output->tag_count; i++) {
		tag_slot *slot = &output->tags[i];
		if (x >= slot->x && x < slot->x + slot->width) {
			ext_workspace_handle_v1_activate(slot->handle);
			ext_workspace_manager_v1_commit(bar->workspace_manager);
			return;
		}
	}

	if (output->layout_width > 0 && x >= output->layout_x && x < output->layout_x + output->layout_width) {
		ipc_send_oneshot("dispatch cycle-layout");
		return;
	}

	for (int i = 0; i < bar->config.block_count; i++) {
		bar_block *b = &bar->config.blocks[i];
		if (b->width > 0 && x >= b->x && x < b->x + b->width) {
			spawn(b->click);
			return;
		}
	}
}

static void pointer_handle_axis(
        void *data,
        struct wl_pointer *pointer,
        uint32_t time,
        uint32_t axis,
        wl_fixed_t value
    ) {
	bar *bar = data;
	if (bar->pointer_on_overlay && axis == WL_POINTER_AXIS_VERTICAL_SCROLL && value)
		overlay_page(bar, value > 0 ? 1 : -1);
}

static const struct wl_pointer_listener pointer_listener = {
	.enter = pointer_handle_enter,
	.leave = pointer_handle_leave,
	.motion = pointer_handle_motion,
	.button = pointer_handle_button,
	.axis = pointer_handle_axis,
};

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
	ipc_send_oneshot("outputs");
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
	} else if (strcmp(interface, wp_viewporter_interface.name) == 0) {
		bar->viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
		bar_output *output;
		wl_list_for_each(output, &bar->outputs, link) output_watch_scale(output);
	} else if (strcmp(interface, wp_fractional_scale_manager_v1_interface.name) == 0) {
		bar->fractional_scale_manager = wl_registry_bind(registry, name,
			&wp_fractional_scale_manager_v1_interface, 1);
		bar_output *output;
		wl_list_for_each(output, &bar->outputs, link) output_watch_scale(output);
	} else if (strcmp(interface, ext_workspace_manager_v1_interface.name) == 0) {
		bar->workspace_manager = wl_registry_bind(registry, name, &ext_workspace_manager_v1_interface, 1);
		ext_workspace_manager_v1_add_listener(bar->workspace_manager, &workspace_manager_listener, bar);
	} else if (strcmp(interface, zwlr_foreign_toplevel_manager_v1_interface.name) == 0) {
		bar->toplevel_manager = wl_registry_bind(registry, name, &zwlr_foreign_toplevel_manager_v1_interface, 3);
		zwlr_foreign_toplevel_manager_v1_add_listener(bar->toplevel_manager, &toplevel_manager_listener, bar);
	} else if (strcmp(interface, wl_seat_interface.name) == 0) {
		if (!bar->seat) {
			bar->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
			bar->pointer = wl_seat_get_pointer(bar->seat);
			wl_pointer_add_listener(bar->pointer, &pointer_listener, bar);
			bar->keyboard = wl_seat_get_keyboard(bar->seat);
			wl_keyboard_add_listener(bar->keyboard, &keyboard_listener, bar);
		}
	} else if (strcmp(interface, wl_output_interface.name) == 0) {
		bar_output *output = calloc(1, sizeof(bar_output));
		if (!output) return;

		output->bar = bar;
		output->registry_name = name;
		output->wl_output = wl_registry_bind(registry, name, &wl_output_interface, 4);
		wl_output_add_listener(output->wl_output, &output_listener, output);
		wl_list_insert(bar->outputs.prev, &output->link);
		output_create_bar(output);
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

	signal(SIGCHLD, reap_children);

	bar_config_defaults(&bar.config);
	bar.config_synced = bar_config_fetch(&bar.config);
	bar.font = font_from_fontconfig(bar.config.font);
	bar_blocks_update(&bar.config, time(NULL), true);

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
	ipc_subscribe(&bar);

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
		int timeout = bar_blocks_ms_until_due(&bar.config, time(NULL));
		if (bar.ipc_fd < 0 && timeout > IPC_RETRY_MS) timeout = IPC_RETRY_MS;

		int ready = poll(fds, nfds, timeout);
		if (ready < 0 && errno != EINTR) {
			wl_display_cancel_read(bar.display);
			break;
		}

		if (ready > 0 && (fds[0].revents & POLLIN)) {
			if (wl_display_read_events(bar.display) < 0) break;
			if (wl_display_dispatch_pending(bar.display) < 0) break;
		} else {
			wl_display_cancel_read(bar.display);
		}

		if (nfds == 2 && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
			if (fds[1].revents & POLLIN) ipc_read(&bar);
			else ipc_disconnect(&bar);
		}
		if (bar.ipc_fd < 0) ipc_subscribe(&bar);

		time_t now = time(NULL);
		for (int i = 0; i < bar.config.block_count; i++) {
			if (bar.config.blocks[i].next_update <= now) {
				bar_blocks_update(&bar.config, now, false);
				bar.need_redraw = true;
				break;
			}
		}

		if (bar.need_redraw) {
			redraw_all(&bar);
		}
	}

	overlay_destroy(&bar);
	ipc_disconnect(&bar);
	xkb_state_unref(bar.xkb);
	wl_display_disconnect(bar.display);
	return 0;
}
