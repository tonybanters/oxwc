#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <fcntl.h>
#include <unistd.h>
#include <signal.h>
#include <poll.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <libinput.h>
#include <libudev.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>

#include "xdg-shell-protocol.h"
#include "wlr-layer-shell-unstable-v1-protocol.h"
#include "xdg-output-unstable-v1-protocol.h"
#include "ext-workspace-v1-protocol.h"
#include "xdg-decoration-unstable-v1-protocol.h"
#include "kde-server-decoration-protocol.h"
#include "wlr-screencopy-unstable-v1-protocol.h"
#include "wp-primary-selection-unstable-v1-protocol.h"
#include "ext-data-control-v1-protocol.h"
#include "linux-dmabuf-unstable-v1-protocol.h"
#include "viewporter-protocol.h"
#include "ext-session-lock-v1-protocol.h"
#include <drm_fourcc.h>

static FILE *debug_log = NULL;
static owl_window *find_window_for_surface(owl_display *display, owl_surface *surface);
static owl_output *output_from_wl_output(owl_display *display, struct wl_resource *output_resource);

static void debug(const char *fmt, ...) {
	if (!debug_log) {
		const char *path = getenv("OWL_LOG");
		debug_log = fopen(path ? path : "/tmp/owl.log", "w");
	}
	if (debug_log) {
		va_list args;
		va_start(args, fmt);
		vfprintf(debug_log, fmt, args);
		va_end(args);
		fflush(debug_log);
	}
}

static int handle_signal(int signal_number, void *data) {
	owl_display *display = data;
	fprintf(stderr, "owl: received signal %d, shutting down\n", signal_number);
	owl_display_terminate(display);
	return 0;
}

void owl_set_window_callback(
        owl_display *display,
        owl_window_event type,
        owl_window_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type > OWL_WINDOW_EVENT_REQUEST_RESIZE) return;

	int count = display->window_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->window_callbacks[type][count].callback = callback;
	display->window_callbacks[type][count].data = data;
	display->window_callback_count[type]++;
}

void owl_set_input_callback(
        owl_display *display,
        owl_input_event type,
        owl_input_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type > OWL_INPUT_EVENT_POINTER_MOTION) return;

	int count = display->input_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->input_callbacks[type][count].callback = callback;
	display->input_callbacks[type][count].data = data;
	display->input_callback_count[type]++;
}

void owl_set_output_callback(
        owl_display *display,
        owl_output_event type,
        owl_output_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type > OWL_OUTPUT_EVENT_MODE_CHANGE) return;

	int count = display->output_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->output_callbacks[type][count].callback = callback;
	display->output_callbacks[type][count].data = data;
	display->output_callback_count[type]++;
}

void owl_set_layer_surface_callback(
        owl_display *display,
        owl_layer_surface_event type,
        owl_layer_surface_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type > OWL_LAYER_SURFACE_EVENT_UNMAP) return;

	int count = display->layer_surface_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->layer_surface_callbacks[type][count].callback = callback;
	display->layer_surface_callbacks[type][count].data = data;
	display->layer_surface_callback_count[type]++;
}

void owl_set_workspace_callback(
        owl_display *display,
        owl_workspace_event type,
        owl_workspace_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type >= 3) return;

	int count = display->workspace_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->workspace_callbacks[type][count].callback = callback;
	display->workspace_callbacks[type][count].data = data;
	display->workspace_callback_count[type]++;
}

void owl_set_gesture_callback(
        owl_display *display,
        owl_gesture_event type,
        owl_gesture_callback callback,
        void *data
    ) {
	if (!display || type < 0 || type > OWL_GESTURE_SWIPE_END) return;

	int count = display->gesture_callback_count[type];
	if (count >= OWL_MAX_CALLBACKS) return;

	display->gesture_callbacks[type][count].callback = callback;
	display->gesture_callbacks[type][count].data = data;
	display->gesture_callback_count[type]++;
}

void owl_invoke_window_callback(owl_display *display, owl_window_event type, owl_window *window) {
	if (!display || type < 0 || type > OWL_WINDOW_EVENT_REQUEST_RESIZE) return;

	int count = display->window_callback_count[type];
	for (int i = 0; i < count; i++) {
		window_callback_entry *entry = &display->window_callbacks[type][i];
		if (entry->callback) {
			entry->callback(display, window, entry->data);
		}
	}
}

bool owl_invoke_input_callback(owl_display *display, owl_input_event type, owl_input *input) {
	if (!display || type < 0 || type > OWL_INPUT_EVENT_POINTER_MOTION) return false;

	bool handled = false;
	int count = display->input_callback_count[type];
	for (int i = 0; i < count; i++) {
		input_callback_entry *entry = &display->input_callbacks[type][i];
		if (entry->callback && entry->callback(display, input, entry->data)) {
			handled = true;
		}
	}
	return handled;
}

void owl_invoke_output_callback(owl_display *display, owl_output_event type, owl_output *output) {
	if (!display || type < 0 || type > OWL_OUTPUT_EVENT_MODE_CHANGE) return;

	int count = display->output_callback_count[type];
	for (int i = 0; i < count; i++) {
		output_callback_entry *entry = &display->output_callbacks[type][i];
		if (entry->callback) {
			entry->callback(display, output, entry->data);
		}
	}
}

void owl_invoke_layer_surface_callback(
        owl_display *display,
        owl_layer_surface_event type,
        owl_layer_surface *surface
    ) {
	if (!display || type < 0 || type > OWL_LAYER_SURFACE_EVENT_UNMAP) return;

	int count = display->layer_surface_callback_count[type];
	for (int i = 0; i < count; i++) {
		layer_surface_callback_entry *entry = &display->layer_surface_callbacks[type][i];
		if (entry->callback) {
			entry->callback(display, surface, entry->data);
		}
	}
}

void owl_invoke_workspace_callback(
        owl_display *display,
        owl_workspace_event type,
        owl_workspace *workspace
    ) {
	if (!display || type < 0 || type >= 3) return;

	int count = display->workspace_callback_count[type];
	for (int i = 0; i < count; i++) {
		workspace_callback_entry *entry = &display->workspace_callbacks[type][i];
		if (entry->callback) {
			entry->callback(display, workspace, entry->data);
		}
	}
}

void owl_invoke_gesture_callback(
        owl_display *display,
        owl_gesture_event type,
        owl_gesture *gesture
    ) {
	if (!display || type < 0 || type > OWL_GESTURE_SWIPE_END) return;

	int count = display->gesture_callback_count[type];
	for (int i = 0; i < count; i++) {
		gesture_callback_entry *entry = &display->gesture_callbacks[type][i];
		if (entry->callback) {
			entry->callback(display, gesture, entry->data);
		}
	}
}

static void shm_pool_unref(owl_shm_pool *pool) {
	if (--pool->ref_count > 0) return;
	if (pool->data) munmap(pool->data, pool->size);
	if (pool->fd >= 0) close(pool->fd);
	free(pool);
}

static void shm_pool_destroy_handler(struct wl_resource *resource) {
	owl_shm_pool *pool = wl_resource_get_user_data(resource);
	if (!pool) return;

	pool->resource = NULL;
	shm_pool_unref(pool);
}

void owl_screencopy_drop_buffer(owl_display *display, void *buffer) {
	if (!display || !buffer) return;

	for (int i = 0; i < display->screencopy_frame_count; i++) {
		owl_screencopy_frame *frame = display->screencopy_frames[i];
		if (!frame || (frame->buffer != buffer && frame->dmabuf != buffer)) {
			continue;
		}
		frame->buffer = NULL;
		frame->dmabuf = NULL;
		frame->state = OWL_SCREENCOPY_FRAME_PENDING;
		zwlr_screencopy_frame_v1_send_failed(frame->resource);
	}
}

static void shm_buffer_destroy_handler(struct wl_resource *resource) {
	owl_shm_buffer *buffer = wl_resource_get_user_data(resource);
	if (!buffer) return;

	if (buffer->pool) {
		owl_screencopy_drop_buffer(buffer->pool->display, buffer);
		shm_pool_unref(buffer->pool);
	}
	free(buffer);
}

static void shm_buffer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wl_buffer_interface buffer_interface = {
	.destroy = shm_buffer_destroy,
};

static void shm_pool_create_buffer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        int32_t offset,
        int32_t width,
        int32_t height,
        int32_t stride,
        uint32_t format
    ) {
	owl_shm_pool *pool = wl_resource_get_user_data(resource);
	if (!pool) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FD, "invalid pool");
		return;
	}

	if (offset < 0 || width <= 0 || height <= 0 || stride < width * 4) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_STRIDE, "invalid buffer parameters");
		return;
	}

	if (offset + stride * height > pool->size) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_STRIDE, "buffer extends past pool");
		return;
	}

	if (format != WL_SHM_FORMAT_ARGB8888 && format != WL_SHM_FORMAT_XRGB8888 &&
	    format != WL_SHM_FORMAT_ABGR8888 && format != WL_SHM_FORMAT_XBGR8888) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FORMAT, "unsupported format");
		return;
	}

	owl_shm_buffer *buffer = calloc(1, sizeof(owl_shm_buffer));
	if (!buffer) {
		wl_resource_post_no_memory(resource);
		return;
	}

	buffer->pool = pool;
	buffer->offset = offset;
	buffer->width = width;
	buffer->height = height;
	buffer->stride = stride;
	buffer->format = format;
	buffer->busy = false;

	pool->ref_count++;

	buffer->resource = wl_resource_create(client, &wl_buffer_interface, 1, id);
	if (!buffer->resource) {
		pool->ref_count--;
		free(buffer);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(buffer->resource, &buffer_interface, buffer, shm_buffer_destroy_handler);
}

static void shm_pool_destroy(struct wl_client *client, struct wl_resource *resource) {
	owl_shm_pool *pool = wl_resource_get_user_data(resource);
	if (pool) pool->resource = NULL;
	wl_resource_destroy(resource);
}

static void shm_pool_resize(struct wl_client *client, struct wl_resource *resource, int32_t size) {
	owl_shm_pool *pool = wl_resource_get_user_data(resource);
	if (!pool) return;

	if (size < pool->size) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FD, "cannot shrink pool");
		return;
	}

	void *new_data = mremap(pool->data, pool->size, size, MREMAP_MAYMOVE);
	if (new_data == MAP_FAILED) {
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FD, "failed to resize pool");
		return;
	}

	pool->data = new_data;
	pool->size = size;
}

static const struct wl_shm_pool_interface shm_pool_interface = {
	.create_buffer = shm_pool_create_buffer,
	.destroy = shm_pool_destroy,
	.resize = shm_pool_resize,
};

static void shm_create_pool(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        int32_t fd,
        int32_t size
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	if (size <= 0) {
		close(fd);
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FD, "invalid pool size");
		return;
	}

	owl_shm_pool *pool = calloc(1, sizeof(owl_shm_pool));
	if (!pool) {
		close(fd);
		wl_resource_post_no_memory(resource);
		return;
	}

	pool->display = display;
	pool->fd = fd;
	pool->size = size;
	pool->ref_count = 1;

	pool->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (pool->data == MAP_FAILED) {
		close(fd);
		free(pool);
		wl_resource_post_error(resource, WL_SHM_ERROR_INVALID_FD, "failed to mmap pool");
		return;
	}

	pool->resource = wl_resource_create(client, &wl_shm_pool_interface, 1, id);
	if (!pool->resource) {
		munmap(pool->data, size);
		close(fd);
		free(pool);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(pool->resource, &shm_pool_interface, pool, shm_pool_destroy_handler);
}

static const struct wl_shm_interface shm_interface = {
	.create_pool = shm_create_pool,
};

static void shm_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	struct wl_resource *resource = wl_resource_create(client, &wl_shm_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &shm_interface, display, NULL);
	wl_shm_send_format(resource, WL_SHM_FORMAT_ARGB8888);
	wl_shm_send_format(resource, WL_SHM_FORMAT_XRGB8888);
	wl_shm_send_format(resource, WL_SHM_FORMAT_ABGR8888);
	wl_shm_send_format(resource, WL_SHM_FORMAT_XBGR8888);
	wl_shm_send_format(resource, WL_SHM_FORMAT_XRGB8888);
}

static void surface_state_init(owl_surface_state *state) {
	memset(state, 0, sizeof(owl_surface_state));
	wl_list_init(&state->frame_callbacks);
}

static void surface_state_cleanup(owl_surface_state *state) {
	owl_frame_callback *callback, *tmp;
	wl_list_for_each_safe(callback, tmp, &state->frame_callbacks, link) {
		wl_list_remove(&callback->link);
		free(callback);
	}
}

static owl_window *find_window_for_surface(owl_display *display, owl_surface *surface);
static owl_layer_surface *find_layer_surface_for_surface(
        owl_display *display,
        owl_surface *surface
    );

typedef struct owl_region {
	struct wl_list ops;
} owl_region;

static void region_ops_clear(struct wl_list *ops) {
	owl_region_op *op, *tmp;
	wl_list_for_each_safe(op, tmp, ops, link) {
		wl_list_remove(&op->link);
		free(op);
	}
}

static void region_ops_append(
        struct wl_list *ops,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height,
        bool subtract
    ) {
	owl_region_op *op = calloc(1, sizeof(owl_region_op));
	if (!op) return;
	op->x = x;
	op->y = y;
	op->width = width;
	op->height = height;
	op->subtract = subtract;
	wl_list_insert(ops->prev, &op->link);
}

static void surface_destroy_handler(struct wl_resource *resource) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	owl_display *display = surface->display;
	if (surface->subsurface_resource) wl_resource_set_user_data(surface->subsurface_resource, NULL);

	owl_xwayland_surface_destroyed(display, surface);
	owl_idle_inhibitor_surface_destroyed(display, surface);
	owl_pointer_constraints_surface_destroyed(display, surface);
	owl_surface_release_dmabuf(surface);

	if (surface->parent) {
		wl_list_remove(&surface->child_link);
		surface->parent = NULL;
	}
	owl_surface *child, *child_tmp;
	wl_list_for_each_safe(child, child_tmp, &surface->children, child_link) {
		wl_list_remove(&child->child_link);
		child->parent = NULL;
	}

	owl_window *window = find_window_for_surface(display, surface);
	if (window) {
		window->surface = NULL;
		if (window->xdg_surface_resource)
			wl_resource_destroy(window->xdg_surface_resource);
	}

	owl_layer_surface *ls = find_layer_surface_for_surface(display, surface);
	if (ls) {
		ls->surface = NULL;
		if (ls->layer_surface_resource)
			wl_resource_destroy(ls->layer_surface_resource);
	}

	if (display->cursor_surface == surface)
		display->cursor_surface = NULL;
	if (display->keyboard_focus == surface)
		display->keyboard_focus = NULL;
	if (display->pointer_focus == surface)
		display->pointer_focus = NULL;

	if (display->current_drag.origin == surface ||
	    display->current_drag.icon == surface) {
		display->current_drag.origin = NULL;
		display->current_drag.icon = NULL;
		display->current_drag.focus = NULL;
		display->current_drag.active = false;
	}
	if (display->current_drag.focus == surface)
		display->current_drag.focus = NULL;

	if (surface->viewport)
		surface->viewport->surface = NULL;

	for (int i = 0; i < display->lock_surface_count; i++) {
		if (display->lock_surfaces[i]->surface == surface) {
			display->lock_surfaces[i]->surface = NULL;
		}
	}

	wl_list_remove(&surface->link);
	display->surface_count--;

	region_ops_clear(&surface->input_region);
	surface_state_cleanup(&surface->pending);
	surface_state_cleanup(&surface->current);
	free(surface);
}

static void surface_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void surface_attach(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *buffer_resource,
        int32_t x,
        int32_t y
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	if (!buffer_resource) {
		surface->pending.buffer = NULL;
		surface->pending.buffer_type = OWL_BUFFER_SHM;
	} else if (wl_resource_instance_of(buffer_resource, &wl_buffer_interface, &buffer_interface)) {
		surface->pending.buffer = wl_resource_get_user_data(buffer_resource);
		surface->pending.buffer_type = OWL_BUFFER_SHM;
	} else {
		surface->pending.buffer = wl_resource_get_user_data(buffer_resource);
		surface->pending.buffer_type = OWL_BUFFER_DMABUF;
	}
	surface->pending.buffer_x = x;
	surface->pending.buffer_y = y;
	surface->pending.buffer_attached = true;

	owl_window *w = find_window_for_surface(surface->display, surface);
	debug("ATTACH surface=%p window=%p app_id=%s buffer=%p offset=(%d,%d) type=%s\n",
	      (void *)surface, (void *)w,
	      (w && w->app_id) ? w->app_id : "?",
	      (void *)surface->pending.buffer, x, y,
	      surface->pending.buffer_type == OWL_BUFFER_DMABUF ? "dmabuf" : "shm");
}

static void surface_damage(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	surface->pending.damage_x = x;
	surface->pending.damage_y = y;
	surface->pending.damage_width = width;
	surface->pending.damage_height = height;
	surface->pending.has_damage = true;
}

static void surface_frame(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t callback_id
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	owl_frame_callback *callback = calloc(1, sizeof(owl_frame_callback));
	if (!callback) {
		wl_resource_post_no_memory(resource);
		return;
	}

	callback->resource = wl_resource_create(client, &wl_callback_interface, 1, callback_id);
	if (!callback->resource) {
		free(callback);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(callback->resource, NULL, callback, NULL);
	wl_list_insert(surface->pending.frame_callbacks.prev, &callback->link);
}

static void surface_set_opaque_region(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *region
    ) {
}

static void surface_set_input_region(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *region_resource
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	region_ops_clear(&surface->input_region);

	if (!region_resource) {
		surface->input_region_set = false;
		return;
	}

	surface->input_region_set = true;
	owl_region *region = wl_resource_get_user_data(region_resource);
	if (!region) return;

	owl_region_op *op;
	wl_list_for_each(op, &region->ops, link) {
		region_ops_append(&surface->input_region, op->x, op->y,
		                  op->width, op->height, op->subtract);
	}
}

static owl_window *find_window_for_surface(owl_display *display, owl_surface *surface) {
	owl_window *window;
	wl_list_for_each(window, &display->windows, link) {
		if (window->surface == surface) return window;
	}
	return NULL;
}

owl_window *owl_window_from_surface(owl_display *display, owl_surface *surface) {
	return find_window_for_surface(display, surface);
}

/**
 * no input region means input everywhere. ops apply in order so later rects win
 */
bool owl_surface_accepts_input(owl_surface *surface, double x, double y) {
	if (!surface->input_region_set) return true;

	bool inside = false;
	owl_region_op *op;
	wl_list_for_each(op, &surface->input_region, link) {
		if (x >= op->x && y >= op->y &&
		    x < op->x + op->width && y < op->y + op->height) {
			inside = !op->subtract;
		}
	}
	return inside;
}

owl_surface *owl_surface_tree_at(
        owl_surface *surface,
        double x,
        double y,
        double *local_x,
        double *local_y
    ) {
	owl_surface *child;
	wl_list_for_each(child, &surface->children, child_link) {
		owl_surface *hit = owl_surface_tree_at(child,
			x - child->sub_x, y - child->sub_y, local_x, local_y);
		if (hit) return hit;
	}

	int width = 0;
	int height = 0;
	if (surface->has_content) owl_surface_get_size(surface, &width, &height);

	float unscaled = owl_surface_unscaled_factor(surface);
	if (surface->has_content &&
	    x >= 0 && y >= 0 && x < width && y < height &&
	    owl_surface_accepts_input(surface, x * unscaled, y * unscaled)) {
		*local_x = x;
		*local_y = y;
		return surface;
	}
	return NULL;
}

static owl_layer_surface *find_layer_surface_for_surface(
        owl_display *display,
        owl_surface *surface
    ) {
	for (int i = 0; i < display->layer_surface_count; i++) {
		owl_layer_surface *ls = display->layer_surfaces[i];
		if (ls->surface == surface) return ls;
	}
	return NULL;
}

static void surface_commit(struct wl_client *client, struct wl_resource *resource) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	if (surface->pending.buffer_attached) {
		surface->current.buffer = surface->pending.buffer;
		surface->current.buffer_type = surface->pending.buffer_type;
		surface->current.buffer_x = surface->pending.buffer_x;
		surface->current.buffer_y = surface->pending.buffer_y;
		surface->pending.buffer_attached = false;
	}

	if (surface->pending.has_damage) {
		surface->current.damage_x = surface->pending.damage_x;
		surface->current.damage_y = surface->pending.damage_y;
		surface->current.damage_width = surface->pending.damage_width;
		surface->current.damage_height = surface->pending.damage_height;
		surface->current.has_damage = true;
		surface->pending.has_damage = false;
	}

	surface->current.viewport = surface->pending.viewport;
	surface->current.buffer_scale = surface->pending.buffer_scale;

	wl_list_insert_list(&surface->current.frame_callbacks, &surface->pending.frame_callbacks);
	wl_list_init(&surface->pending.frame_callbacks);

	owl_layer_surface *ls = find_layer_surface_for_surface(surface->display, surface);
	if (ls) owl_layer_surface_send_initial_configure(ls);

	if (surface->current.buffer) {
		static int pixel_debug = -1;
		if (pixel_debug == -1) pixel_debug = getenv("OWL_DEBUG_PIXELS") != NULL;
		if (pixel_debug && surface->current.buffer_type == OWL_BUFFER_SHM) {
			static int sampled = 0;
			owl_shm_buffer *sample_buffer = surface->current.buffer;
			if (sampled < 60 && sample_buffer->pool && sample_buffer->pool->data) {
				sampled++;
				uint8_t *pixels = (uint8_t *)sample_buffer->pool->data + sample_buffer->offset;
				int cx = sample_buffer->width / 2;
				int cy = sample_buffer->height / 2;
				uint8_t *center = pixels + cy * sample_buffer->stride + cx * 4;
				uint8_t *corner = pixels + 4 * sample_buffer->stride + 4 * 4;
				fprintf(stderr, "owl: pixels surface=%p %dx%d fmt=0x%x center=%02x%02x%02x%02x corner=%02x%02x%02x%02x\n",
				        (void *)surface, sample_buffer->width, sample_buffer->height,
				        sample_buffer->format,
				        center[0], center[1], center[2], center[3],
				        corner[0], corner[1], corner[2], corner[3]);
			}
		}

		owl_render_upload_texture(surface->display, surface);
		surface->has_content = true;

		owl_xwayland_surface_committed(surface->display, surface);

		owl_window *window = find_window_for_surface(surface->display, surface);
		if (window && window->xdg_toplevel_resource && !window->mapped) {
			if (window->width == 0 && window->height == 0) {
				owl_surface_get_size(surface, &window->width, &window->height);
			}
			debug("MAP   window=%p app_id=%s title=\"%s\" pos=(%d,%d) size=(%dx%d) "
			      "buffer=(%dx%d) geom=(%d,%d %dx%d) render_at=(%d,%d)\n",
			      (void *)window, window->app_id ? window->app_id : "?",
			      window->title ? window->title : "",
			      window->x, window->y, window->width, window->height,
			      surface->texture_width, surface->texture_height,
			      window->geometry_x, window->geometry_y,
			      window->geometry_width, window->geometry_height,
			      window->x, window->y);
			owl_window_map(window);
		} else if (window && window->popup && !window->mapped) {
			window->mapped = true;
			window->popup->mapped = true;
		}

		owl_layer_surface *layer_surface = find_layer_surface_for_surface(surface->display, surface);
		if (layer_surface && !layer_surface->mapped) {
			layer_surface->mapped = true;
			owl_invoke_layer_surface_callback(surface->display, OWL_LAYER_SURFACE_EVENT_MAP, layer_surface);
			if (layer_surface->keyboard_interactivity == OWL_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
				owl_seat_set_keyboard_focus(surface->display, surface);
			}
		}

		for (int i = 0; i < surface->display->output_count; i++) {
			owl_render_frame(surface->display, surface->display->outputs[i]);
		}
	}
}

static void surface_set_buffer_transform(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t transform
    ) {
}

static void surface_set_buffer_scale(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t scale
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	if (scale < 1) {
		wl_resource_post_error(resource, WL_SURFACE_ERROR_INVALID_SCALE, "buffer scale must be positive");
		return;
	}
	surface->pending.buffer_scale = scale;
}

static void surface_damage_buffer(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	surface_damage(client, resource, x, y, width, height);
}

static void surface_offset(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y
    ) {
}

static const struct wl_surface_interface surface_interface = {
	.destroy = surface_destroy,
	.attach = surface_attach,
	.damage = surface_damage,
	.frame = surface_frame,
	.set_opaque_region = surface_set_opaque_region,
	.set_input_region = surface_set_input_region,
	.commit = surface_commit,
	.set_buffer_transform = surface_set_buffer_transform,
	.set_buffer_scale = surface_set_buffer_scale,
	.damage_buffer = surface_damage_buffer,
	.offset = surface_offset,
};

static void compositor_create_surface(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_surface *surface = calloc(1, sizeof(owl_surface));
	if (!surface) {
		wl_resource_post_no_memory(resource);
		return;
	}

	surface->display = display;
	surface_state_init(&surface->pending);
	surface_state_init(&surface->current);
	wl_list_init(&surface->children);
	wl_list_init(&surface->input_region);

	uint32_t version = wl_resource_get_version(resource);
	surface->resource = wl_resource_create(client, &wl_surface_interface, version, id);
	if (!surface->resource) {
		free(surface);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(surface->resource, &surface_interface, surface, surface_destroy_handler);
	wl_list_insert(&display->surfaces, &surface->link);
	display->surface_count++;
}

static void region_destroy_handler(struct wl_resource *resource) {
	owl_region *region = wl_resource_get_user_data(resource);
	if (!region) return;
	region_ops_clear(&region->ops);
	free(region);
}

static void region_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void region_add(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	owl_region *region = wl_resource_get_user_data(resource);
	if (!region) return;
	region_ops_append(&region->ops, x, y, width, height, false);
}

static void region_subtract(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	owl_region *region = wl_resource_get_user_data(resource);
	if (!region) return;
	region_ops_append(&region->ops, x, y, width, height, true);
}

static const struct wl_region_interface region_interface = {
	.destroy = region_destroy,
	.add = region_add,
	.subtract = region_subtract,
};

static void compositor_create_region(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_region *region = calloc(1, sizeof(owl_region));
	if (!region) {
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_list_init(&region->ops);

	struct wl_resource *region_resource = wl_resource_create(client, &wl_region_interface, 1, id);
	if (!region_resource) {
		free(region);
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(region_resource, &region_interface, region, region_destroy_handler);
}

static const struct wl_compositor_interface compositor_interface = {
	.create_surface = compositor_create_surface,
	.create_region = compositor_create_region,
};

static void compositor_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 6 ? version : 6;

	struct wl_resource *resource = wl_resource_create(client, &wl_compositor_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &compositor_interface, display, NULL);
}

static void subsurface_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}
static void subsurface_set_position(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y
    ) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->sub_x = x;
	surface->sub_y = y;
}
static void subsurface_place_above(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *sibling
    ) {
}
static void subsurface_place_below(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *sibling
    ) {
}
static void subsurface_set_sync(struct wl_client *client, struct wl_resource *resource) {
}
static void subsurface_set_desync(struct wl_client *client, struct wl_resource *resource) {
}

static void subsurface_destroy_handler(struct wl_resource *resource) {
	owl_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->subsurface_resource = NULL;
	if (surface->parent) {
		wl_list_remove(&surface->child_link);
		surface->parent = NULL;
	}
	surface->sub_x = 0;
	surface->sub_y = 0;
}

static const struct wl_subsurface_interface subsurface_interface = {
	.destroy = subsurface_destroy,
	.set_position = subsurface_set_position,
	.place_above = subsurface_place_above,
	.place_below = subsurface_place_below,
	.set_sync = subsurface_set_sync,
	.set_desync = subsurface_set_desync,
};

static void subcompositor_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void subcompositor_get_subsurface(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource,
        struct wl_resource *parent_resource
    ) {
	owl_surface *surface = owl_surface_from_resource(surface_resource);
	owl_surface *parent = owl_surface_from_resource(parent_resource);

	struct wl_resource *subsurface_resource = wl_resource_create(client, &wl_subsurface_interface, 1, id);
	if (!subsurface_resource) {
		wl_resource_post_no_memory(resource);
		return;
	}

	if (surface && parent && !surface->parent) {
		surface->parent = parent;
		wl_list_insert(&parent->children, &surface->child_link);
	}

	wl_resource_set_implementation(subsurface_resource, &subsurface_interface,
	                               surface, subsurface_destroy_handler);
	if (surface) surface->subsurface_resource = subsurface_resource;
}

static const struct wl_subcompositor_interface subcompositor_interface = {
	.destroy = subcompositor_destroy,
	.get_subsurface = subcompositor_get_subsurface,
};

static void subcompositor_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client, &wl_subcompositor_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &subcompositor_interface, NULL, NULL);
}

/**
 * works for both wl_data_source and data-control sources
 */
void owl_data_source_send(owl_data_source *source, const char *mime_type, int fd) {
	if (!source || !source->resource) return;
	if (source->control) ext_data_control_source_v1_send_send(source->resource, mime_type, fd);
	else wl_data_source_send_send(source->resource, mime_type, fd);
}

static void data_source_cancel(owl_data_source *source) {
	if (!source || !source->resource) return;
	if (source->control) ext_data_control_source_v1_send_cancelled(source->resource);
	else wl_data_source_send_cancelled(source->resource);
}

/**
 * detaches its offers and clears it as the selection/drag source
 */
void owl_data_source_release(owl_data_source *source) {
	owl_display *display = source->display;
	bool was_selection = display->clipboard_source == source;

	if (was_selection) {
		display->clipboard_source = NULL;
	}

	if (display->current_drag.source == source) {
		owl_drag_cancel(display);
	}

	owl_data_offer *offer, *tmp;
	wl_list_for_each_safe(offer, tmp, &source->offers, link) {
		offer->source = NULL;
		wl_list_remove(&offer->link);
		wl_list_init(&offer->link);
	}

	for (int i = 0; i < source->mime_type_count; i++) {
		free(source->mime_types[i]);
	}
	free(source);

	if (was_selection) owl_data_control_send_selection(display);
}

static void data_source_destroy_handler(struct wl_resource *resource) {
	owl_data_source *source = wl_resource_get_user_data(resource);
	if (source) owl_data_source_release(source);
}

static void data_source_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void data_source_offer(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type
    ) {
	owl_data_source *source = wl_resource_get_user_data(resource);
	if (!source || source->mime_type_count >= OWL_MAX_MIME_TYPES) return;

	source->mime_types[source->mime_type_count++] = strdup(mime_type);
}

static void data_source_set_actions(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t dnd_actions
    ) {
	owl_data_source *source = wl_resource_get_user_data(resource);
	if (!source) return;

	source->dnd_actions = dnd_actions;
	source->actions_set = true;
}

static const struct wl_data_source_interface data_source_impl = {
	.offer = data_source_offer,
	.destroy = data_source_destroy,
	.set_actions = data_source_set_actions,
};

static void data_offer_destroy_handler(struct wl_resource *resource) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer) return;

	owl_display *display = offer->display;
	if (display->current_drag.offer == offer) {
		display->current_drag.offer = NULL;
	}
	if (offer->source) {
		wl_list_remove(&offer->link);
	}
	free(offer);
}

static void data_offer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void data_offer_accept(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial,
        const char *mime_type
    ) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer || !offer->source || offer->source->control) return;

	if (mime_type) {
		wl_data_source_send_target(offer->source->resource, mime_type);
	}
}

static void data_offer_receive(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type,
        int32_t fd
    ) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer || !offer->source || !offer->source->resource) {
		close(fd);
		return;
	}

	owl_data_source_send(offer->source, mime_type, fd);
	close(fd);
}

static void data_offer_finish(struct wl_client *client, struct wl_resource *resource) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer || !offer->source || offer->source->control) return;

	if (offer->source->resource) {
		wl_data_source_send_dnd_finished(offer->source->resource);
	}
}

static uint32_t negotiate_dnd_action(
        uint32_t source_actions,
        uint32_t offer_actions,
        uint32_t preferred
    ) {
	uint32_t available = source_actions & offer_actions;
	if (!available) return WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;

	if (preferred && (available & preferred)) return preferred;
	if (available & WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY)
		return WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY;
	if (available & WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE)
		return WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE;
	if (available & WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK)
		return WL_DATA_DEVICE_MANAGER_DND_ACTION_ASK;
	return WL_DATA_DEVICE_MANAGER_DND_ACTION_NONE;
}

static void data_offer_set_actions(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t dnd_actions,
        uint32_t preferred_action
    ) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer) return;

	offer->dnd_actions = dnd_actions;
	offer->preferred_dnd_action = preferred_action;

	if (offer->source && !offer->source->control && offer->source->actions_set) {
		uint32_t action = negotiate_dnd_action(offer->source->dnd_actions,
			dnd_actions, preferred_action);
		offer->source->current_dnd_action = action;

		if (wl_resource_get_version(resource) >= WL_DATA_OFFER_ACTION_SINCE_VERSION) {
			wl_data_offer_send_action(resource, action);
		}
		if (offer->source->resource &&
		    wl_resource_get_version(offer->source->resource) >= WL_DATA_SOURCE_ACTION_SINCE_VERSION) {
			wl_data_source_send_action(offer->source->resource, action);
		}
	}
}

static const struct wl_data_offer_interface data_offer_impl = {
	.accept = data_offer_accept,
	.receive = data_offer_receive,
	.destroy = data_offer_destroy,
	.finish = data_offer_finish,
	.set_actions = data_offer_set_actions,
};

static owl_data_offer *create_data_offer(
        owl_display *display,
        struct wl_resource *device_resource,
        owl_data_source *source
    ) {
	owl_data_offer *offer = calloc(1, sizeof(owl_data_offer));
	if (!offer) return NULL;

	offer->display = display;
	offer->source = source;
	wl_list_insert(&source->offers, &offer->link);

	uint32_t version = wl_resource_get_version(device_resource);
	offer->resource = wl_resource_create(wl_resource_get_client(device_resource),
		&wl_data_offer_interface, version, 0);
	if (!offer->resource) {
		wl_list_remove(&offer->link);
		free(offer);
		return NULL;
	}

	wl_resource_set_implementation(offer->resource, &data_offer_impl, offer, data_offer_destroy_handler);

	wl_data_device_send_data_offer(device_resource, offer->resource);

	for (int i = 0; i < source->mime_type_count; i++) {
		wl_data_offer_send_offer(offer->resource, source->mime_types[i]);
	}

	if (version >= WL_DATA_OFFER_SOURCE_ACTIONS_SINCE_VERSION && source->actions_set) {
		wl_data_offer_send_source_actions(offer->resource, source->dnd_actions);
	}

	return offer;
}

static void data_device_destroy_handler(struct wl_resource *resource) {
	owl_data_device *device = wl_resource_get_user_data(resource);
	if (!device) return;
	wl_list_remove(&device->link);
	free(device);
}

static void data_device_start_drag(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *source_resource,
        struct wl_resource *origin_resource,
        struct wl_resource *icon_resource,
        uint32_t serial
    ) {
	owl_data_device *device = wl_resource_get_user_data(resource);
	if (!device) return;

	owl_display *display = device->display;
	owl_data_source *source = source_resource ? wl_resource_get_user_data(source_resource) : NULL;
	owl_surface *origin = origin_resource ? owl_surface_from_resource(origin_resource) : NULL;
	owl_surface *icon = icon_resource ? owl_surface_from_resource(icon_resource) : NULL;

	owl_drag_start(display, source, origin, icon, serial);
}

static void data_device_set_selection(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *source_resource,
        uint32_t serial
    ) {
	owl_data_device *device = wl_resource_get_user_data(resource);
	if (!device) return;

	owl_display *display = device->display;
	owl_data_source *source = source_resource ? wl_resource_get_user_data(source_resource) : NULL;

	display->clipboard_serial = serial;
	owl_selection_set(display, source);
}

static void data_device_release(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wl_data_device_interface data_device_impl = {
	.start_drag = data_device_start_drag,
	.set_selection = data_device_set_selection,
	.release = data_device_release,
};

static void data_device_manager_create_data_source(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_data_source *source = calloc(1, sizeof(owl_data_source));
	if (!source) {
		wl_resource_post_no_memory(resource);
		return;
	}

	source->display = display;
	wl_list_init(&source->offers);
	uint32_t version = wl_resource_get_version(resource);
	source->resource = wl_resource_create(client, &wl_data_source_interface, version, id);
	if (!source->resource) {
		free(source);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(source->resource, &data_source_impl, source, data_source_destroy_handler);
}

static void data_device_manager_get_data_device(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *seat
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_data_device *device = calloc(1, sizeof(owl_data_device));
	if (!device) {
		wl_resource_post_no_memory(resource);
		return;
	}

	device->display = display;
	device->client = client;
	uint32_t version = wl_resource_get_version(resource);
	device->resource = wl_resource_create(client, &wl_data_device_interface, version, id);
	if (!device->resource) {
		free(device);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(device->resource, &data_device_impl, device, data_device_destroy_handler);
	wl_list_insert(&display->data_devices, &device->link);
}

static const struct wl_data_device_manager_interface data_device_manager_impl = {
	.create_data_source = data_device_manager_create_data_source,
	.get_data_device = data_device_manager_get_data_device,
};

static void data_device_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 3 ? version : 3;
	struct wl_resource *resource = wl_resource_create(client, &wl_data_device_manager_interface,
	                                                  bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &data_device_manager_impl, display, NULL);
}

void owl_selection_send_offer(owl_display *display, struct wl_client *client) {
	if (!display->clipboard_source) {
		owl_data_device *dev;
		wl_list_for_each(dev, &display->data_devices, link) {
			if (dev->client == client) {
				wl_data_device_send_selection(dev->resource, NULL);
			}
		}
		return;
	}

	owl_data_device *dev;
	wl_list_for_each(dev, &display->data_devices, link) {
		if (dev->client == client) {
			owl_data_offer *offer = create_data_offer(display, dev->resource, display->clipboard_source);
			if (offer) {
				wl_data_device_send_selection(dev->resource, offer->resource);
			}
		}
	}
}

/**
 * cancels the old source, offers the new one to the focused client and
 * to data-control devices
 */
void owl_selection_set(owl_display *display, owl_data_source *source) {
	owl_data_source *old = display->clipboard_source;
	if (old && old != source) data_source_cancel(old);

	display->clipboard_source = source;

	if (display->keyboard_focus) {
		struct wl_client *focus_client = wl_resource_get_client(display->keyboard_focus->resource);
		owl_selection_send_offer(display, focus_client);
	}
	owl_data_control_send_selection(display);
}

void owl_selection_init(owl_display *display) {
	wl_list_init(&display->data_devices);
	display->clipboard_source = NULL;
}

void owl_drag_start(
        owl_display *display,
        owl_data_source *source,
        owl_surface *origin,
        owl_surface *icon,
        uint32_t serial
    ) {
	if (display->current_drag.active) {
		owl_drag_cancel(display);
	}

	display->current_drag.display = display;
	display->current_drag.source = source;
	display->current_drag.origin = origin;
	display->current_drag.icon = icon;
	display->current_drag.serial = serial;
	display->current_drag.focus = NULL;
	display->current_drag.offer = NULL;
	display->current_drag.x = display->pointer_x;
	display->current_drag.y = display->pointer_y;
	display->current_drag.active = true;
}

void owl_drag_update(owl_display *display, double x, double y) {
	if (!display->current_drag.active) return;

	display->current_drag.x = x;
	display->current_drag.y = y;

	owl_surface *target = display->pointer_focus;

	if (target != display->current_drag.focus) {
		if (display->current_drag.focus && display->current_drag.offer) {
			owl_data_device *dev;
			wl_list_for_each(dev, &display->data_devices, link) {
				if (dev->client == wl_resource_get_client(display->current_drag.focus->resource)) {
					wl_data_device_send_leave(dev->resource);
					break;
				}
			}
		}

		display->current_drag.focus = target;
		display->current_drag.offer = NULL;

		if (target && display->current_drag.source) {
			struct wl_client *target_client = wl_resource_get_client(target->resource);
			owl_data_device *dev;
			wl_list_for_each(dev, &display->data_devices, link) {
				if (dev->client == target_client) {
					owl_data_offer *offer = create_data_offer(display, dev->resource,
						display->current_drag.source);
					if (offer) {
						display->current_drag.offer = offer;
						uint32_t serial = wl_display_next_serial(display->wayland_display);
						wl_data_device_send_enter(dev->resource, serial,
							target->resource, wl_fixed_from_double(x), wl_fixed_from_double(y),
							offer->resource);
					}
					break;
				}
			}
		}
	} else if (target && display->current_drag.offer) {
		owl_data_device *dev;
		wl_list_for_each(dev, &display->data_devices, link) {
			if (dev->client == wl_resource_get_client(target->resource)) {
				uint32_t time = (uint32_t)(display->current_drag.x);
				wl_data_device_send_motion(dev->resource, time,
					wl_fixed_from_double(x), wl_fixed_from_double(y));
				break;
			}
		}
	}
}

void owl_drag_drop(owl_display *display) {
	if (!display->current_drag.active) return;

	if (display->current_drag.focus && display->current_drag.offer) {
		struct wl_client *client = wl_resource_get_client(display->current_drag.focus->resource);
		owl_data_device *dev;
		wl_list_for_each(dev, &display->data_devices, link) {
			if (dev->client == client) {
				wl_data_device_send_drop(dev->resource);
				break;
			}
		}

		if (display->current_drag.source && display->current_drag.source->resource) {
			wl_data_source_send_dnd_drop_performed(display->current_drag.source->resource);
		}
	} else {
		owl_drag_cancel(display);
		return;
	}

	display->current_drag.active = false;
	display->current_drag.source = NULL;
	display->current_drag.origin = NULL;
	display->current_drag.icon = NULL;
	display->current_drag.focus = NULL;
	display->current_drag.offer = NULL;
}

void owl_drag_cancel(owl_display *display) {
	if (!display->current_drag.active) return;

	if (display->current_drag.focus) {
		struct wl_client *client = wl_resource_get_client(display->current_drag.focus->resource);
		owl_data_device *dev;
		wl_list_for_each(dev, &display->data_devices, link) {
			if (dev->client == client) {
				wl_data_device_send_leave(dev->resource);
				break;
			}
		}
	}

	if (display->current_drag.source && display->current_drag.source->resource) {
		wl_data_source_send_cancelled(display->current_drag.source->resource);
	}

	display->current_drag.active = false;
	display->current_drag.source = NULL;
	display->current_drag.origin = NULL;
	display->current_drag.icon = NULL;
	display->current_drag.focus = NULL;
	display->current_drag.offer = NULL;
}

void owl_surface_init(owl_display *display) {
	wl_list_init(&display->surfaces);
	wl_list_init(&display->output_resources);
	wl_list_init(&display->xdg_output_resources);
	owl_selection_init(display);

	display->compositor_global = wl_global_create(display->wayland_display,
		&wl_compositor_interface, 6, display, compositor_bind);

	display->shm_global = wl_global_create(display->wayland_display,
		&wl_shm_interface, 1, display, shm_bind);

	display->subcompositor_global = wl_global_create(display->wayland_display,
		&wl_subcompositor_interface, 1, display, subcompositor_bind);

	display->data_device_manager_global = wl_global_create(display->wayland_display,
		&wl_data_device_manager_interface, 3, display, data_device_manager_bind);
}

void owl_surface_cleanup(owl_display *display) {
	owl_surface *surface, *tmp;
	wl_list_for_each_safe(surface, tmp, &display->surfaces, link) {
		wl_resource_destroy(surface->resource);
	}

	if (display->data_device_manager_global) {
		wl_global_destroy(display->data_device_manager_global);
		display->data_device_manager_global = NULL;
	}
	if (display->subcompositor_global) {
		wl_global_destroy(display->subcompositor_global);
		display->subcompositor_global = NULL;
	}
	if (display->shm_global) {
		wl_global_destroy(display->shm_global);
		display->shm_global = NULL;
	}
	if (display->compositor_global) {
		wl_global_destroy(display->compositor_global);
		display->compositor_global = NULL;
	}
}

owl_surface *owl_surface_from_resource(struct wl_resource *resource) {
	if (!resource) return NULL;
	return wl_resource_get_user_data(resource);
}

void owl_surface_send_frame_done(owl_display *display, uint32_t time) {
	owl_surface *surface;
	wl_list_for_each(surface, &display->surfaces, link) {
		owl_frame_callback *callback, *tmp;
		wl_list_for_each_safe(callback, tmp, &surface->current.frame_callbacks, link) {
			wl_callback_send_done(callback->resource, time);
			wl_resource_destroy(callback->resource);
			wl_list_remove(&callback->link);
			free(callback);
		}
	}
}

owl_window **owl_display_get_windows(owl_display *display, int *count) {
	if (!display || !count) {
		if (count) *count = 0;
		return NULL;
	}

	*count = display->window_count;
	if (display->window_count == 0) return NULL;

	static owl_window *window_array[OWL_MAX_WINDOWS];
	int index = 0;

	owl_window *window;
	wl_list_for_each(window, &display->windows, link) {
		if (index < OWL_MAX_WINDOWS && window->mapped) {
			window_array[index++] = window;
		}
	}

	*count = index;
	return window_array;
}

void owl_window_focus(owl_window *window) {
	if (!window) return;

	if (window->display->popup_grab &&
	    owl_popup_root_window(window->display->popup_grab) != window) {
		owl_popup_dismiss_grab(window->display);
	}

	owl_window *other;
	wl_list_for_each(other, &window->display->windows, link) {
		if (other->focused && other != window) {
			other->focused = false;
			owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_UNFOCUS, other);
			owl_xdg_toplevel_send_configure(other, other->width, other->height);
			owl_foreign_toplevel_update_state(window->display, other);
		}
	}

	window->focused = true;
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_FOCUS, window);
	owl_xdg_toplevel_send_configure(window, window->width, window->height);
	owl_foreign_toplevel_update_state(window->display, window);

	if (window->xwayland) {
		owl_xwayland_window_focus(window);
	}

	if (window->surface && !window->display->popup_grab) {
		owl_seat_set_keyboard_focus(window->display, window->surface);
	}
}

void owl_window_raise(owl_window *window) {
	if (!window) return;
	wl_list_remove(&window->link);
	wl_list_insert(&window->display->windows, &window->link);
}

void owl_layer_surface_get_origin(owl_layer_surface *ls, int *x, int *y) {
	*x = 0;
	*y = 0;
	if (!ls) return;

	owl_display *display = ls->display;
	owl_output *output = ls->output;
	if (!output && display && display->output_count > 0) output = display->outputs[0];
	if (!output) return;

	int surf_w = ls->configured_width;
	int surf_h = ls->configured_height;
	if (ls->surface && ls->surface->has_content) {
		owl_surface_get_size(ls->surface, &surf_w, &surf_h);
	}

	uint32_t both_horiz = OWL_ANCHOR_LEFT | OWL_ANCHOR_RIGHT;
	uint32_t both_vert = OWL_ANCHOR_TOP | OWL_ANCHOR_BOTTOM;

	if ((ls->anchor & both_horiz) == both_horiz) {
		*x = (output->width - surf_w) / 2;
	} else if (ls->anchor & OWL_ANCHOR_LEFT) {
		*x = ls->margin_left;
	} else if (ls->anchor & OWL_ANCHOR_RIGHT) {
		*x = output->width - surf_w - ls->margin_right;
	} else {
		*x = (output->width - surf_w) / 2;
	}

	if ((ls->anchor & both_vert) == both_vert) {
		*y = (output->height - surf_h) / 2;
	} else if (ls->anchor & OWL_ANCHOR_TOP) {
		*y = ls->margin_top;
	} else if (ls->anchor & OWL_ANCHOR_BOTTOM) {
		*y = output->height - surf_h - ls->margin_bottom;
	} else {
		*y = (output->height - surf_h) / 2;
	}

	*x += output->x;
	*y += output->y;
}

void owl_window_move(owl_window *window, int new_x, int new_y) {
	if (!window) return;
	window->x = new_x;
	window->y = new_y;
	if (window->xwayland) {
		owl_xwayland_window_configure(window, new_x, new_y, window->width, window->height);
	}
}

void owl_window_resize(owl_window *window, int width, int height) {
	if (!window) return;
	if (window->xwayland) {
		window->width = width;
		window->height = height;
		owl_xwayland_window_configure(window, window->x, window->y, width, height);
		return;
	}
	owl_xdg_toplevel_send_configure(window, width, height);
}

void owl_window_close(owl_window *window) {
	if (!window) return;
	if (window->xwayland) {
		owl_xwayland_window_close(window);
		return;
	}
	owl_xdg_toplevel_send_close(window);
}

void owl_window_set_fullscreen(owl_window *window, bool fullscreen) {
	if (!window) return;
	window->fullscreen = fullscreen;
	if (window->xwayland) owl_xwayland_window_set_fullscreen(window, fullscreen);
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_FULLSCREEN, window);
	owl_foreign_toplevel_update_state(window->display, window);
}

void owl_window_set_tiled(owl_window *window, bool tiled) {
	if (!window) return;
	window->tiled = tiled;
}

static struct wl_global *xdg_wm_base_global = NULL;

static void xdg_toplevel_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void xdg_toplevel_set_parent(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *parent
    ) {
}

static void xdg_toplevel_set_title(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *title
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	free(window->title);
	window->title = title ? strdup(title) : NULL;
	debug("TITLE window=%p app_id=%s title=\"%s\"\n",
	      (void *)window, window->app_id ? window->app_id : "?",
	      title ? title : "");
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_TITLE_CHANGE, window);
	owl_foreign_toplevel_update_title(window->display, window);
}

static void xdg_toplevel_set_app_id(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *app_id
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	free(window->app_id);
	window->app_id = app_id ? strdup(app_id) : NULL;
	debug("APPID window=%p app_id=\"%s\"\n", (void *)window, app_id ? app_id : "");
	owl_foreign_toplevel_update_app_id(window->display, window);
}

static void xdg_toplevel_show_window_menu(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *seat,
        uint32_t serial,
        int32_t x,
        int32_t y
    ) {
}

static void xdg_toplevel_move(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *seat,
        uint32_t serial
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_REQUEST_MOVE, window);
}

static void xdg_toplevel_resize(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *seat,
        uint32_t serial,
        uint32_t edges
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;
	window->resize_edges = edges;
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_REQUEST_RESIZE, window);
}

static void xdg_toplevel_set_max_size(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t width,
        int32_t height
    ) {
}

static void xdg_toplevel_set_min_size(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t width,
        int32_t height
    ) {
}

static void xdg_toplevel_set_maximized(struct wl_client *client, struct wl_resource *resource) {
}

static void xdg_toplevel_unset_maximized(struct wl_client *client, struct wl_resource *resource) {
}

static void xdg_toplevel_set_fullscreen(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *output
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	window->fullscreen = true;
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_FULLSCREEN, window);
}

static void xdg_toplevel_unset_fullscreen(struct wl_client *client, struct wl_resource *resource) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	window->fullscreen = false;
	owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_FULLSCREEN, window);
}

static void xdg_toplevel_set_minimized(struct wl_client *client, struct wl_resource *resource) {
}

static const struct xdg_toplevel_interface toplevel_interface = {
	.destroy = xdg_toplevel_destroy,
	.set_parent = xdg_toplevel_set_parent,
	.set_title = xdg_toplevel_set_title,
	.set_app_id = xdg_toplevel_set_app_id,
	.show_window_menu = xdg_toplevel_show_window_menu,
	.move = xdg_toplevel_move,
	.resize = xdg_toplevel_resize,
	.set_max_size = xdg_toplevel_set_max_size,
	.set_min_size = xdg_toplevel_set_min_size,
	.set_maximized = xdg_toplevel_set_maximized,
	.unset_maximized = xdg_toplevel_unset_maximized,
	.set_fullscreen = xdg_toplevel_set_fullscreen,
	.unset_fullscreen = xdg_toplevel_unset_fullscreen,
	.set_minimized = xdg_toplevel_set_minimized,
};

static void xdg_toplevel_destroy_handler(struct wl_resource *resource) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;
	window->xdg_toplevel_resource = NULL;
}

static void send_toplevel_configure(owl_window *window) {
	struct wl_array states;
	wl_array_init(&states);

	if (window->focused) {
		uint32_t *state = wl_array_add(&states, sizeof(uint32_t));
		*state = XDG_TOPLEVEL_STATE_ACTIVATED;
	}

	if (window->fullscreen) {
		uint32_t *state = wl_array_add(&states, sizeof(uint32_t));
		*state = XDG_TOPLEVEL_STATE_FULLSCREEN;
	}

	if (window->tiled) {
		uint32_t *s;
		s = wl_array_add(&states, sizeof(uint32_t));
		*s = XDG_TOPLEVEL_STATE_TILED_LEFT;
		s = wl_array_add(&states, sizeof(uint32_t));
		*s = XDG_TOPLEVEL_STATE_TILED_RIGHT;
		s = wl_array_add(&states, sizeof(uint32_t));
		*s = XDG_TOPLEVEL_STATE_TILED_TOP;
		s = wl_array_add(&states, sizeof(uint32_t));
		*s = XDG_TOPLEVEL_STATE_TILED_BOTTOM;
	}

	xdg_toplevel_send_configure(window->xdg_toplevel_resource,
	                            window->width, window->height, &states);
	debug("CFG-SEND window=%p app_id=%s size=(%dx%d) focused=%d fullscreen=%d tiled=%d\n",
	      (void *)window, window->app_id ? window->app_id : "?",
	      window->width, window->height,
	      window->focused, window->fullscreen, window->tiled);
	wl_array_release(&states);
}

static void xdg_surface_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void xdg_surface_get_toplevel(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	uint32_t version = wl_resource_get_version(resource);
	window->xdg_toplevel_resource = wl_resource_create(client, &xdg_toplevel_interface, version, id);
	if (!window->xdg_toplevel_resource) {
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(window->xdg_toplevel_resource, &toplevel_interface,
	                               window, xdg_toplevel_destroy_handler);

	send_toplevel_configure(window);
	static uint32_t configure_serial = 1;
	window->pending_serial = configure_serial;
	window->pending_configure = true;
	xdg_surface_send_configure(window->xdg_surface_resource, configure_serial++);
}

static uint32_t popup_configure_serial = 1;

static void positioner_anchor_point(
        const owl_positioner *p,
        uint32_t anchor,
        int *ax,
        int *ay
    ) {
	*ax = p->anchor_x;
	*ay = p->anchor_y;

	switch (anchor) {
	case XDG_POSITIONER_ANCHOR_LEFT:
	case XDG_POSITIONER_ANCHOR_TOP_LEFT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
		break;
	case XDG_POSITIONER_ANCHOR_RIGHT:
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
		*ax += p->anchor_width;
		break;
	default:
		*ax += p->anchor_width / 2;
		break;
	}

	switch (anchor) {
	case XDG_POSITIONER_ANCHOR_TOP:
	case XDG_POSITIONER_ANCHOR_TOP_LEFT:
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT:
		break;
	case XDG_POSITIONER_ANCHOR_BOTTOM:
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT:
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT:
		*ay += p->anchor_height;
		break;
	default:
		*ay += p->anchor_height / 2;
		break;
	}
}

static void positioner_place(
        const owl_positioner *p,
        uint32_t anchor,
        uint32_t gravity,
        int width,
        int height,
        int *x,
        int *y
    ) {
	int ax, ay;
	positioner_anchor_point(p, anchor, &ax, &ay);

	switch (gravity) {
	case XDG_POSITIONER_GRAVITY_LEFT:
	case XDG_POSITIONER_GRAVITY_TOP_LEFT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
		*x = ax - width;
		break;
	case XDG_POSITIONER_GRAVITY_RIGHT:
	case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
		*x = ax;
		break;
	default:
		*x = ax - width / 2;
		break;
	}

	switch (gravity) {
	case XDG_POSITIONER_GRAVITY_TOP:
	case XDG_POSITIONER_GRAVITY_TOP_LEFT:
	case XDG_POSITIONER_GRAVITY_TOP_RIGHT:
		*y = ay - height;
		break;
	case XDG_POSITIONER_GRAVITY_BOTTOM:
	case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT:
	case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT:
		*y = ay;
		break;
	default:
		*y = ay - height / 2;
		break;
	}

	*x += p->offset_x;
	*y += p->offset_y;
}

/**
 * anchor and gravity share numbering in xdg-shell so one table does both
 */
static uint32_t flip_x(uint32_t v) {
	switch (v) {
	case XDG_POSITIONER_ANCHOR_LEFT: return XDG_POSITIONER_ANCHOR_RIGHT;
	case XDG_POSITIONER_ANCHOR_RIGHT: return XDG_POSITIONER_ANCHOR_LEFT;
	case XDG_POSITIONER_ANCHOR_TOP_LEFT: return XDG_POSITIONER_ANCHOR_TOP_RIGHT;
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT: return XDG_POSITIONER_ANCHOR_TOP_LEFT;
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT: return XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT;
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT: return XDG_POSITIONER_ANCHOR_BOTTOM_LEFT;
	default: return v;
	}
}

static uint32_t flip_y(uint32_t v) {
	switch (v) {
	case XDG_POSITIONER_ANCHOR_TOP: return XDG_POSITIONER_ANCHOR_BOTTOM;
	case XDG_POSITIONER_ANCHOR_BOTTOM: return XDG_POSITIONER_ANCHOR_TOP;
	case XDG_POSITIONER_ANCHOR_TOP_LEFT: return XDG_POSITIONER_ANCHOR_BOTTOM_LEFT;
	case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT: return XDG_POSITIONER_ANCHOR_TOP_LEFT;
	case XDG_POSITIONER_ANCHOR_TOP_RIGHT: return XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT;
	case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT: return XDG_POSITIONER_ANCHOR_TOP_RIGHT;
	default: return v;
	}
}

static void popup_parent_origin(owl_popup *popup, int *x, int *y) {
	if (popup->parent_popup) {
		owl_popup_get_position(popup->parent_popup, x, y);
	} else if (popup->parent_window) {
		*x = popup->parent_window->x;
		*y = popup->parent_window->y;
	} else if (popup->parent_layer) {
		owl_layer_surface_get_origin(popup->parent_layer, x, y);
	} else {
		*x = 0;
		*y = 0;
	}
}

void owl_popup_get_position(owl_popup *popup, int *x, int *y) {
	int px, py;
	popup_parent_origin(popup, &px, &py);
	*x = px + popup->x;
	*y = py + popup->y;
}

owl_window *owl_popup_root_window(owl_popup *popup) {
	while (popup && popup->parent_popup) {
		popup = popup->parent_popup;
	}
	return popup ? popup->parent_window : NULL;
}

/**
 * flip, then slide, then resize, per axis (the order xdg-shell suggests)
 */
static void popup_unconstrain(owl_popup *popup) {
	owl_positioner *p = &popup->positioner;
	uint32_t adj = p->constraint_adjustment;
	int w = p->width > 0 ? p->width : 1;
	int h = p->height > 0 ? p->height : 1;
	int x, y;
	positioner_place(p, p->anchor, p->gravity, w, h, &x, &y);

	int px, py;
	popup_parent_origin(popup, &px, &py);
	owl_output *out = owl_output_at(popup->display, px + p->anchor_x, py + p->anchor_y);
	if (out) {
		int ox = out->x - px;
		int oy = out->y - py;
		int ow = out->width;
		int oh = out->height;

		if ((x < ox || x + w > ox + ow) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_X)) {
			int fx, fy;
			positioner_place(p, flip_x(p->anchor), flip_x(p->gravity), w, h, &fx, &fy);
			if (fx >= ox && fx + w <= ox + ow) x = fx;
		}
		if ((x < ox || x + w > ox + ow) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X)) {
			if (x + w > ox + ow) x = ox + ow - w;
			if (x < ox) x = ox;
		}
		if ((x < ox || x + w > ox + ow) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_X)) {
			if (x < ox) { w -= ox - x; x = ox; }
			if (x + w > ox + ow) w = ox + ow - x;
		}

		if ((y < oy || y + h > oy + oh) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y)) {
			int fx, fy;
			positioner_place(p, flip_y(p->anchor), flip_y(p->gravity), w, h, &fx, &fy);
			if (fy >= oy && fy + h <= oy + oh) y = fy;
		}
		if ((y < oy || y + h > oy + oh) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y)) {
			if (y + h > oy + oh) y = oy + oh - h;
			if (y < oy) y = oy;
		}
		if ((y < oy || y + h > oy + oh) && (adj & XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_RESIZE_Y)) {
			if (y < oy) { h -= oy - y; y = oy; }
			if (y + h > oy + oh) h = oy + oh - y;
		}
	}

	popup->x = x;
	popup->y = y;
	popup->width = w > 0 ? w : 1;
	popup->height = h > 0 ? h : 1;
}

static void popup_send_configure(owl_popup *popup) {
	if (!popup->resource || !popup->window || !popup->window->xdg_surface_resource) return;

	xdg_popup_send_configure(popup->resource, popup->x, popup->y, popup->width, popup->height);
	popup->window->width = popup->width;
	popup->window->height = popup->height;
	popup->window->pending_serial = popup_configure_serial;
	popup->window->pending_configure = true;
	xdg_surface_send_configure(popup->window->xdg_surface_resource, popup_configure_serial++);
}

static bool popup_has_parent(owl_popup *popup) {
	return popup->parent_popup || popup->parent_window || popup->parent_layer;
}

static void popup_restore_keyboard_focus(owl_popup *popup) {
	owl_display *display = popup->display;
	owl_window *root = owl_popup_root_window(popup);
	if (root && root->focused && root->surface) {
		owl_seat_set_keyboard_focus(display, root->surface);
		return;
	}

	owl_popup *top = popup;
	while (top && top->parent_popup) top = top->parent_popup;
	if (top && top->parent_layer && top->parent_layer->surface) {
		owl_seat_set_keyboard_focus(display, top->parent_layer->surface);
	}
}

void owl_popup_dismiss_grab(owl_display *display) {
	owl_popup *grab = display->popup_grab;
	if (!grab) return;

	display->popup_grab = NULL;
	for (owl_popup *p = grab; p; p = p->parent_popup) {
		if (!p->grabbed) break;
		p->grabbed = false;
		if (p->resource) xdg_popup_send_popup_done(p->resource);
	}

	popup_restore_keyboard_focus(grab);
}

bool owl_popup_surface_at(
        owl_display *display,
        double px,
        double py,
        owl_surface **out_surface,
        double *out_x,
        double *out_y
    ) {
	owl_popup *popup;
	wl_list_for_each(popup, &display->popups, link) {
		if (!popup->mapped || !popup->window || !popup->window->surface) continue;
		if (!popup->window->surface->has_content) continue;

		int x, y;
		owl_popup_get_position(popup, &x, &y);
		double root_x = px - (x - popup->window->geometry_x);
		double root_y = py - (y - popup->window->geometry_y);
		owl_surface *hit = owl_surface_tree_at(popup->window->surface, root_x, root_y, out_x, out_y);
		if (hit) {
			*out_surface = hit;
			return true;
		}
	}
	return false;
}

bool owl_display_popup_at(owl_display *display, int x, int y) {
	if (!display) return false;
	owl_surface *surface;
	double lx, ly;
	return owl_popup_surface_at(display, x, y, &surface, &lx, &ly);
}

static void xdg_popup_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void xdg_popup_grab(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *seat,
        uint32_t serial
    ) {
	owl_popup *popup = wl_resource_get_user_data(resource);
	if (!popup) return;

	popup->grabbed = true;
	popup->display->popup_grab = popup;
	if (popup->window && popup->window->surface) {
		owl_seat_set_keyboard_focus(popup->display, popup->window->surface);
	}
}

static void xdg_popup_reposition(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *positioner,
        uint32_t token
    ) {
	owl_popup *popup = wl_resource_get_user_data(resource);
	owl_positioner *pos = positioner ? wl_resource_get_user_data(positioner) : NULL;
	if (!popup || !pos) return;

	popup->positioner = *pos;
	popup_unconstrain(popup);
	if (wl_resource_get_version(resource) >= XDG_POPUP_REPOSITIONED_SINCE_VERSION) {
		xdg_popup_send_repositioned(resource, token);
	}
	popup_send_configure(popup);
}

static const struct xdg_popup_interface popup_interface = {
	.destroy = xdg_popup_destroy,
	.grab = xdg_popup_grab,
	.reposition = xdg_popup_reposition,
};

static void xdg_popup_destroy_handler(struct wl_resource *resource) {
	owl_popup *popup = wl_resource_get_user_data(resource);
	if (!popup) return;

	owl_display *display = popup->display;
	popup->resource = NULL;

	if (display->popup_grab == popup) {
		owl_popup *parent = popup->parent_popup;
		if (parent && parent->grabbed) {
			display->popup_grab = parent;
			if (parent->window && parent->window->surface) {
				owl_seat_set_keyboard_focus(display, parent->window->surface);
			}
		} else {
			display->popup_grab = NULL;
			popup_restore_keyboard_focus(popup);
		}
	}

	owl_popup *other;
	wl_list_for_each(other, &display->popups, link) {
		if (other->parent_popup == popup) other->parent_popup = NULL;
	}

	if (popup->window) {
		popup->window->popup = NULL;
		popup->window->mapped = false;
	}

	wl_list_remove(&popup->link);
	free(popup);

	for (int i = 0; i < display->output_count; i++) {
		owl_render_frame(display, display->outputs[i]);
	}
}

static void xdg_surface_get_popup(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *parent,
        struct wl_resource *positioner
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	owl_popup *popup = calloc(1, sizeof(owl_popup));
	if (!popup) {
		wl_resource_post_no_memory(resource);
		return;
	}

	uint32_t version = wl_resource_get_version(resource);
	popup->resource = wl_resource_create(client, &xdg_popup_interface, version, id);
	if (!popup->resource) {
		free(popup);
		wl_resource_post_no_memory(resource);
		return;
	}

	popup->display = window->display;
	popup->window = window;
	window->popup = popup;

	owl_positioner *pos = positioner ? wl_resource_get_user_data(positioner) : NULL;
	if (pos) popup->positioner = *pos;

	owl_window *parent_window = parent ? wl_resource_get_user_data(parent) : NULL;
	if (parent_window) {
		if (parent_window->popup) {
			popup->parent_popup = parent_window->popup;
		} else {
			popup->parent_window = parent_window;
		}
	}

	wl_resource_set_implementation(popup->resource, &popup_interface, popup, xdg_popup_destroy_handler);
	wl_list_insert(&window->display->popups, &popup->link);

	if (popup_has_parent(popup)) {
		popup_unconstrain(popup);
		popup_send_configure(popup);
	}
}

static void xdg_surface_set_window_geometry(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	window->geometry_x = x;
	window->geometry_y = y;
	window->geometry_width = width;
	window->geometry_height = height;

	debug("GEOM window=%p app_id=%s geom=(%d,%d %dx%d) window_pos=(%d,%d) window_size=(%dx%d)\n",
	      (void *)window, window->app_id ? window->app_id : "?",
	      x, y, width, height,
	      window->x, window->y, window->width, window->height);
}

static void xdg_surface_ack_configure(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial
    ) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	debug("ACK   window=%p app_id=%s serial=%u (expected=%u)\n",
	      (void *)window, window->app_id ? window->app_id : "?",
	      serial, window->pending_serial);

	if (window->pending_serial == serial) {
		window->pending_configure = false;
	}
}

static const struct xdg_surface_interface xdg_surf_interface = {
	.destroy = xdg_surface_destroy,
	.get_toplevel = xdg_surface_get_toplevel,
	.get_popup = xdg_surface_get_popup,
	.set_window_geometry = xdg_surface_set_window_geometry,
	.ack_configure = xdg_surface_ack_configure,
};

static void xdg_surface_destroy_handler(struct wl_resource *resource) {
	owl_window *window = wl_resource_get_user_data(resource);
	if (!window) return;

	if (window->popup) {
		window->popup->window = NULL;
		window->popup->mapped = false;
		window->popup = NULL;
		window->mapped = false;
	}

	if (window->mapped) {
		window->mapped = false;
		owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_DESTROY, window);
		owl_foreign_toplevel_closed(window->display, window);
	}

	if (window->xdg_toplevel_resource)
		wl_resource_set_user_data(window->xdg_toplevel_resource, NULL);

	wl_list_remove(&window->link);
	window->display->window_count--;

	free(window->title);
	free(window->app_id);
	free(window);
}

static void xdg_positioner_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}
static void xdg_positioner_set_size(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t width,
        int32_t height
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (!p) return;
	p->width = width;
	p->height = height;
}
static void xdg_positioner_set_anchor_rect(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y,
        int32_t width,
        int32_t height
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (!p) return;
	p->anchor_x = x;
	p->anchor_y = y;
	p->anchor_width = width;
	p->anchor_height = height;
}
static void xdg_positioner_set_anchor(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t anchor
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (p) p->anchor = anchor;
}
static void xdg_positioner_set_gravity(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t gravity
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (p) p->gravity = gravity;
}
static void xdg_positioner_set_constraint_adjustment(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t constraint_adjustment
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (p) p->constraint_adjustment = constraint_adjustment;
}
static void xdg_positioner_set_offset(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t x,
        int32_t y
    ) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (!p) return;
	p->offset_x = x;
	p->offset_y = y;
}
static void xdg_positioner_set_reactive(struct wl_client *client, struct wl_resource *resource) {
	owl_positioner *p = wl_resource_get_user_data(resource);
	if (p) p->reactive = true;
}
static void xdg_positioner_set_parent_size(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t parent_width,
        int32_t parent_height
    ) {
}
static void xdg_positioner_set_parent_configure(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial
    ) {
}

static void xdg_positioner_destroy_handler(struct wl_resource *resource) {
	free(wl_resource_get_user_data(resource));
}

static const struct xdg_positioner_interface positioner_interface = {
	.destroy = xdg_positioner_destroy,
	.set_size = xdg_positioner_set_size,
	.set_anchor_rect = xdg_positioner_set_anchor_rect,
	.set_anchor = xdg_positioner_set_anchor,
	.set_gravity = xdg_positioner_set_gravity,
	.set_constraint_adjustment = xdg_positioner_set_constraint_adjustment,
	.set_offset = xdg_positioner_set_offset,
	.set_reactive = xdg_positioner_set_reactive,
	.set_parent_size = xdg_positioner_set_parent_size,
	.set_parent_configure = xdg_positioner_set_parent_configure,
};

static void xdg_wm_base_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void xdg_wm_base_create_positioner(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	uint32_t version = wl_resource_get_version(resource);
	struct wl_resource *positioner = wl_resource_create(client, &xdg_positioner_interface, version, id);
	if (!positioner) {
		wl_resource_post_no_memory(resource);
		return;
	}
	owl_positioner *p = calloc(1, sizeof(owl_positioner));
	if (!p) {
		wl_resource_destroy(positioner);
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(positioner, &positioner_interface, p, xdg_positioner_destroy_handler);
}

static void xdg_wm_base_get_xdg_surface(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_surface *surface = owl_surface_from_resource(surface_resource);

	if (!surface) {
		wl_resource_post_error(resource, XDG_WM_BASE_ERROR_INVALID_SURFACE_STATE, "surface is null");
		return;
	}

	owl_window *window = calloc(1, sizeof(owl_window));
	if (!window) {
		wl_resource_post_no_memory(resource);
		return;
	}

	window->display = display;
	window->surface = surface;
	window->width = 0;
	window->height = 0;

	uint32_t version = wl_resource_get_version(resource);
	window->xdg_surface_resource = wl_resource_create(client, &xdg_surface_interface, version, id);
	if (!window->xdg_surface_resource) {
		free(window);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(window->xdg_surface_resource, &xdg_surf_interface,
	                               window, xdg_surface_destroy_handler);

	wl_list_insert(&display->windows, &window->link);
	display->window_count++;
}

static void xdg_wm_base_pong(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial
    ) {
}

static const struct xdg_wm_base_interface wm_base_interface = {
	.destroy = xdg_wm_base_destroy,
	.create_positioner = xdg_wm_base_create_positioner,
	.get_xdg_surface = xdg_wm_base_get_xdg_surface,
	.pong = xdg_wm_base_pong,
};

static void wm_base_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 3 ? version : 3;

	struct wl_resource *resource = wl_resource_create(client, &xdg_wm_base_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &wm_base_interface, display, NULL);
}

void owl_xdg_shell_init(owl_display *display) {
	xdg_wm_base_global = wl_global_create(display->wayland_display,
		&xdg_wm_base_interface, 3, display, wm_base_bind);

	if (!xdg_wm_base_global) {
		fprintf(stderr, "owl: failed to create xdg_wm_base global\n");
		return;
	}
}

void owl_xdg_shell_cleanup(owl_display *display) {
	if (xdg_wm_base_global) {
		wl_global_destroy(xdg_wm_base_global);
		xdg_wm_base_global = NULL;
	}
}

void owl_xdg_toplevel_send_configure(owl_window *window, int width, int height) {
	if (!window || !window->xdg_toplevel_resource || !window->xdg_surface_resource) return;

	window->width = width;
	window->height = height;

	send_toplevel_configure(window);

	static uint32_t serial = 1;
	window->pending_serial = serial;
	window->pending_configure = true;
	xdg_surface_send_configure(window->xdg_surface_resource, serial++);
}

void owl_xdg_toplevel_send_close(owl_window *window) {
	if (!window || !window->xdg_toplevel_resource) return;
	xdg_toplevel_send_close(window->xdg_toplevel_resource);
}

void owl_window_map(owl_window *window) {
	if (!window || window->mapped) return;

	window->mapped = true;
	if (!window->override_redirect) {
		owl_invoke_window_callback(window->display, OWL_WINDOW_EVENT_CREATE, window);
		owl_foreign_toplevel_map(window->display, window);
	}

	for (int i = 0; i < window->display->output_count; i++) {
		owl_render_frame(window->display, window->display->outputs[i]);
	}
}

static uint32_t layer_surface_configure_serial = 1;

static void layer_surface_set_size(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t width,
        uint32_t height
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->width = width;
	surface->height = height;
}

static void layer_surface_set_anchor(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t anchor
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->anchor = anchor;
}

static void layer_surface_set_exclusive_zone(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t zone
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->exclusive_zone = zone;
}

static void layer_surface_set_margin(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t top,
        int32_t right,
        int32_t bottom,
        int32_t left
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->margin_top = top;
	surface->margin_right = right;
	surface->margin_bottom = bottom;
	surface->margin_left = left;
}

static void layer_surface_set_keyboard_interactivity(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t keyboard_interactivity
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->keyboard_interactivity = keyboard_interactivity;
}

static void layer_surface_get_popup(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *popup_resource
    ) {
	owl_layer_surface *ls = wl_resource_get_user_data(resource);
	owl_popup *popup = popup_resource ? wl_resource_get_user_data(popup_resource) : NULL;
	if (!ls || !popup) return;

	popup->parent_layer = ls;
	popup->parent_window = NULL;
	popup->parent_popup = NULL;
	popup_unconstrain(popup);
	popup_send_configure(popup);
}

static void layer_surface_ack_configure(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
}

static void layer_surface_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void layer_surface_set_layer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t layer
    ) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;
	surface->layer = layer;
}

static void layer_surface_set_exclusive_edge(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t edge
    ) {
}

static const struct zwlr_layer_surface_v1_interface layer_surf_interface = {
	.set_size = layer_surface_set_size,
	.set_anchor = layer_surface_set_anchor,
	.set_exclusive_zone = layer_surface_set_exclusive_zone,
	.set_margin = layer_surface_set_margin,
	.set_keyboard_interactivity = layer_surface_set_keyboard_interactivity,
	.get_popup = layer_surface_get_popup,
	.ack_configure = layer_surface_ack_configure,
	.destroy = layer_surface_destroy,
	.set_layer = layer_surface_set_layer,
	.set_exclusive_edge = layer_surface_set_exclusive_edge,
};

static void layer_surface_destroy_handler(struct wl_resource *resource) {
	owl_layer_surface *surface = wl_resource_get_user_data(resource);
	if (!surface) return;

	if (surface->mapped) {
		surface->mapped = false;
		owl_invoke_layer_surface_callback(surface->display, OWL_LAYER_SURFACE_EVENT_UNMAP, surface);
	}

	owl_invoke_layer_surface_callback(surface->display, OWL_LAYER_SURFACE_EVENT_DESTROY, surface);

	owl_display *display = surface->display;
	for (int i = 0; i < display->layer_surface_count; i++) {
		if (display->layer_surfaces[i] == surface) {
			for (int j = i; j < display->layer_surface_count - 1; j++) {
				display->layer_surfaces[j] = display->layer_surfaces[j + 1];
			}
			display->layer_surface_count--;
			break;
		}
	}

	free(surface->namespace);
	free(surface);
}

static void owl_layer_surface_send_configure_impl(
        owl_layer_surface *ls,
        uint32_t width,
        uint32_t height
    ) {
	if (!ls || !ls->layer_surface_resource) return;

	owl_output *output = ls->output;
	if (!output && ls->display->output_count > 0) {
		output = ls->display->outputs[0];
	}
	if (!output) return;

	int out_w = output->width;
	int out_h = output->height;

	if (width == 0) {
		if ((ls->anchor & (OWL_ANCHOR_LEFT | OWL_ANCHOR_RIGHT)) == (OWL_ANCHOR_LEFT | OWL_ANCHOR_RIGHT)) {
			width = out_w - ls->margin_left - ls->margin_right;
		}
	}
	if (height == 0) {
		if ((ls->anchor & (OWL_ANCHOR_TOP | OWL_ANCHOR_BOTTOM)) == (OWL_ANCHOR_TOP | OWL_ANCHOR_BOTTOM)) {
			height = out_h - ls->margin_top - ls->margin_bottom;
		}
	}

	ls->configured_width = width;
	ls->configured_height = height;
	ls->pending_serial = layer_surface_configure_serial;

	zwlr_layer_surface_v1_send_configure(ls->layer_surface_resource, layer_surface_configure_serial++, width, height);
}

static void layer_shell_get_layer_surface(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource,
        struct wl_resource *output_resource,
        uint32_t layer,
        const char *namespace
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_surface *wl_surface = owl_surface_from_resource(surface_resource);

	if (!wl_surface) {
		wl_resource_post_error(resource, ZWLR_LAYER_SHELL_V1_ERROR_ROLE, "surface is null");
		return;
	}

	if (layer > ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
		wl_resource_post_error(resource, ZWLR_LAYER_SHELL_V1_ERROR_INVALID_LAYER, "invalid layer %d", layer);
		return;
	}

	owl_layer_surface *ls = calloc(1, sizeof(owl_layer_surface));
	if (!ls) {
		wl_resource_post_no_memory(resource);
		return;
	}

	ls->display = display;
	ls->surface = wl_surface;
	ls->layer = layer;
	ls->namespace = namespace ? strdup(namespace) : NULL;
	ls->anchor = 0;
	ls->exclusive_zone = 0;
	ls->keyboard_interactivity = OWL_KEYBOARD_INTERACTIVITY_NONE;
	ls->mapped = false;

	if (output_resource) {
		ls->output = output_from_wl_output(display, output_resource);
	} else {
		ls->output = owl_output_at(display, (int)display->pointer_x, (int)display->pointer_y);
	}

	uint32_t version = wl_resource_get_version(resource);
	ls->layer_surface_resource = wl_resource_create(client, &zwlr_layer_surface_v1_interface, version, id);
	if (!ls->layer_surface_resource) {
		free(ls->namespace);
		free(ls);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(ls->layer_surface_resource, &layer_surf_interface, ls, layer_surface_destroy_handler);

	if (display->layer_surface_count < OWL_MAX_LAYER_SURFACES) {
		display->layer_surfaces[display->layer_surface_count++] = ls;
	}

	owl_invoke_layer_surface_callback(display, OWL_LAYER_SURFACE_EVENT_CREATE, ls);
	ls->initial_configure_sent = false;
}

static void layer_shell_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwlr_layer_shell_v1_interface layer_shell_interface = {
	.get_layer_surface = layer_shell_get_layer_surface,
	.destroy = layer_shell_destroy,
};

static void layer_shell_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 4 ? version : 4;

	struct wl_resource *resource = wl_resource_create(client, &zwlr_layer_shell_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &layer_shell_interface, display, NULL);
}

void owl_layer_shell_init(owl_display *display) {
	display->layer_shell_global = wl_global_create(display->wayland_display,
		&zwlr_layer_shell_v1_interface, 4, display, layer_shell_bind);

	if (!display->layer_shell_global) {
		fprintf(stderr, "owl: failed to create layer_shell global\n");
		return;
	}
}

void owl_layer_shell_cleanup(owl_display *display) {
	if (display->layer_shell_global) {
		wl_global_destroy(display->layer_shell_global);
		display->layer_shell_global = NULL;
	}
}

void owl_layer_surface_send_initial_configure(owl_layer_surface *ls) {
	if (!ls || ls->initial_configure_sent) return;
	ls->initial_configure_sent = true;
	owl_layer_surface_send_configure_impl(ls, ls->width, ls->height);
}

owl_layer_surface **owl_display_get_layer_surfaces(owl_display *display, int *count) {
	if (!display || !count) {
		if (count) *count = 0;
		return NULL;
	}
	*count = display->layer_surface_count;
	return display->layer_surfaces;
}

struct wl_event_loop *owl_display_get_event_loop(owl_display *display) {
	return display ? display->event_loop : NULL;
}

void owl_display_request_frame(owl_display *display) {
	if (!display) return;
	for (int i = 0; i < display->output_count; i++) {
		owl_render_frame(display, display->outputs[i]);
	}
}

static struct wl_global *xdg_output_manager_global = NULL;

static void wl_output_release(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wl_output_interface output_impl = {
	.release = wl_output_release,
};

static void output_resource_destroy_handler(struct wl_resource *resource) {
	wl_list_remove(wl_resource_get_link(resource));
}

static void wl_output_send_state(owl_output *output, struct wl_resource *resource) {
	uint32_t version = wl_resource_get_version(resource);
	int x = output->x;
	int y = output->y;
	int32_t scale = (int32_t)ceilf(output->scale);
	if (owl_xwayland_client_unscaled(output->display, wl_resource_get_client(resource))) {
		owl_xwayland_output_origin(output->display, output, &x, &y);
		scale = 1;
	}

	wl_output_send_geometry(resource, x, y, 0, 0,
		WL_OUTPUT_SUBPIXEL_UNKNOWN, "owl", output->name, WL_OUTPUT_TRANSFORM_NORMAL);
	wl_output_send_mode(resource, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED,
		output->pixel_width, output->pixel_height,
		((drmModeModeInfo *)output->drm_mode)->vrefresh * 1000);
	if (version >= 2) {
		wl_output_send_scale(resource, scale);
		wl_output_send_done(resource);
	}
}

static void xdg_output_send_state(owl_output *output, struct wl_resource *xdg_output) {
	int x = output->x;
	int y = output->y;
	int width = output->width;
	int height = output->height;
	if (owl_xwayland_client_unscaled(output->display, wl_resource_get_client(xdg_output))) {
		owl_xwayland_output_origin(output->display, output, &x, &y);
		width = output->pixel_width;
		height = output->pixel_height;
	}

	zxdg_output_v1_send_logical_position(xdg_output, x, y);
	zxdg_output_v1_send_logical_size(xdg_output, width, height);
	if (wl_resource_get_version(xdg_output) < 3) zxdg_output_v1_send_done(xdg_output);
}

static bool output_is_connected(owl_display *display, owl_output *output) {
	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i] == output) return true;
	}
	return false;
}

/**
 * a change to one monitor can move the others in x11 space, so xwayland gets
 * all of them again
 */
void owl_outputs_resend_xwayland(owl_display *display) {
	if (!display->xwayland) return;

	struct wl_resource *resource;
	wl_resource_for_each(resource, &display->xdg_output_resources) {
		owl_output *output = wl_resource_get_user_data(resource);
		if (!owl_xwayland_is_client(display, wl_resource_get_client(resource))) continue;
		if (output_is_connected(display, output)) xdg_output_send_state(output, resource);
	}
	wl_resource_for_each(resource, &display->output_resources) {
		owl_output *output = wl_resource_get_user_data(resource);
		if (!owl_xwayland_is_client(display, wl_resource_get_client(resource))) continue;
		if (output_is_connected(display, output)) wl_output_send_state(output, resource);
	}

	owl_xwayland_outputs_changed(display);
}

static void wl_output_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_output *output = data;
	uint32_t bound_version = version < 4 ? version : 4;

	struct wl_resource *resource = wl_resource_create(client, &wl_output_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &output_impl, output, output_resource_destroy_handler);
	wl_list_insert(&output->display->output_resources, wl_resource_get_link(resource));

	if (bound_version >= 4) {
		wl_output_send_name(resource, output->name);
		wl_output_send_description(resource, output->name);
	}
	wl_output_send_state(output, resource);
}

static void xdg_output_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zxdg_output_v1_interface xdg_output_impl = {
	.destroy = xdg_output_destroy,
};

static void xdg_output_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void xdg_output_manager_get_xdg_output(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *output_resource
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_output *output = output_from_wl_output(display, output_resource);
	if (!output) return;

	uint32_t version = wl_resource_get_version(resource);
	struct wl_resource *xdg_output = wl_resource_create(client, &zxdg_output_v1_interface, version, id);
	if (!xdg_output) {
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(xdg_output, &xdg_output_impl, output, output_resource_destroy_handler);
	wl_list_insert(&display->xdg_output_resources, wl_resource_get_link(xdg_output));

	if (version >= 2) {
		zxdg_output_v1_send_name(xdg_output, output->name);
		zxdg_output_v1_send_description(xdg_output, output->name);
	}
	xdg_output_send_state(output, xdg_output);
	if (version >= 3 && wl_resource_get_version(output_resource) >= 2) {
		wl_output_send_done(output_resource);
	}
}

static const struct zxdg_output_manager_v1_interface xdg_output_manager_impl = {
	.destroy = xdg_output_manager_destroy,
	.get_xdg_output = xdg_output_manager_get_xdg_output,
};

static void xdg_output_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 3 ? version : 3;

	struct wl_resource *resource = wl_resource_create(client, &zxdg_output_manager_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &xdg_output_manager_impl, display, NULL);
}

static owl_output *create_output(
        owl_display *display,
        drmModeConnector *connector,
        drmModeCrtc *crtc
    ) {
	owl_output *output = calloc(1, sizeof(owl_output));
	if (!output) return NULL;

	output->display = display;
	output->drm_connector_id = connector->connector_id;
	output->drm_crtc_id = crtc->crtc_id;
	memcpy(output->drm_mode, &connector->modes[0], sizeof(drmModeModeInfo));
	output->pixel_width = ((drmModeModeInfo *)output->drm_mode)->hdisplay;
	output->pixel_height = ((drmModeModeInfo *)output->drm_mode)->vdisplay;
	output->scale = 1.0f;
	output->width = output->pixel_width;
	output->height = output->pixel_height;
	output->x = 0;
	output->y = 0;
	for (int i = 0; i < display->output_count; i++) {
		owl_output *other = display->outputs[i];
		if (other->x + other->width > output->x) output->x = other->x + other->width;
	}

	const char *connector_types[] = {
		"Unknown", "VGA", "DVI-I", "DVI-D", "DVI-A", "Composite", "SVIDEO",
		"LVDS", "Component", "DIN", "DP", "HDMI-A", "HDMI-B",
		"TV", "eDP", "Virtual", "DSI", "DPI"
	};

	const char *type_name = "Unknown";
	if (connector->connector_type < sizeof(connector_types) / sizeof(connector_types[0])) {
		type_name = connector_types[connector->connector_type];
	}

	char name_buffer[64];
	snprintf(name_buffer, sizeof(name_buffer), "%s-%d", type_name, connector->connector_type_id);
	output->name = strdup(name_buffer);

	output->gbm_surface = gbm_surface_create(display->gbm_device,
		output->pixel_width, output->pixel_height,
		GBM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);

	if (!output->gbm_surface) {
		free(output->name);
		free(output);
		return NULL;
	}

	output->egl_surface = eglCreateWindowSurface(display->egl_display, display->egl_config,
		(EGLNativeWindowType)output->gbm_surface, NULL);

	if (output->egl_surface == EGL_NO_SURFACE) {
		gbm_surface_destroy(output->gbm_surface);
		free(output->name);
		free(output);
		return NULL;
	}

	output->wl_output_global = wl_global_create(display->wayland_display,
		&wl_output_interface, 4, output, wl_output_bind);

	if (!output->wl_output_global) {
		eglDestroySurface(display->egl_display, output->egl_surface);
		gbm_surface_destroy(output->gbm_surface);
		free(output->name);
		free(output);
		return NULL;
	}

	fprintf(stderr, "owl: output %s: %dx%d\n", output->name, output->width, output->height);
	return output;
}

static void destroy_output(owl_output *output) {
	if (!output) return;

	if (output->wl_output_global) wl_global_destroy(output->wl_output_global);
	if (output->current_bo) gbm_surface_release_buffer(output->gbm_surface, output->current_bo);
	if (output->egl_surface) eglDestroySurface(output->display->egl_display, output->egl_surface);
	if (output->gbm_surface) gbm_surface_destroy(output->gbm_surface);

	free(output->name);
	free(output);
}

static owl_output *find_output_for_connector(owl_display *display, uint32_t connector_id) {
	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i] && display->outputs[i]->drm_connector_id == connector_id) {
			return display->outputs[i];
		}
	}
	return NULL;
}

static bool crtc_in_use(owl_display *display, uint32_t crtc_id) {
	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i] && display->outputs[i]->drm_crtc_id == crtc_id) {
			return true;
		}
	}
	return false;
}

static void setup_connector(
        owl_display *display,
        drmModeRes *resources,
        drmModeConnector *connector
    ) {
	drmModeEncoder *encoder = NULL;
	if (connector->encoder_id) {
		encoder = drmModeGetEncoder(display->drm_fd, connector->encoder_id);
	}
	if (!encoder) {
		for (int ei = 0; ei < connector->count_encoders; ei++) {
			encoder = drmModeGetEncoder(display->drm_fd, connector->encoders[ei]);
			if (encoder) break;
		}
	}
	if (!encoder) return;

	drmModeCrtc *crtc = NULL;
	if (encoder->crtc_id && !crtc_in_use(display, encoder->crtc_id)) {
		crtc = drmModeGetCrtc(display->drm_fd, encoder->crtc_id);
	}
	if (!crtc) {
		for (int ci = 0; ci < resources->count_crtcs; ci++) {
			if ((encoder->possible_crtcs & (1 << ci)) &&
			    !crtc_in_use(display, resources->crtcs[ci])) {
				crtc = drmModeGetCrtc(display->drm_fd, resources->crtcs[ci]);
				if (crtc) break;
			}
		}
	}
	if (!crtc) {
		drmModeFreeEncoder(encoder);
		return;
	}

	if (!crtc->mode_valid) {
		drmModeSetCrtc(display->drm_fd, crtc->crtc_id, -1, 0, 0,
		               &connector->connector_id, 1, &connector->modes[0]);
		uint32_t crtc_id = crtc->crtc_id;
		drmModeFreeCrtc(crtc);
		crtc = drmModeGetCrtc(display->drm_fd, crtc_id);
		if (!crtc) {
			drmModeFreeEncoder(encoder);
			return;
		}
	}

	if (display->output_count < OWL_MAX_OUTPUTS) {
		owl_output *output = create_output(display, connector, crtc);
		if (output) {
			display->outputs[display->output_count++] = output;
			owl_invoke_output_callback(display, OWL_OUTPUT_EVENT_CONNECT, output);
			if (display->xwayland_unscaled) owl_outputs_resend_xwayland(display);
		}
	}

	drmModeFreeCrtc(crtc);
	drmModeFreeEncoder(encoder);
}

static void remove_output(owl_display *display, int index) {
	owl_output *output = display->outputs[index];

	for (int i = 0; i < display->layer_surface_count; i++) {
		owl_layer_surface *ls = display->layer_surfaces[i];
		if (!ls || ls->output != output) continue;
		ls->output = NULL;
		ls->mapped = false;
		if (ls->layer_surface_resource) zwlr_layer_surface_v1_send_closed(ls->layer_surface_resource);
	}
	for (int i = 0; i < display->lock_surface_count; i++) {
		if (display->lock_surfaces[i] && display->lock_surfaces[i]->output == output) {
			display->lock_surfaces[i]->output = NULL;
		}
	}
	if (display->pointer_output == output) display->pointer_output = NULL;

	owl_window *window;
	wl_list_for_each(window, &display->windows, link) {
		if (window->output == output) window->output = NULL;
	}

	owl_scale_output_removed(display, output);
	owl_invoke_output_callback(display, OWL_OUTPUT_EVENT_DISCONNECT, output);
	destroy_output(output);

	for (int i = index; i < display->output_count - 1; i++) {
		display->outputs[i] = display->outputs[i + 1];
	}
	display->output_count--;
	display->outputs[display->output_count] = NULL;
	if (display->xwayland_unscaled) owl_outputs_resend_xwayland(display);
}

/**
 * adds outputs for new connectors and drops disconnected ones
 * used at startup and on hotplug
 */
static void scan_connectors(owl_display *display) {
	drmModeRes *resources = drmModeGetResources(display->drm_fd);
	if (!resources) {
		fprintf(stderr, "owl: failed to get DRM resources\n");
		return;
	}

	bool still_connected[OWL_MAX_OUTPUTS] = {false};

	for (int ci = 0; ci < resources->count_connectors; ci++) {
		drmModeConnector *connector = drmModeGetConnector(display->drm_fd,
			resources->connectors[ci]);
		if (!connector) continue;

		bool usable = connector->connection == DRM_MODE_CONNECTED &&
		              connector->count_modes > 0;
		owl_output *existing = find_output_for_connector(display, connector->connector_id);

		if (usable && existing) {
			for (int i = 0; i < display->output_count; i++) {
				if (display->outputs[i] == existing) still_connected[i] = true;
			}
		} else if (usable && !existing) {
			int previous_count = display->output_count;
			setup_connector(display, resources, connector);
			if (display->output_count > previous_count) {
				still_connected[display->output_count - 1] = true;
			}
		}

		drmModeFreeConnector(connector);
	}

	for (int i = display->output_count - 1; i >= 0; i--) {
		if (!still_connected[i]) {
			remove_output(display, i);
		}
	}

	drmModeFreeResources(resources);
}

static int handle_drm_hotplug(int fd, uint32_t mask, void *data) {
	owl_display *display = data;

	struct udev_device *device = udev_monitor_receive_device(display->drm_monitor);
	if (!device) return 0;

	const char *action = udev_device_get_action(device);
	if (action && strcmp(action, "change") == 0) {
		scan_connectors(display);
		owl_display_request_frame(display);
	}

	udev_device_unref(device);
	return 0;
}

void owl_output_init(owl_display *display) {
	xdg_output_manager_global = wl_global_create(display->wayland_display,
		&zxdg_output_manager_v1_interface, 3, display, xdg_output_manager_bind);

	if (display->headless) {
		owl_output *output = calloc(1, sizeof(owl_output));
		if (!output) return;

		output->display = display;
		output->width = 1920;
		output->height = 1080;
		output->pixel_width = 1920;
		output->pixel_height = 1080;
		output->scale = 1.0f;
		output->name = strdup("HEADLESS-1");
		output->wl_output_global = wl_global_create(display->wayland_display,
			&wl_output_interface, 4, output, wl_output_bind);

		display->outputs[display->output_count++] = output;
		owl_invoke_output_callback(display, OWL_OUTPUT_EVENT_CONNECT, output);
		fprintf(stderr, "owl: output %s: %dx%d\n", output->name, output->width, output->height);
		return;
	}

	scan_connectors(display);

	if (!display->udev) {
		display->udev = udev_new();
	}
	if (display->udev) {
		display->drm_monitor = udev_monitor_new_from_netlink(display->udev, "udev");
	}
	if (display->drm_monitor) {
		udev_monitor_filter_add_match_subsystem_devtype(display->drm_monitor, "drm", NULL);
		udev_monitor_enable_receiving(display->drm_monitor);
		display->drm_monitor_source = wl_event_loop_add_fd(display->event_loop,
			udev_monitor_get_fd(display->drm_monitor), WL_EVENT_READABLE,
			handle_drm_hotplug, display);
	}
}

void owl_output_cleanup(owl_display *display) {
	if (display->drm_monitor_source) {
		wl_event_source_remove(display->drm_monitor_source);
		display->drm_monitor_source = NULL;
	}
	if (display->drm_monitor) {
		udev_monitor_unref(display->drm_monitor);
		display->drm_monitor = NULL;
	}

	for (int i = 0; i < display->output_count; i++) {
		owl_invoke_output_callback(display, OWL_OUTPUT_EVENT_DISCONNECT, display->outputs[i]);
		destroy_output(display->outputs[i]);
		display->outputs[i] = NULL;
	}
	display->output_count = 0;

	if (xdg_output_manager_global) {
		wl_global_destroy(xdg_output_manager_global);
		xdg_output_manager_global = NULL;
	}
}

owl_output **owl_display_get_outputs(owl_display *display, int *count) {
	if (!display || !count) {
		if (count) *count = 0;
		return NULL;
	}
	*count = display->output_count;
	return display->outputs;
}

owl_output *owl_output_at(owl_display *display, int x, int y) {
	if (!display) return NULL;
	for (int i = 0; i < display->output_count; i++) {
		owl_output *out = display->outputs[i];
		if (!out) continue;
		if (x >= out->x && x < out->x + out->width &&
		    y >= out->y && y < out->y + out->height) {
			return out;
		}
	}
	return display->output_count > 0 ? display->outputs[0] : NULL;
}

owl_output_mode *owl_output_get_modes(owl_output *output, int *count) {
	if (!output || !count) {
		if (count) *count = 0;
		return NULL;
	}

	owl_display *display = output->display;
	drmModeConnector *connector = drmModeGetConnector(display->drm_fd, output->drm_connector_id);
	if (!connector) {
		*count = 0;
		return NULL;
	}

	owl_output_mode *modes = calloc(connector->count_modes, sizeof(owl_output_mode));
	if (!modes) {
		drmModeFreeConnector(connector);
		*count = 0;
		return NULL;
	}

	for (int i = 0; i < connector->count_modes; i++) {
		drmModeModeInfo *m = &connector->modes[i];
		modes[i].width = m->hdisplay;
		modes[i].height = m->vdisplay;
		modes[i].refresh = m->vrefresh * 1000;
		modes[i].preferred = (m->type & DRM_MODE_TYPE_PREFERRED) != 0;
	}

	*count = connector->count_modes;
	drmModeFreeConnector(connector);
	return modes;
}

void owl_output_free_modes(owl_output_mode *modes) {
	free(modes);
}

/**
 * resends an output's position, mode and scale to every client that bound it
 */
static void output_changed(owl_output *output, bool resized) {
	owl_display *display = output->display;

	struct wl_resource *resource;
	wl_resource_for_each(resource, &display->xdg_output_resources) {
		if (wl_resource_get_user_data(resource) == output) xdg_output_send_state(output, resource);
	}
	wl_resource_for_each(resource, &display->output_resources) {
		if (wl_resource_get_user_data(resource) == output) wl_output_send_state(output, resource);
	}

	if (resized) {
		for (int i = 0; i < display->layer_surface_count; i++) {
			owl_layer_surface *ls = display->layer_surfaces[i];
			if (!ls || ls->output != output || !ls->initial_configure_sent) continue;
			owl_layer_surface_send_configure_impl(ls, ls->width, ls->height);
		}
		owl_invoke_output_callback(display, OWL_OUTPUT_EVENT_MODE_CHANGE, output);
	}

	owl_update_surface_outputs(display);
	if (display->xwayland_unscaled) owl_outputs_resend_xwayland(display);
	owl_display_request_frame(display);
}

void owl_output_drop_buffers(owl_output *output) {
	if (output->current_bo) {
		gbm_surface_release_buffer(output->gbm_surface, output->current_bo);
		output->current_bo = NULL;
	}
	if (output->next_bo) {
		gbm_surface_release_buffer(output->gbm_surface, output->next_bo);
		output->next_bo = NULL;
	}
	output->page_flip_pending = false;
}

bool owl_output_set_mode(
        owl_output *output,
        int width,
        int height,
        int refresh
    ) {
	if (!output) return false;

	owl_display *display = output->display;
	drmModeConnector *connector = drmModeGetConnector(display->drm_fd, output->drm_connector_id);
	if (!connector) return false;

	drmModeModeInfo *best_mode = NULL;
	int best_diff = INT_MAX;

	for (int i = 0; i < connector->count_modes; i++) {
		drmModeModeInfo *m = &connector->modes[i];
		if (m->hdisplay == width && m->vdisplay == height) {
			if (refresh == 0) {
				if (!best_mode || m->vrefresh > best_mode->vrefresh) {
					best_mode = m;
				}
			} else {
				int diff = abs((int)(m->vrefresh * 1000) - refresh);
				if (diff < best_diff) {
					best_diff = diff;
					best_mode = m;
				}
			}
		}
	}

	if (!best_mode) {
		drmModeFreeConnector(connector);
		return false;
	}

	if (output->gbm_surface && memcmp(output->drm_mode, best_mode, sizeof(drmModeModeInfo)) == 0) {
		drmModeFreeConnector(connector);
		return true;
	}

	owl_output_drop_buffers(output);
	if (output->egl_surface) {
		eglDestroySurface(display->egl_display, output->egl_surface);
		output->egl_surface = NULL;
	}
	if (output->gbm_surface) {
		gbm_surface_destroy(output->gbm_surface);
		output->gbm_surface = NULL;
	}

	memcpy(output->drm_mode, best_mode, sizeof(drmModeModeInfo));
	output->pixel_width = best_mode->hdisplay;
	output->pixel_height = best_mode->vdisplay;
	output->width = (int)lroundf(output->pixel_width / output->scale);
	output->height = (int)lroundf(output->pixel_height / output->scale);

	output->gbm_surface = gbm_surface_create(display->gbm_device,
		output->pixel_width, output->pixel_height,
		GBM_FORMAT_XRGB8888, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);

	if (!output->gbm_surface) {
		drmModeFreeConnector(connector);
		return false;
	}

	output->egl_surface = eglCreateWindowSurface(display->egl_display, display->egl_config,
		(EGLNativeWindowType)output->gbm_surface, NULL);

	if (output->egl_surface == EGL_NO_SURFACE) {
		gbm_surface_destroy(output->gbm_surface);
		output->gbm_surface = NULL;
		drmModeFreeConnector(connector);
		return false;
	}

	drmModeSetCrtc(display->drm_fd, output->drm_crtc_id, -1, 0, 0,
	               &output->drm_connector_id, 1, best_mode);

	fprintf(stderr, "owl: output %s mode set to %dx%d@%d\n",
		output->name, output->pixel_width, output->pixel_height, best_mode->vrefresh);

	drmModeFreeConnector(connector);
	output_changed(output, true);
	return true;
}

void owl_output_set_position(owl_output *output, int x, int y) {
	if (!output) return;
	if (output->x == x && output->y == y) return;
	output->x = x;
	output->y = y;
	output_changed(output, false);
}

/**
 * the layout size shrinks by the scale, clients keep rendering at full resolution
 */
void owl_output_set_scale(owl_output *output, float scale) {
	if (!output) return;
	if (scale < 0.5f || scale > 4.0f) scale = 1.0f;
	scale = roundf(scale * 120.0f) / 120.0f;
	if (output->scale == scale) return;

	output->scale = scale;
	output->width = (int)lroundf(output->pixel_width / scale);
	output->height = (int)lroundf(output->pixel_height / scale);
	fprintf(stderr, "owl: output %s scale set to %.2f (%dx%d)\n",
		output->name, scale, output->width, output->height);
	output_changed(output, true);
}

/**
 * dpms on/off. no rendering while off, powering on queues a frame
 */
void owl_output_set_power(owl_output *output, bool on) {
	if (!output || !output->display || output->display->headless) return;
	owl_display *display = output->display;
	if (output->powered_off == !on) return;

	drmModeConnector *connector = drmModeGetConnector(display->drm_fd, output->drm_connector_id);
	if (!connector) return;

	for (int i = 0; i < connector->count_props; i++) {
		drmModePropertyRes *prop = drmModeGetProperty(display->drm_fd, connector->props[i]);
		if (!prop) continue;
		if (strcmp(prop->name, "DPMS") == 0) {
			drmModeConnectorSetProperty(display->drm_fd, connector->connector_id, prop->prop_id,
			                            on ? DRM_MODE_DPMS_ON : DRM_MODE_DPMS_OFF);
		}
		drmModeFreeProperty(prop);
	}
	drmModeFreeConnector(connector);

	output->powered_off = !on;
	fprintf(stderr, "owl: output %s powered %s\n", output->name, on ? "on" : "off");
	if (on) {
		owl_render_frame(display, output);
	}
}

bool owl_output_is_powered_off(owl_output *output) {
	return output && output->powered_off;
}

typedef struct {
	struct wl_resource *resource;
	owl_workspace *workspace;
	struct wl_list link;
} workspace_resource;

static void workspace_handle_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void workspace_handle_activate(struct wl_client *client, struct wl_resource *resource) {
	workspace_resource *ws_res = wl_resource_get_user_data(resource);
	if (ws_res && ws_res->workspace && ws_res->workspace->display) {
		owl_invoke_workspace_callback(ws_res->workspace->display, OWL_WORKSPACE_EVENT_ACTIVATE, ws_res->workspace);
	}
}

static void workspace_handle_deactivate(struct wl_client *client, struct wl_resource *resource) {
	workspace_resource *ws_res = wl_resource_get_user_data(resource);
	if (ws_res && ws_res->workspace && ws_res->workspace->display) {
		owl_invoke_workspace_callback(ws_res->workspace->display, OWL_WORKSPACE_EVENT_DEACTIVATE, ws_res->workspace);
	}
}

static void workspace_handle_assign(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *workspace_group
    ) {
}

static void workspace_handle_remove(struct wl_client *client, struct wl_resource *resource) {
	workspace_resource *ws_res = wl_resource_get_user_data(resource);
	if (ws_res && ws_res->workspace && ws_res->workspace->display) {
		owl_invoke_workspace_callback(ws_res->workspace->display, OWL_WORKSPACE_EVENT_REMOVE, ws_res->workspace);
	}
}

static const struct ext_workspace_handle_v1_interface workspace_impl = {
	.destroy = workspace_handle_destroy,
	.activate = workspace_handle_activate,
	.deactivate = workspace_handle_deactivate,
	.assign = workspace_handle_assign,
	.remove = workspace_handle_remove,
};

static void workspace_resource_destroy(struct wl_resource *resource) {
	workspace_resource *ws_resource = wl_resource_get_user_data(resource);
	if (ws_resource) {
		wl_list_remove(&ws_resource->link);
		free(ws_resource);
	}
}

static void workspace_group_handle_create_workspace(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *name
    ) {
}

static void workspace_group_handle_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct ext_workspace_group_handle_v1_interface workspace_group_impl = {
	.create_workspace = workspace_group_handle_create_workspace,
	.destroy = workspace_group_handle_destroy,
};

static void workspace_group_resource_destroy(struct wl_resource *resource) {
	workspace_resource *ws_resource = wl_resource_get_user_data(resource);
	if (ws_resource) {
		wl_list_remove(&ws_resource->link);
		free(ws_resource);
	}
}

static void manager_handle_commit(struct wl_client *client, struct wl_resource *resource) {
}

static void manager_handle_stop(struct wl_client *client, struct wl_resource *resource) {
	ext_workspace_manager_v1_send_finished(resource);
}

static const struct ext_workspace_manager_v1_interface workspace_manager_impl = {
	.commit = manager_handle_commit,
	.stop = manager_handle_stop,
};

static void manager_resource_destroy(struct wl_resource *resource) {
	workspace_resource *ws_resource = wl_resource_get_user_data(resource);
	if (ws_resource) {
		wl_list_remove(&ws_resource->link);
		free(ws_resource);
	}
}

static void send_workspace_to_client(
        owl_display *display,
        owl_workspace *workspace,
        struct wl_resource *manager_resource,
        struct wl_resource *group_resource
    ) {
	struct wl_client *client = wl_resource_get_client(manager_resource);
	uint32_t version = wl_resource_get_version(manager_resource);

	struct wl_resource *ws_resource = wl_resource_create(client, &ext_workspace_handle_v1_interface, version, 0);
	if (!ws_resource) return;

	workspace_resource *ws_res = calloc(1, sizeof(workspace_resource));
	if (!ws_res) {
		wl_resource_destroy(ws_resource);
		return;
	}
	ws_res->resource = ws_resource;
	ws_res->workspace = workspace;
	wl_list_insert(&workspace->resources, &ws_res->link);

	wl_resource_set_implementation(ws_resource, &workspace_impl, ws_res, workspace_resource_destroy);

	ext_workspace_manager_v1_send_workspace(manager_resource, ws_resource);

	if (workspace->id) {
		ext_workspace_handle_v1_send_id(ws_resource, workspace->id);
	}
	ext_workspace_handle_v1_send_name(ws_resource, workspace->name);

	struct wl_array coords;
	wl_array_init(&coords);
	int32_t *coord = wl_array_add(&coords, sizeof(int32_t));
	if (coord) {
		*coord = workspace->coordinate;
		ext_workspace_handle_v1_send_coordinates(ws_resource, &coords);
	}
	wl_array_release(&coords);

	ext_workspace_handle_v1_send_state(ws_resource, workspace->state);
	ext_workspace_handle_v1_send_clients(ws_resource, workspace->clients);

	uint32_t capabilities = EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_ACTIVATE |
	                        EXT_WORKSPACE_HANDLE_V1_WORKSPACE_CAPABILITIES_DEACTIVATE;
	ext_workspace_handle_v1_send_capabilities(ws_resource, capabilities);

	ext_workspace_group_handle_v1_send_workspace_enter(group_resource, ws_resource);
}

static void workspace_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 1 ? version : 1;

	struct wl_resource *resource = wl_resource_create(client, &ext_workspace_manager_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	workspace_resource *ws_resource = calloc(1, sizeof(workspace_resource));
	if (!ws_resource) {
		wl_resource_destroy(resource);
		wl_client_post_no_memory(client);
		return;
	}
	ws_resource->resource = resource;
	ws_resource->workspace = NULL;
	wl_list_insert(&display->workspace_manager_resources, &ws_resource->link);

	wl_resource_set_implementation(resource, &workspace_manager_impl, ws_resource, manager_resource_destroy);

	struct wl_resource *group_resource = wl_resource_create(client,
		&ext_workspace_group_handle_v1_interface, bound_version, 0);
	if (!group_resource) return;

	workspace_resource *group_res = calloc(1, sizeof(workspace_resource));
	if (!group_res) {
		wl_resource_destroy(group_resource);
		return;
	}
	group_res->resource = group_resource;
	group_res->workspace = NULL;
	wl_list_insert(&display->workspace_group_resources, &group_res->link);

	wl_resource_set_implementation(group_resource, &workspace_group_impl, group_res, workspace_group_resource_destroy);

	ext_workspace_manager_v1_send_workspace_group(resource, group_resource);

	uint32_t group_capabilities = 0;
	ext_workspace_group_handle_v1_send_capabilities(group_resource, group_capabilities);

	owl_workspace *workspace;
	wl_list_for_each(workspace, &display->workspaces, link) {
		send_workspace_to_client(display, workspace, resource, group_resource);
	}

	ext_workspace_manager_v1_send_done(resource);
}

void owl_workspace_init(owl_display *display) {
	wl_list_init(&display->workspaces);
	wl_list_init(&display->workspace_manager_resources);
	wl_list_init(&display->workspace_group_resources);
	display->workspace_count = 0;

	for (int i = 0; i < 3; i++) {
		display->workspace_callback_count[i] = 0;
	}

	display->workspace_manager_global = wl_global_create(display->wayland_display,
		&ext_workspace_manager_v1_interface, 1, display, workspace_manager_bind);

	if (!display->workspace_manager_global) {
		fprintf(stderr, "owl: failed to create ext_workspace_manager_v1 global\n");
	}
}

void owl_workspace_cleanup(owl_display *display) {
	owl_workspace *workspace, *tmp;
	wl_list_for_each_safe(workspace, tmp, &display->workspaces, link) {
		wl_list_remove(&workspace->link);
		free(workspace->name);
		free(workspace->id);
		free(workspace);
	}

	if (display->workspace_manager_global) {
		wl_global_destroy(display->workspace_manager_global);
		display->workspace_manager_global = NULL;
	}
}

owl_workspace *owl_workspace_create(owl_display *display, const char *name) {
	owl_workspace *workspace = calloc(1, sizeof(owl_workspace));
	if (!workspace) return NULL;

	workspace->display = display;
	workspace->name = strdup(name);
	workspace->id = strdup(name);
	workspace->state = 0;
	workspace->coordinate = display->workspace_count;
	wl_list_init(&workspace->resources);
	wl_list_insert(display->workspaces.prev, &workspace->link);
	display->workspace_count++;

	workspace_resource *mgr_res;
	wl_list_for_each(mgr_res, &display->workspace_manager_resources, link) {
		workspace_resource *grp_res;
		wl_list_for_each(grp_res, &display->workspace_group_resources, link) {
			if (wl_resource_get_client(mgr_res->resource) == wl_resource_get_client(grp_res->resource)) {
				send_workspace_to_client(display, workspace, mgr_res->resource, grp_res->resource);
				ext_workspace_manager_v1_send_done(mgr_res->resource);
				break;
			}
		}
	}

	return workspace;
}

void owl_workspace_destroy(owl_workspace *workspace) {
	if (!workspace) return;

	workspace_resource *ws_res, *tmp;
	wl_list_for_each_safe(ws_res, tmp, &workspace->resources, link) {
		ext_workspace_handle_v1_send_removed(ws_res->resource);
	}

	workspace_resource *mgr_res;
	wl_list_for_each(mgr_res, &workspace->display->workspace_manager_resources, link) {
		ext_workspace_manager_v1_send_done(mgr_res->resource);
	}

	wl_list_for_each_safe(ws_res, tmp, &workspace->resources, link) {
		wl_list_remove(&ws_res->link);
		wl_resource_set_user_data(ws_res->resource, NULL);
		free(ws_res);
	}

	wl_list_remove(&workspace->link);
	workspace->display->workspace_count--;
	free(workspace->name);
	free(workspace->id);
	free(workspace);
}

void owl_workspace_set_state(owl_workspace *workspace, uint32_t state) {
	if (!workspace || workspace->state == state) return;

	workspace->state = state;

	workspace_resource *ws_res;
	wl_list_for_each(ws_res, &workspace->resources, link) {
		ext_workspace_handle_v1_send_state(ws_res->resource, state);
	}
}

void owl_workspace_set_clients(owl_workspace *workspace, uint32_t clients) {
	if (!workspace) return;

	if (workspace->clients == clients) {
		return;
	}

	workspace->clients = clients;

	workspace_resource *ws_res;
	wl_list_for_each(ws_res, &workspace->resources, link) {
		ext_workspace_handle_v1_send_clients(ws_res->resource, clients);
	}
}

void owl_workspace_set_coordinates(owl_workspace *workspace, int32_t x) {
	if (!workspace) return;

	workspace->coordinate = x;

	workspace_resource *ws_res;
	wl_list_for_each(ws_res, &workspace->resources, link) {
		struct wl_array coords;
		wl_array_init(&coords);
		int32_t *coord = wl_array_add(&coords, sizeof(int32_t));
		if (coord) {
			*coord = x;
			ext_workspace_handle_v1_send_coordinates(ws_res->resource, &coords);
		}
		wl_array_release(&coords);
	}
}

void owl_workspace_commit(owl_display *display) {
	if (!display) return;

	workspace_resource *mgr_res;
	wl_list_for_each(mgr_res, &display->workspace_manager_resources, link) {
		ext_workspace_manager_v1_send_done(mgr_res->resource);
	}
}

static struct wl_global *decoration_global = NULL;

static void decoration_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void decoration_set_mode(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t mode
    ) {
	zxdg_toplevel_decoration_v1_send_configure(resource, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static void decoration_unset_mode(struct wl_client *client, struct wl_resource *resource) {
	zxdg_toplevel_decoration_v1_send_configure(resource, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static const struct zxdg_toplevel_decoration_v1_interface decoration_impl = {
	.destroy = decoration_destroy,
	.set_mode = decoration_set_mode,
	.unset_mode = decoration_unset_mode,
};

static void deco_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void deco_manager_get_toplevel_decoration(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *toplevel
    ) {
	struct wl_resource *deco = wl_resource_create(client, &zxdg_toplevel_decoration_v1_interface, 1, id);
	if (!deco) {
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(deco, &decoration_impl, NULL, NULL);
	zxdg_toplevel_decoration_v1_send_configure(deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

static const struct zxdg_decoration_manager_v1_interface deco_manager_impl = {
	.destroy = deco_manager_destroy,
	.get_toplevel_decoration = deco_manager_get_toplevel_decoration,
};

static void deco_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client, &zxdg_decoration_manager_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &deco_manager_impl, NULL, NULL);
}

static struct wl_global *kde_decoration_global = NULL;

static void kde_decoration_release(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void kde_decoration_request_mode(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t mode
    ) {
	org_kde_kwin_server_decoration_send_mode(resource, mode);
}

static const struct org_kde_kwin_server_decoration_interface kde_decoration_impl = {
	.release = kde_decoration_release,
	.request_mode = kde_decoration_request_mode,
};

static void kde_deco_manager_create(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface
    ) {
	struct wl_resource *deco = wl_resource_create(client, &org_kde_kwin_server_decoration_interface, 1, id);
	if (!deco) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(deco, &kde_decoration_impl, NULL, NULL);
	org_kde_kwin_server_decoration_send_mode(deco, ORG_KDE_KWIN_SERVER_DECORATION_MODE_SERVER);
}

static const struct org_kde_kwin_server_decoration_manager_interface kde_deco_manager_impl = {
	.create = kde_deco_manager_create,
};

/**
 * gtk3 apps (firefox included) only know this older kde protocol, without it
 * they assume client side decorations
 */
static void kde_deco_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&org_kde_kwin_server_decoration_manager_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &kde_deco_manager_impl, NULL, NULL);
	org_kde_kwin_server_decoration_manager_send_default_mode(resource,
		ORG_KDE_KWIN_SERVER_DECORATION_MANAGER_MODE_SERVER);
}

void owl_decoration_init(owl_display *display) {
	decoration_global = wl_global_create(display->wayland_display,
		&zxdg_decoration_manager_v1_interface, 1, display, deco_manager_bind);

	if (!decoration_global) {
		fprintf(stderr, "owl: failed to create xdg-decoration global\n");
		return;
	}

	kde_decoration_global = wl_global_create(display->wayland_display,
		&org_kde_kwin_server_decoration_manager_interface, 1, display, kde_deco_manager_bind);
}

void owl_decoration_cleanup(owl_display *display) {
	if (decoration_global) {
		wl_global_destroy(decoration_global);
		decoration_global = NULL;
	}
	if (kde_decoration_global) {
		wl_global_destroy(kde_decoration_global);
		kde_decoration_global = NULL;
	}
}

static void screencopy_frame_destroy_handler(struct wl_resource *resource) {
	owl_screencopy_frame *frame = wl_resource_get_user_data(resource);
	if (!frame) return;

	owl_display *display = frame->display;
	for (int i = 0; i < display->screencopy_frame_count; i++) {
		if (display->screencopy_frames[i] == frame) {
			for (int j = i; j < display->screencopy_frame_count - 1; j++) {
				display->screencopy_frames[j] = display->screencopy_frames[j + 1];
			}
			display->screencopy_frame_count--;
			break;
		}
	}
	free(frame);
}

static void screencopy_frame_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wl_buffer_interface dmabuf_buffer_impl;

static void screencopy_frame_start(
        struct wl_resource *resource,
        struct wl_resource *buffer_resource,
        bool with_damage
    ) {
	owl_screencopy_frame *frame = wl_resource_get_user_data(resource);
	if (!frame) return;

	if (frame->state != OWL_SCREENCOPY_FRAME_PENDING) {
		wl_resource_post_error(resource, ZWLR_SCREENCOPY_FRAME_V1_ERROR_ALREADY_USED,
			"frame already used");
		return;
	}

	int32_t width = 0;
	int32_t height = 0;
	owl_shm_buffer *shm = NULL;
	owl_dmabuf_buffer *dmabuf = NULL;

	if (wl_resource_instance_of(buffer_resource, &wl_buffer_interface, &buffer_interface)) {
		shm = wl_resource_get_user_data(buffer_resource);
		if (shm && shm->pool && shm->pool->data) {
			width = shm->width;
			height = shm->height;
		} else {
			shm = NULL;
		}
	} else if (wl_resource_instance_of(buffer_resource, &wl_buffer_interface, &dmabuf_buffer_impl)) {
		dmabuf = wl_resource_get_user_data(buffer_resource);
		if (dmabuf) {
			width = dmabuf->width;
			height = dmabuf->height;
		}
	}

	if (!shm && !dmabuf) {
		wl_resource_post_error(resource, ZWLR_SCREENCOPY_FRAME_V1_ERROR_INVALID_BUFFER,
			"invalid buffer");
		return;
	}

	if (width != frame->width || height != frame->height) {
		wl_resource_post_error(resource, ZWLR_SCREENCOPY_FRAME_V1_ERROR_INVALID_BUFFER,
			"buffer dimensions mismatch: expected %dx%d, got %dx%d",
			frame->width, frame->height, width, height);
		return;
	}

	frame->buffer = shm;
	frame->dmabuf = dmabuf;
	frame->state = OWL_SCREENCOPY_FRAME_COPYING;
	frame->with_damage = with_damage;

	if (frame->output) {
		owl_render_frame(frame->display, frame->output);
	}
}

static void screencopy_frame_copy(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *buffer_resource
    ) {
	screencopy_frame_start(resource, buffer_resource, false);
}

static void screencopy_frame_copy_with_damage(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *buffer_resource
    ) {
	screencopy_frame_start(resource, buffer_resource, true);
}

static const struct zwlr_screencopy_frame_v1_interface screencopy_frame_impl = {
	.copy = screencopy_frame_copy,
	.destroy = screencopy_frame_destroy,
	.copy_with_damage = screencopy_frame_copy_with_damage,
};

static owl_output *output_from_wl_output(
        owl_display *display,
        struct wl_resource *output_resource
    ) {
	owl_output *wanted = output_resource ? wl_resource_get_user_data(output_resource) : NULL;
	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i] == wanted) return wanted;
	}
	return display->output_count > 0 ? display->outputs[0] : NULL;
}

static owl_screencopy_frame *create_screencopy_frame(
        owl_display *display,
        struct wl_client *client,
        uint32_t id,
        owl_output *output,
        int32_t x,
        int32_t y,
        int32_t w,
        int32_t h,
        bool overlay_cursor,
        uint32_t version
    ) {
	owl_screencopy_frame *frame = calloc(1, sizeof(owl_screencopy_frame));
	if (!frame) return NULL;

	frame->display = display;
	frame->output = output;
	frame->state = OWL_SCREENCOPY_FRAME_PENDING;
	frame->x = x;
	frame->y = y;
	frame->width = w;
	frame->height = h;
	frame->overlay_cursor = overlay_cursor;

	frame->resource = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, version, id);
	if (!frame->resource) {
		free(frame);
		return NULL;
	}

	wl_resource_set_implementation(frame->resource, &screencopy_frame_impl, frame, screencopy_frame_destroy_handler);

	if (display->screencopy_frame_count < OWL_MAX_SCREENCOPY_FRAMES) {
		display->screencopy_frames[display->screencopy_frame_count++] = frame;
	}

	uint32_t stride = w * 4;
	zwlr_screencopy_frame_v1_send_buffer(frame->resource, WL_SHM_FORMAT_XRGB8888, w, h, stride);
	if (version >= 3) {
		if (display->dmabuf_import_supported) {
			zwlr_screencopy_frame_v1_send_linux_dmabuf(frame->resource, DRM_FORMAT_XRGB8888, w, h);
		}
		zwlr_screencopy_frame_v1_send_buffer_done(frame->resource);
	}

	return frame;
}

static void screencopy_manager_capture_output(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t frame_id,
        int32_t overlay_cursor,
        struct wl_resource *output_resource
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_output *output = output_from_wl_output(display, output_resource);
	uint32_t version = wl_resource_get_version(resource);

	if (!output) {
		struct wl_resource *frame_resource = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, version, frame_id);
		if (frame_resource) {
			wl_resource_set_implementation(frame_resource, &screencopy_frame_impl, NULL, NULL);
			zwlr_screencopy_frame_v1_send_failed(frame_resource);
		}
		return;
	}

	owl_screencopy_frame *frame = create_screencopy_frame(display, client, frame_id, output,
		0, 0, output->pixel_width, output->pixel_height, overlay_cursor != 0, version);

	if (!frame) {
		wl_resource_post_no_memory(resource);
	}
}

static void screencopy_manager_capture_output_region(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t frame_id,
        int32_t overlay_cursor,
        struct wl_resource *output_resource,
        int32_t x,
        int32_t y,
        int32_t w,
        int32_t h
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_output *output = output_from_wl_output(display, output_resource);
	uint32_t version = wl_resource_get_version(resource);

	if (!output) {
		struct wl_resource *frame_resource = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, version, frame_id);
		if (frame_resource) {
			wl_resource_set_implementation(frame_resource, &screencopy_frame_impl, NULL, NULL);
			zwlr_screencopy_frame_v1_send_failed(frame_resource);
		}
		return;
	}

	int right = (int)lroundf((x + w) * output->scale);
	int bottom = (int)lroundf((y + h) * output->scale);
	x = (int)lroundf(x * output->scale);
	y = (int)lroundf(y * output->scale);
	w = right - x;
	h = bottom - y;

	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x + w > output->pixel_width) w = output->pixel_width - x;
	if (y + h > output->pixel_height) h = output->pixel_height - y;
	if (w <= 0 || h <= 0) {
		struct wl_resource *frame_resource = wl_resource_create(client, &zwlr_screencopy_frame_v1_interface, version, frame_id);
		if (frame_resource) {
			wl_resource_set_implementation(frame_resource, &screencopy_frame_impl, NULL, NULL);
			zwlr_screencopy_frame_v1_send_failed(frame_resource);
		}
		return;
	}

	owl_screencopy_frame *frame = create_screencopy_frame(display, client, frame_id, output,
		x, y, w, h, overlay_cursor != 0, version);

	if (!frame) {
		wl_resource_post_no_memory(resource);
	}
}

static void screencopy_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwlr_screencopy_manager_v1_interface screencopy_manager_impl = {
	.capture_output = screencopy_manager_capture_output,
	.capture_output_region = screencopy_manager_capture_output_region,
	.destroy = screencopy_manager_destroy,
};

static void screencopy_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 3 ? version : 3;

	struct wl_resource *resource = wl_resource_create(client, &zwlr_screencopy_manager_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &screencopy_manager_impl, display, NULL);
}

void owl_screencopy_init(owl_display *display) {
	display->screencopy_manager_global = wl_global_create(display->wayland_display,
		&zwlr_screencopy_manager_v1_interface, 3, display, screencopy_manager_bind);

	if (!display->screencopy_manager_global) {
		fprintf(stderr, "owl: failed to create screencopy global\n");
		return;
	}
}

void owl_screencopy_cleanup(owl_display *display) {
	if (display->screencopy_manager_global) {
		wl_global_destroy(display->screencopy_manager_global);
		display->screencopy_manager_global = NULL;
	}
}

void owl_primary_source_send(owl_primary_source *source, const char *mime_type, int fd) {
	if (!source || !source->resource) return;
	if (source->control) ext_data_control_source_v1_send_send(source->resource, mime_type, fd);
	else zwp_primary_selection_source_v1_send_send(source->resource, mime_type, fd);
}

static void primary_source_cancel(owl_primary_source *source) {
	if (!source || !source->resource) return;
	if (source->control) ext_data_control_source_v1_send_cancelled(source->resource);
	else zwp_primary_selection_source_v1_send_cancelled(source->resource);
}

void owl_primary_source_release(owl_primary_source *source) {
	owl_display *display = source->display;
	bool was_selection = display->primary_source == source;
	if (was_selection) {
		display->primary_source = NULL;
	}

	owl_primary_offer *offer, *tmp;
	wl_list_for_each_safe(offer, tmp, &source->offers, link) {
		offer->source = NULL;
		wl_list_remove(&offer->link);
		wl_list_init(&offer->link);
	}

	for (int i = 0; i < source->mime_type_count; i++) {
		free(source->mime_types[i]);
	}
	free(source);

	if (was_selection) owl_data_control_send_primary(display);
}

static void primary_source_destroy_handler(struct wl_resource *resource) {
	owl_primary_source *source = wl_resource_get_user_data(resource);
	if (source) owl_primary_source_release(source);
}

static void primary_source_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void primary_source_offer(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type
    ) {
	owl_primary_source *source = wl_resource_get_user_data(resource);
	if (!source || source->mime_type_count >= OWL_MAX_MIME_TYPES) return;

	source->mime_types[source->mime_type_count++] = strdup(mime_type);
}

static const struct zwp_primary_selection_source_v1_interface primary_source_impl = {
	.offer = primary_source_offer,
	.destroy = primary_source_destroy,
};

static void primary_offer_destroy_handler(struct wl_resource *resource) {
	owl_primary_offer *offer = wl_resource_get_user_data(resource);
	if (!offer) return;
	if (offer->source) {
		wl_list_remove(&offer->link);
	}
	free(offer);
}

static void primary_offer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void primary_offer_receive(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type,
        int32_t fd
    ) {
	owl_primary_offer *offer = wl_resource_get_user_data(resource);
	if (!offer || !offer->source || !offer->source->resource) {
		close(fd);
		return;
	}

	owl_primary_source_send(offer->source, mime_type, fd);
	close(fd);
}

static const struct zwp_primary_selection_offer_v1_interface primary_offer_impl = {
	.receive = primary_offer_receive,
	.destroy = primary_offer_destroy,
};

static owl_primary_offer *create_primary_offer(
        owl_display *display,
        struct wl_resource *device_resource,
        owl_primary_source *source
    ) {
	owl_primary_offer *offer = calloc(1, sizeof(owl_primary_offer));
	if (!offer) return NULL;

	offer->display = display;
	offer->source = source;
	wl_list_insert(&source->offers, &offer->link);

	uint32_t version = wl_resource_get_version(device_resource);
	offer->resource = wl_resource_create(wl_resource_get_client(device_resource),
		&zwp_primary_selection_offer_v1_interface, version, 0);
	if (!offer->resource) {
		wl_list_remove(&offer->link);
		free(offer);
		return NULL;
	}

	wl_resource_set_implementation(offer->resource, &primary_offer_impl, offer,
		primary_offer_destroy_handler);

	zwp_primary_selection_device_v1_send_data_offer(device_resource, offer->resource);

	for (int i = 0; i < source->mime_type_count; i++) {
		zwp_primary_selection_offer_v1_send_offer(offer->resource, source->mime_types[i]);
	}

	return offer;
}

static void primary_device_destroy_handler(struct wl_resource *resource) {
	owl_primary_device *device = wl_resource_get_user_data(resource);
	if (!device) return;
	wl_list_remove(&device->link);
	free(device);
}

static void primary_device_set_selection(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *source_resource,
        uint32_t serial
    ) {
	owl_primary_device *device = wl_resource_get_user_data(resource);
	if (!device) return;

	owl_display *display = device->display;
	owl_primary_source *source = source_resource ? wl_resource_get_user_data(source_resource) : NULL;

	display->primary_serial = serial;
	owl_primary_set(display, source);
}

static void primary_device_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwp_primary_selection_device_v1_interface primary_device_impl = {
	.set_selection = primary_device_set_selection,
	.destroy = primary_device_destroy,
};

static void primary_manager_create_source(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_primary_source *source = calloc(1, sizeof(owl_primary_source));
	if (!source) {
		wl_resource_post_no_memory(resource);
		return;
	}

	source->display = display;
	wl_list_init(&source->offers);
	uint32_t version = wl_resource_get_version(resource);
	source->resource = wl_resource_create(client, &zwp_primary_selection_source_v1_interface,
		version, id);
	if (!source->resource) {
		free(source);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(source->resource, &primary_source_impl, source,
		primary_source_destroy_handler);
}

static void primary_manager_get_device(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *seat
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_primary_device *device = calloc(1, sizeof(owl_primary_device));
	if (!device) {
		wl_resource_post_no_memory(resource);
		return;
	}

	device->display = display;
	device->client = client;
	uint32_t version = wl_resource_get_version(resource);
	device->resource = wl_resource_create(client, &zwp_primary_selection_device_v1_interface,
		version, id);
	if (!device->resource) {
		free(device);
		wl_resource_post_no_memory(resource);
		return;
	}

	wl_resource_set_implementation(device->resource, &primary_device_impl, device,
		primary_device_destroy_handler);
	wl_list_insert(&display->primary_devices, &device->link);
}

static void primary_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwp_primary_selection_device_manager_v1_interface primary_manager_impl = {
	.create_source = primary_manager_create_source,
	.get_device = primary_manager_get_device,
	.destroy = primary_manager_destroy,
};

static void primary_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 1 ? version : 1;

	struct wl_resource *resource = wl_resource_create(client,
		&zwp_primary_selection_device_manager_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &primary_manager_impl, display, NULL);
}

void owl_primary_send_offer(owl_display *display, struct wl_client *client) {
	if (!display->primary_source) {
		owl_primary_device *dev;
		wl_list_for_each(dev, &display->primary_devices, link) {
			if (dev->client == client) {
				zwp_primary_selection_device_v1_send_selection(dev->resource, NULL);
			}
		}
		return;
	}

	owl_primary_device *dev;
	wl_list_for_each(dev, &display->primary_devices, link) {
		if (dev->client == client) {
			owl_primary_offer *offer = create_primary_offer(display, dev->resource,
				display->primary_source);
			if (offer) {
				zwp_primary_selection_device_v1_send_selection(dev->resource, offer->resource);
			}
		}
	}
}

/**
 * same as owl_selection_set but for primary
 */
void owl_primary_set(owl_display *display, owl_primary_source *source) {
	owl_primary_source *old = display->primary_source;
	if (old && old != source) primary_source_cancel(old);

	display->primary_source = source;

	if (display->keyboard_focus) {
		struct wl_client *focus_client = wl_resource_get_client(display->keyboard_focus->resource);
		owl_primary_send_offer(display, focus_client);
	}
	owl_data_control_send_primary(display);
}

void owl_primary_selection_init(owl_display *display) {
	wl_list_init(&display->primary_devices);
	display->primary_source = NULL;

	display->primary_selection_manager_global = wl_global_create(display->wayland_display,
		&zwp_primary_selection_device_manager_v1_interface, 1, display, primary_manager_bind);

	if (!display->primary_selection_manager_global) {
		fprintf(stderr, "owl: failed to create primary selection global\n");
		return;
	}
}

void owl_primary_selection_cleanup(owl_display *display) {
	if (display->primary_selection_manager_global) {
		wl_global_destroy(display->primary_selection_manager_global);
		display->primary_selection_manager_global = NULL;
	}
}

static void client_destroyed(struct wl_listener *listener, void *data) {
	wl_list_remove(&listener->link);
	free(listener);
}

static void client_created(struct wl_listener *listener, void *data) {
	struct wl_client *client = data;

	struct wl_listener *destroy_listener = malloc(sizeof(struct wl_listener));
	if (destroy_listener) {
		destroy_listener->notify = client_destroyed;
		wl_client_add_destroy_listener(client, destroy_listener);
	}
}

static struct wl_listener client_created_listener = {
	.notify = client_created,
};

static bool drm_has_connected_output(int fd) {
	drmModeRes *resources = drmModeGetResources(fd);
	if (!resources) return false;

	bool connected = false;
	for (int i = 0; i < resources->count_connectors && !connected; i++) {
		drmModeConnector *connector = drmModeGetConnector(fd, resources->connectors[i]);
		if (!connector) continue;
		connected = connector->connection == DRM_MODE_CONNECTED && connector->count_modes > 0;
		drmModeFreeConnector(connector);
	}
	drmModeFreeResources(resources);
	return connected;
}

/**
 * picks the first card with a monitor plugged in, so an unused igpu on card0
 * doesn't win. falls back to the first usable card if nothing is connected
 */
static int open_drm_device(owl_display *display) {
	const char *drm_paths[] = {
		"/dev/dri/card0", "/dev/dri/card1", "/dev/dri/card2", "/dev/dri/card3", NULL
	};
	int fallback = -1;

	for (int i = 0; drm_paths[i] != NULL; i++) {
		int fd = owl_session_open_device(display, drm_paths[i]);
		if (fd < 0) continue;

		uint64_t has_dumb = 0;
		if (drmGetCap(fd, DRM_CAP_DUMB_BUFFER, &has_dumb) < 0 || !has_dumb) {
			owl_session_close_device(display, fd);
			continue;
		}

		if (drm_has_connected_output(fd)) {
			if (fallback >= 0) owl_session_close_device(display, fallback);
			return fd;
		}

		if (fallback < 0) {
			fallback = fd;
		} else {
			owl_session_close_device(display, fd);
		}
	}

	return fallback;
}

static bool init_gbm(owl_display *display) {
	display->gbm_device = gbm_create_device(display->drm_fd);
	if (!display->gbm_device) {
		fprintf(stderr, "owl: failed to create GBM device\n");
		return false;
	}
	return true;
}

static PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display_ext = NULL;

static bool init_egl(owl_display *display) {
	get_platform_display_ext = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
		eglGetProcAddress("eglGetPlatformDisplayEXT");

	if (get_platform_display_ext) {
		display->egl_display = get_platform_display_ext(EGL_PLATFORM_GBM_KHR, display->gbm_device, NULL);
	} else {
		display->egl_display = eglGetDisplay((EGLNativeDisplayType)display->gbm_device);
	}

	if (display->egl_display == EGL_NO_DISPLAY) {
		fprintf(stderr, "owl: failed to get EGL display\n");
		return false;
	}

	EGLint major, minor;
	if (!eglInitialize(display->egl_display, &major, &minor)) {
		fprintf(stderr, "owl: failed to initialize EGL\n");
		return false;
	}

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		fprintf(stderr, "owl: failed to bind OpenGL ES API\n");
		return false;
	}

	EGLint config_attribs[] = {
		EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
		EGL_RED_SIZE, 8,
		EGL_GREEN_SIZE, 8,
		EGL_BLUE_SIZE, 8,
		EGL_ALPHA_SIZE, 8,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_NONE
	};

	EGLint num_configs;
	if (!eglChooseConfig(display->egl_display, config_attribs, &display->egl_config, 1, &num_configs) || num_configs < 1) {
		fprintf(stderr, "owl: failed to choose EGL config\n");
		return false;
	}

	EGLint context_attribs[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	display->egl_context = eglCreateContext(display->egl_display, display->egl_config, EGL_NO_CONTEXT, context_attribs);

	if (display->egl_context == EGL_NO_CONTEXT) {
		fprintf(stderr, "owl: failed to create EGL context\n");
		return false;
	}

	return true;
}

static void page_flip_handler(
        int fd,
        unsigned int sequence,
        unsigned int tv_sec,
        unsigned int tv_usec,
        void *user_data
    ) {
	owl_output *output = user_data;

	if (output && output->page_flip_pending) {
		output->page_flip_pending = false;
		if (output->current_bo) {
			gbm_surface_release_buffer(output->gbm_surface, output->current_bo);
		}
		output->current_bo = output->next_bo;
		output->next_bo = NULL;

		if (output->display && output->frame_requested) {
			owl_render_frame(output->display, output);
		}
	}
}

static void handle_drm_event(int fd) {
	drmEventContext event_context = {
		.version = 2,
		.page_flip_handler = page_flip_handler,
	};
	drmHandleEvent(fd, &event_context);
}

typedef struct owl_dmabuf_table_entry {
	uint32_t format;
	uint32_t padding;
	uint64_t modifier;
} owl_dmabuf_table_entry;

static int dmabuf_table_fd = -1;
static uint32_t dmabuf_table_entries = 0;
static dev_t dmabuf_main_device = 0;

static void dmabuf_buffer_destroy_handler(struct wl_resource *resource) {
	owl_dmabuf_buffer *buffer = wl_resource_get_user_data(resource);
	if (buffer) {
		owl_screencopy_drop_buffer(buffer->display, buffer);
	}
	owl_dmabuf_buffer_destroy(buffer);
}

static void dmabuf_buffer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wl_buffer_interface dmabuf_buffer_impl = {
	.destroy = dmabuf_buffer_destroy,
};

static void dmabuf_params_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void dmabuf_params_destroy_handler(struct wl_resource *resource) {
	owl_dmabuf_params *params = wl_resource_get_user_data(resource);
	if (!params) return;

	for (int i = 0; i < OWL_MAX_DMABUF_PLANES; i++) {
		if (params->fds[i] >= 0)
			close(params->fds[i]);
	}
	free(params);
}

static void dmabuf_params_add(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t fd,
        uint32_t plane_idx,
        uint32_t offset,
        uint32_t stride,
        uint32_t modifier_hi,
        uint32_t modifier_lo
    ) {
	owl_dmabuf_params *params = wl_resource_get_user_data(resource);
	if (!params) return;

	if (plane_idx >= OWL_MAX_DMABUF_PLANES) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_IDX,
			"plane index %u too large", plane_idx);
		close(fd);
		return;
	}

	if (params->planes_set[plane_idx]) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_PLANE_SET,
			"plane %u already set", plane_idx);
		close(fd);
		return;
	}

	uint64_t modifier = ((uint64_t)modifier_hi << 32) | modifier_lo;
	if (params->plane_count > 0 && params->modifier != modifier) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_FORMAT,
			"modifier mismatch");
		close(fd);
		return;
	}

	params->fds[plane_idx] = fd;
	params->offsets[plane_idx] = offset;
	params->strides[plane_idx] = stride;
	params->modifier = modifier;
	params->planes_set[plane_idx] = true;
	params->plane_count++;
}

static owl_dmabuf_buffer *create_dmabuf_buffer(
        owl_dmabuf_params *params,
        int32_t width,
        int32_t height,
        uint32_t format,
        uint32_t flags
    ) {
	if (width <= 0 || height <= 0) return NULL;

	for (int i = 0; i < params->plane_count; i++) {
		if (!params->planes_set[i])
			return NULL;
	}

	owl_dmabuf_buffer *buffer = calloc(1, sizeof(owl_dmabuf_buffer));
	if (!buffer) return NULL;

	buffer->display = params->display;
	buffer->width = width;
	buffer->height = height;
	buffer->format = format;
	buffer->flags = flags;
	buffer->modifier = params->modifier;
	buffer->plane_count = params->plane_count;

	for (int i = 0; i < params->plane_count; i++) {
		buffer->fds[i] = params->fds[i];
		buffer->offsets[i] = params->offsets[i];
		buffer->strides[i] = params->strides[i];
		params->fds[i] = -1;
	}

	for (int i = params->plane_count; i < OWL_MAX_DMABUF_PLANES; i++)
		buffer->fds[i] = -1;

	return buffer;
}

static void dmabuf_params_create(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t width,
        int32_t height,
        uint32_t format,
        uint32_t flags
    ) {
	owl_dmabuf_params *params = wl_resource_get_user_data(resource);
	if (!params) return;

	if (params->used) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
			"params already used");
		return;
	}
	params->used = true;

	owl_dmabuf_buffer *buffer = create_dmabuf_buffer(params, width, height, format, flags);
	if (!buffer) {
		zwp_linux_buffer_params_v1_send_failed(resource);
		return;
	}

	struct wl_resource *buffer_resource = wl_resource_create(client, &wl_buffer_interface, 1, 0);
	if (!buffer_resource) {
		owl_dmabuf_buffer_destroy(buffer);
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(buffer_resource, &dmabuf_buffer_impl, buffer,
		dmabuf_buffer_destroy_handler);
	buffer->resource = buffer_resource;

	zwp_linux_buffer_params_v1_send_created(resource, buffer_resource);
}

static void dmabuf_params_create_immed(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t buffer_id,
        int32_t width,
        int32_t height,
        uint32_t format,
        uint32_t flags
    ) {
	owl_dmabuf_params *params = wl_resource_get_user_data(resource);
	if (!params) return;

	if (params->used) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_ALREADY_USED,
			"params already used");
		return;
	}
	params->used = true;

	owl_dmabuf_buffer *buffer = create_dmabuf_buffer(params, width, height, format, flags);
	if (!buffer) {
		wl_resource_post_error(resource, ZWP_LINUX_BUFFER_PARAMS_V1_ERROR_INVALID_WL_BUFFER,
			"failed to create buffer");
		return;
	}

	struct wl_resource *buffer_resource = wl_resource_create(client, &wl_buffer_interface, 1, buffer_id);
	if (!buffer_resource) {
		owl_dmabuf_buffer_destroy(buffer);
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(buffer_resource, &dmabuf_buffer_impl, buffer,
		dmabuf_buffer_destroy_handler);
	buffer->resource = buffer_resource;
}

static const struct zwp_linux_buffer_params_v1_interface dmabuf_params_impl = {
	.destroy = dmabuf_params_destroy,
	.add = dmabuf_params_add,
	.create = dmabuf_params_create,
	.create_immed = dmabuf_params_create_immed,
};

static void dmabuf_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void dmabuf_create_params(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t params_id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_dmabuf_params *params = calloc(1, sizeof(owl_dmabuf_params));
	if (!params) {
		wl_client_post_no_memory(client);
		return;
	}

	params->display = display;
	for (int i = 0; i < OWL_MAX_DMABUF_PLANES; i++)
		params->fds[i] = -1;

	uint32_t version = wl_resource_get_version(resource);
	struct wl_resource *params_resource = wl_resource_create(client,
		&zwp_linux_buffer_params_v1_interface, version, params_id);
	if (!params_resource) {
		free(params);
		wl_client_post_no_memory(client);
		return;
	}

	params->resource = params_resource;
	wl_resource_set_implementation(params_resource, &dmabuf_params_impl, params,
		dmabuf_params_destroy_handler);
}

static void dmabuf_feedback_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwp_linux_dmabuf_feedback_v1_interface dmabuf_feedback_impl = {
	.destroy = dmabuf_feedback_destroy,
};

/**
 * one tranche holding every format the gpu can import, all on the device we
 * render with
 */
static void dmabuf_send_feedback(
        owl_display *display,
        struct wl_client *client,
        struct wl_resource *manager,
        uint32_t id
    ) {
	struct wl_resource *feedback = wl_resource_create(client,
		&zwp_linux_dmabuf_feedback_v1_interface, wl_resource_get_version(manager), id);
	if (!feedback) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(feedback, &dmabuf_feedback_impl, NULL, NULL);

	struct wl_array device;
	wl_array_init(&device);
	dev_t *dev = wl_array_add(&device, sizeof(dev_t));
	struct wl_array indices;
	wl_array_init(&indices);
	uint16_t *index = wl_array_add(&indices, dmabuf_table_entries * sizeof(uint16_t));
	if (!dev || !index) {
		wl_array_release(&device);
		wl_array_release(&indices);
		wl_client_post_no_memory(client);
		return;
	}
	*dev = dmabuf_main_device;
	for (uint32_t i = 0; i < dmabuf_table_entries; i++) index[i] = (uint16_t)i;

	zwp_linux_dmabuf_feedback_v1_send_format_table(feedback, dmabuf_table_fd,
		dmabuf_table_entries * sizeof(owl_dmabuf_table_entry));
	zwp_linux_dmabuf_feedback_v1_send_main_device(feedback, &device);
	zwp_linux_dmabuf_feedback_v1_send_tranche_target_device(feedback, &device);
	zwp_linux_dmabuf_feedback_v1_send_tranche_flags(feedback, 0);
	zwp_linux_dmabuf_feedback_v1_send_tranche_formats(feedback, &indices);
	zwp_linux_dmabuf_feedback_v1_send_tranche_done(feedback);
	zwp_linux_dmabuf_feedback_v1_send_done(feedback);

	wl_array_release(&device);
	wl_array_release(&indices);
}

static void dmabuf_get_default_feedback(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	dmabuf_send_feedback(wl_resource_get_user_data(resource), client, resource, id);
}

static void dmabuf_get_surface_feedback(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface
    ) {
	dmabuf_send_feedback(wl_resource_get_user_data(resource), client, resource, id);
}

static const struct zwp_linux_dmabuf_v1_interface dmabuf_impl = {
	.destroy = dmabuf_destroy,
	.create_params = dmabuf_create_params,
	.get_default_feedback = dmabuf_get_default_feedback,
	.get_surface_feedback = dmabuf_get_surface_feedback,
};

static void dmabuf_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t max_version = dmabuf_table_fd >= 0 ? 4 : 3;
	uint32_t bound_version = version < max_version ? version : max_version;

	struct wl_resource *resource = wl_resource_create(client,
		&zwp_linux_dmabuf_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &dmabuf_impl, display, NULL);
	if (bound_version >= 4) return;

	for (int i = 0; i < display->dmabuf_format_count; i++) {
		owl_drm_format *fmt = &display->dmabuf_formats[i];
		if (fmt->modifier_count == 0) zwp_linux_dmabuf_v1_send_format(resource, fmt->format);
		for (int j = 0; j < fmt->modifier_count; j++) {
			uint64_t mod = fmt->modifiers[j];
			zwp_linux_dmabuf_v1_send_modifier(resource, fmt->format,
				mod >> 32, mod & 0xFFFFFFFF);
		}
	}
}

/**
 * version 4 clients read formats from a shared table instead of events.
 * xwayland wants this before it turns on gpu rendering
 */
static void dmabuf_build_format_table(owl_display *display) {
	struct stat drm_stat;
	if (fstat(display->drm_fd, &drm_stat) != 0) return;

	uint32_t entries = 0;
	for (int i = 0; i < display->dmabuf_format_count; i++) {
		int count = display->dmabuf_formats[i].modifier_count;
		entries += count > 0 ? count : 1;
	}
	if (entries == 0 || entries > UINT16_MAX) return;

	size_t size = entries * sizeof(owl_dmabuf_table_entry);
	int fd = memfd_create("owl-dmabuf-formats", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0) return;
	if (ftruncate(fd, size) != 0) {
		close(fd);
		return;
	}

	owl_dmabuf_table_entry *table = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (table == MAP_FAILED) {
		close(fd);
		return;
	}

	uint32_t next = 0;
	for (int i = 0; i < display->dmabuf_format_count; i++) {
		owl_drm_format *fmt = &display->dmabuf_formats[i];
		if (fmt->modifier_count == 0) {
			table[next].format = fmt->format;
			table[next].modifier = DRM_FORMAT_MOD_INVALID;
			next++;
		}
		for (int j = 0; j < fmt->modifier_count; j++) {
			table[next].format = fmt->format;
			table[next].modifier = fmt->modifiers[j];
			next++;
		}
	}
	munmap(table, size);
	fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_WRITE);

	dmabuf_table_fd = fd;
	dmabuf_table_entries = entries;
	dmabuf_main_device = drm_stat.st_rdev;
}

void owl_dmabuf_init(owl_display *display) {
	if (display->headless) return;
	if (!display->dmabuf_import_supported) {
		fprintf(stderr, "owl: dmabuf import not supported, skipping\n");
		return;
	}

	dmabuf_build_format_table(display);

	display->dmabuf_global = wl_global_create(display->wayland_display,
		&zwp_linux_dmabuf_v1_interface, dmabuf_table_fd >= 0 ? 4 : 3, display, dmabuf_bind);

	if (!display->dmabuf_global) {
		fprintf(stderr, "owl: failed to create dmabuf global\n");
		return;
	}
}

void owl_dmabuf_cleanup(owl_display *display) {
	if (display->dmabuf_global) {
		wl_global_destroy(display->dmabuf_global);
		display->dmabuf_global = NULL;
	}
	if (dmabuf_table_fd >= 0) {
		close(dmabuf_table_fd);
		dmabuf_table_fd = -1;
	}
}

static void viewport_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void viewport_destroy_handler(struct wl_resource *resource) {
	owl_viewport *viewport = wl_resource_get_user_data(resource);
	if (!viewport) return;

	if (viewport->surface) {
		viewport->surface->viewport = NULL;
		viewport->surface->pending.viewport.has_src = false;
		viewport->surface->pending.viewport.has_dst = false;
	}
	free(viewport);
}

static void viewport_set_source(
        struct wl_client *client,
        struct wl_resource *resource,
        wl_fixed_t x,
        wl_fixed_t y,
        wl_fixed_t width,
        wl_fixed_t height
    ) {
	owl_viewport *viewport = wl_resource_get_user_data(resource);
	if (!viewport || !viewport->surface) {
		wl_resource_post_error(resource, WP_VIEWPORT_ERROR_NO_SURFACE, "surface destroyed");
		return;
	}

	double dx = wl_fixed_to_double(x);
	double dy = wl_fixed_to_double(y);
	double dw = wl_fixed_to_double(width);
	double dh = wl_fixed_to_double(height);

	if (dx == -1.0 && dy == -1.0 && dw == -1.0 && dh == -1.0) {
		viewport->surface->pending.viewport.has_src = false;
		return;
	}

	if (dx < 0 || dy < 0 || dw <= 0 || dh <= 0) {
		wl_resource_post_error(resource, WP_VIEWPORT_ERROR_BAD_VALUE, "invalid source rectangle");
		return;
	}

	viewport->surface->pending.viewport.has_src = true;
	viewport->surface->pending.viewport.src_x = dx;
	viewport->surface->pending.viewport.src_y = dy;
	viewport->surface->pending.viewport.src_width = dw;
	viewport->surface->pending.viewport.src_height = dh;
}

static void viewport_set_destination(
        struct wl_client *client,
        struct wl_resource *resource,
        int32_t width,
        int32_t height
    ) {
	owl_viewport *viewport = wl_resource_get_user_data(resource);
	if (!viewport || !viewport->surface) {
		wl_resource_post_error(resource, WP_VIEWPORT_ERROR_NO_SURFACE, "surface destroyed");
		return;
	}

	if (width == -1 && height == -1) {
		viewport->surface->pending.viewport.has_dst = false;
		return;
	}

	if (width <= 0 || height <= 0) {
		wl_resource_post_error(resource, WP_VIEWPORT_ERROR_BAD_VALUE, "invalid destination size");
		return;
	}

	viewport->surface->pending.viewport.has_dst = true;
	viewport->surface->pending.viewport.dst_width = width;
	viewport->surface->pending.viewport.dst_height = height;
}

static const struct wp_viewport_interface viewport_impl = {
	.destroy = viewport_destroy,
	.set_source = viewport_set_source,
	.set_destination = viewport_set_destination,
};

static void viewporter_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void viewporter_get_viewport(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource
    ) {
	owl_surface *surface = wl_resource_get_user_data(surface_resource);

	if (!surface) {
		wl_resource_post_error(resource, WP_VIEWPORTER_ERROR_VIEWPORT_EXISTS, "invalid surface");
		return;
	}

	if (surface->viewport) {
		wl_resource_post_error(resource, WP_VIEWPORTER_ERROR_VIEWPORT_EXISTS,
			"surface already has viewport");
		return;
	}

	owl_viewport *viewport = calloc(1, sizeof(owl_viewport));
	if (!viewport) {
		wl_client_post_no_memory(client);
		return;
	}

	viewport->surface = surface;
	viewport->resource = wl_resource_create(client, &wp_viewport_interface, 1, id);
	if (!viewport->resource) {
		free(viewport);
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(viewport->resource, &viewport_impl, viewport, viewport_destroy_handler);
	surface->viewport = viewport;
}

static const struct wp_viewporter_interface viewporter_impl = {
	.destroy = viewporter_destroy,
	.get_viewport = viewporter_get_viewport,
};

static void viewporter_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	struct wl_resource *resource = wl_resource_create(client, &wp_viewporter_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &viewporter_impl, display, NULL);
}

static void owl_viewporter_init(owl_display *display) {
	display->viewporter_global = wl_global_create(display->wayland_display,
		&wp_viewporter_interface, 1, display, viewporter_bind);

	if (!display->viewporter_global) {
		fprintf(stderr, "owl: failed to create viewporter global\n");
		return;
	}
}

static void session_lock_surface_destroy_handler(struct wl_resource *resource) {
	owl_session_lock_surface *lock_surface = wl_resource_get_user_data(resource);
	if (!lock_surface) return;

	owl_display *display = lock_surface->display;
	for (int i = 0; i < display->lock_surface_count; i++) {
		if (display->lock_surfaces[i] == lock_surface) {
			memmove(&display->lock_surfaces[i], &display->lock_surfaces[i + 1],
			        (display->lock_surface_count - i - 1) * sizeof(owl_session_lock_surface *));
			display->lock_surface_count--;
			break;
		}
	}
	free(lock_surface);
}

static void session_lock_surface_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void session_lock_surface_ack_configure(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial
    ) {
	owl_session_lock_surface *lock_surface = wl_resource_get_user_data(resource);
	if (!lock_surface) return;

	if (serial == lock_surface->pending_serial) {
		lock_surface->configured = true;
	}
}

static const struct ext_session_lock_surface_v1_interface session_lock_surface_impl = {
	.destroy = session_lock_surface_destroy,
	.ack_configure = session_lock_surface_ack_configure,
};

static void session_lock_destroy_handler(struct wl_resource *resource) {
	owl_session_lock *lock = wl_resource_get_user_data(resource);
	if (!lock) return;

	owl_display *display = lock->display;

	for (int i = 0; i < display->lock_surface_count; i++) {
		if (display->lock_surfaces[i]->lock == lock) {
			display->lock_surfaces[i]->lock = NULL;
		}
	}

	if (display->session_lock == lock) {
		display->session_lock = NULL;
		display->locked = false;
	}
	free(lock);
}

static void session_lock_destroy(struct wl_client *client, struct wl_resource *resource) {
	owl_session_lock *lock = wl_resource_get_user_data(resource);
	if (lock && lock->locked) {
		wl_resource_post_error(resource, EXT_SESSION_LOCK_V1_ERROR_INVALID_DESTROY,
		                       "cannot destroy lock after locked event");
		return;
	}
	wl_resource_destroy(resource);
}

static void session_lock_get_lock_surface(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource,
        struct wl_resource *output_resource
    ) {
	owl_session_lock *lock = wl_resource_get_user_data(resource);
	if (!lock) return;

	owl_display *display = lock->display;
	owl_surface *surface = owl_surface_from_resource(surface_resource);

	owl_output *output = output_from_wl_output(display, output_resource);

	owl_session_lock_surface *lock_surface = calloc(1, sizeof(owl_session_lock_surface));
	if (!lock_surface) {
		wl_client_post_no_memory(client);
		return;
	}

	lock_surface->display = display;
	lock_surface->lock = lock;
	lock_surface->surface = surface;
	lock_surface->output = output;

	lock_surface->resource = wl_resource_create(client, &ext_session_lock_surface_v1_interface, 1, id);
	if (!lock_surface->resource) {
		free(lock_surface);
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(lock_surface->resource, &session_lock_surface_impl,
	                               lock_surface, session_lock_surface_destroy_handler);

	if (display->lock_surface_count < OWL_MAX_LOCK_SURFACES) {
		display->lock_surfaces[display->lock_surface_count++] = lock_surface;
	}

	owl_seat_set_keyboard_focus(display, surface);

	uint32_t serial = wl_display_next_serial(display->wayland_display);
	lock_surface->pending_serial = serial;
	ext_session_lock_surface_v1_send_configure(lock_surface->resource, serial,
	                                            output ? output->width : 1920,
	                                            output ? output->height : 1080);
}

static void session_lock_unlock_and_destroy(
        struct wl_client *client,
        struct wl_resource *resource
    ) {
	owl_session_lock *lock = wl_resource_get_user_data(resource);
	if (!lock) return;

	if (!lock->locked) {
		wl_resource_post_error(resource, EXT_SESSION_LOCK_V1_ERROR_INVALID_UNLOCK,
		                       "cannot unlock before locked event");
		return;
	}

	owl_display *display = lock->display;
	display->locked = false;
	display->session_lock = NULL;

	wl_resource_destroy(resource);
}

static const struct ext_session_lock_v1_interface session_lock_impl = {
	.destroy = session_lock_destroy,
	.get_lock_surface = session_lock_get_lock_surface,
	.unlock_and_destroy = session_lock_unlock_and_destroy,
};

static void session_lock_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void session_lock_manager_lock(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	if (display->session_lock) {
		struct wl_resource *lock_resource = wl_resource_create(client,
			&ext_session_lock_v1_interface, 1, id);
		if (lock_resource) {
			wl_resource_set_implementation(lock_resource, &session_lock_impl, NULL, NULL);
			ext_session_lock_v1_send_finished(lock_resource);
		}
		return;
	}

	owl_session_lock *lock = calloc(1, sizeof(owl_session_lock));
	if (!lock) {
		wl_client_post_no_memory(client);
		return;
	}

	lock->display = display;

	lock->resource = wl_resource_create(client, &ext_session_lock_v1_interface, 1, id);
	if (!lock->resource) {
		free(lock);
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(lock->resource, &session_lock_impl, lock, session_lock_destroy_handler);

	display->session_lock = lock;
	display->locked = true;
	lock->locked = true;

	ext_session_lock_v1_send_locked(lock->resource);
}

static const struct ext_session_lock_manager_v1_interface session_lock_manager_impl = {
	.destroy = session_lock_manager_destroy,
	.lock = session_lock_manager_lock,
};

static void session_lock_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	struct wl_resource *resource = wl_resource_create(client,
		&ext_session_lock_manager_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}

	wl_resource_set_implementation(resource, &session_lock_manager_impl, display, NULL);
}

void owl_session_lock_init(owl_display *display) {
	display->session_lock_manager_global = wl_global_create(display->wayland_display,
		&ext_session_lock_manager_v1_interface, 1, display, session_lock_manager_bind);

	if (!display->session_lock_manager_global) {
		fprintf(stderr, "owl: failed to create session-lock global\n");
		return;
	}
}

void owl_session_lock_cleanup(owl_display *display) {
	if (display->session_lock_manager_global) {
		wl_global_destroy(display->session_lock_manager_global);
		display->session_lock_manager_global = NULL;
	}
}

bool owl_display_is_locked(owl_display *display) {
	if (!display) return false;
	return display->locked;
}

int owl_get_lock_surface_count(owl_display *display) {
	if (!display) return 0;
	return display->lock_surface_count;
}

owl_surface *owl_get_lock_surface(owl_display *display, int index) {
	if (!display || index < 0 || index >= display->lock_surface_count) return NULL;
	owl_session_lock_surface *ls = display->lock_surfaces[index];
	if (!ls) return NULL;
	return ls->surface;
}

void owl_window_set_block_out_from(owl_window *window, owl_block_out_from mode) {
	if (!window) return;
	window->block_out_from = mode;
}

owl_display *owl_display_create(void) {
	owl_display *display = calloc(1, sizeof(owl_display));
	if (!display) return NULL;

	wl_list_init(&display->windows);
	wl_list_init(&display->popups);

	display->wayland_display = wl_display_create();
	if (!display->wayland_display) {
		free(display);
		return NULL;
	}

	display->socket_name = wl_display_add_socket_auto(display->wayland_display);
	if (!display->socket_name) {
		fprintf(stderr, "owl: failed to add wayland socket\n");
		wl_display_destroy(display->wayland_display);
		free(display);
		return NULL;
	}

	fprintf(stderr, "owl: listening on %s\n", display->socket_name);

	display->event_loop = wl_display_get_event_loop(display->wayland_display);

	signal(SIGPIPE, SIG_IGN);
	display->signal_sources[0] = wl_event_loop_add_signal(display->event_loop, SIGTERM, handle_signal, display);
	display->signal_sources[1] = wl_event_loop_add_signal(display->event_loop, SIGINT, handle_signal, display);

	display->drm_fd = -1;
	display->headless = getenv("OWL_HEADLESS") != NULL;

	if (display->headless) {
		fprintf(stderr, "owl: running headless\n");
	} else {
		if (!owl_session_init(display)) {
			fprintf(stderr, "owl: failed to open seat\n");
			wl_display_destroy(display->wayland_display);
			free(display);
			return NULL;
		}

		display->drm_fd = open_drm_device(display);
		if (display->drm_fd < 0) {
			fprintf(stderr, "owl: failed to open DRM device\n");
			owl_session_cleanup(display);
			wl_display_destroy(display->wayland_display);
			free(display);
			return NULL;
		}

		if (!init_gbm(display)) {
			owl_session_close_device(display, display->drm_fd);
			owl_session_cleanup(display);
			wl_display_destroy(display->wayland_display);
			free(display);
			return NULL;
		}

		if (!init_egl(display)) {
			gbm_device_destroy(display->gbm_device);
			owl_session_close_device(display, display->drm_fd);
			owl_session_cleanup(display);
			wl_display_destroy(display->wayland_display);
			free(display);
			return NULL;
		}
	}

	owl_output_init(display);
	owl_input_init(display);
	owl_seat_init(display);
	owl_surface_init(display);
	owl_xdg_shell_init(display);
	owl_decoration_init(display);
	owl_layer_shell_init(display);
	owl_workspace_init(display);
	owl_screencopy_init(display);
	owl_primary_selection_init(display);
	owl_data_control_init(display);
	owl_render_init(display);
	owl_dmabuf_init(display);
	owl_viewporter_init(display);
	owl_session_lock_init(display);
	owl_idle_init(display);
	owl_activation_init(display);
	owl_foreign_toplevel_init(display);
	owl_cursor_shape_init(display);
	owl_pointer_constraints_init(display);
	owl_scale_init(display);
	owl_xwayland_init(display);

	wl_display_add_client_created_listener(display->wayland_display, &client_created_listener);

	display->running = false;

	return display;
}

void owl_display_destroy(owl_display *display) {
	if (!display) return;

	for (int i = 0; i < 2; i++) {
		if (display->signal_sources[i]) wl_event_source_remove(display->signal_sources[i]);
		display->signal_sources[i] = NULL;
	}

	if (display->wayland_display) wl_display_destroy_clients(display->wayland_display);

	owl_xwayland_cleanup(display);
	owl_pointer_constraints_cleanup(display);
	owl_scale_cleanup(display);
	owl_cursor_shape_cleanup(display);
	owl_foreign_toplevel_cleanup(display);
	owl_activation_cleanup(display);
	owl_idle_cleanup(display);
	owl_session_lock_cleanup(display);
	owl_render_cleanup(display);
	owl_data_control_cleanup(display);
	owl_primary_selection_cleanup(display);
	owl_screencopy_cleanup(display);
	owl_layer_shell_cleanup(display);
	owl_decoration_cleanup(display);
	owl_xdg_shell_cleanup(display);
	owl_surface_cleanup(display);
	owl_workspace_cleanup(display);
	owl_seat_cleanup(display);
	owl_input_cleanup(display);
	owl_output_cleanup(display);

	if (display->headless_frame_timer) wl_event_source_remove(display->headless_frame_timer);
	if (display->egl_context) eglDestroyContext(display->egl_display, display->egl_context);
	if (display->egl_display) eglTerminate(display->egl_display);
	if (display->gbm_device) gbm_device_destroy(display->gbm_device);
	if (display->drm_fd >= 0) {
		owl_session_close_device(display, display->drm_fd);
		display->drm_fd = -1;
	}
	owl_session_cleanup(display);
	if (display->wayland_display) wl_display_destroy(display->wayland_display);

	free(display);
}

static int headless_frame_tick(void *data) {
	owl_display *display = data;

	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	uint32_t time_ms = (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);

	owl_surface_send_frame_done(display, time_ms);
	wl_event_source_timer_update(display->headless_frame_timer, 16);
	return 0;
}

void owl_display_run(owl_display *display) {
	if (!display) return;

	display->running = true;

	for (int i = 0; i < display->output_count; i++) {
		owl_render_frame(display, display->outputs[i]);
	}

	if (display->headless) {
		display->headless_frame_timer = wl_event_loop_add_timer(display->event_loop,
			headless_frame_tick, display);
		wl_event_source_timer_update(display->headless_frame_timer, 16);
	}

	struct pollfd fds[2] = {
		{ .fd = wl_event_loop_get_fd(display->event_loop), .events = POLLIN },
		{ .fd = display->headless ? -1 : display->drm_fd, .events = POLLIN },
	};

	while (display->running) {
		wl_display_flush_clients(display->wayland_display);
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (fds[1].revents & POLLIN) {
			handle_drm_event(display->drm_fd);
		} else if (fds[1].revents) {
			fds[1].fd = -1;
		}
		if (fds[0].revents) {
			wl_event_loop_dispatch(display->event_loop, 0);
			owl_display_request_frame(display);
		}
		if (owl_session_take_needs_redraw(display)) {
			for (int i = 0; i < display->output_count; i++) {
				if (display->outputs[i]) {
					owl_render_frame(display, display->outputs[i]);
				}
			}
		}
	}
}

void owl_display_terminate(owl_display *display) {
	if (!display) return;
	display->running = false;
}

const char *owl_display_get_socket(owl_display *display) {
	return display ? display->socket_name : NULL;
}

void owl_display_get_pointer(owl_display *display, int *x, int *y) {
	if (x) *x = display ? (int)display->pointer_x : 0;
	if (y) *y = display ? (int)display->pointer_y : 0;
}

void owl_set_keyboard_repeat(owl_display *display, int32_t rate, int32_t delay) {
	if (!display) return;
	display->keyboard_repeat_rate = rate;
	display->keyboard_repeat_delay = delay;
}
