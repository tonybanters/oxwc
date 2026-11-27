#define _GNU_SOURCE
#include "internal.h"
#include <math.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "fractional-scale-v1-protocol.h"

static struct wl_global *fractional_scale_global = NULL;

static owl_output *fallback_output(owl_display *display) {
	if (display->pointer_output) return display->pointer_output;
	return display->output_count > 0 ? display->outputs[0] : NULL;
}

/**
 * how many times bigger an unscaled x11 surface is than its spot in the layout.
 * 1 for everything else, x11 cursors included
 */
float owl_surface_unscaled_factor(owl_surface *surface) {
	owl_display *display = surface->display;
	if (!display->xwayland_unscaled || !surface->resource) return 1.0f;
	if (surface == display->cursor_surface) return 1.0f;
	if (!owl_xwayland_client_unscaled(display, wl_resource_get_client(surface->resource))) {
		return 1.0f;
	}

	owl_output *output = surface->output ? surface->output : fallback_output(display);
	return output && output->scale > 0.0f ? output->scale : 1.0f;
}

/**
 * size in layout units. a viewport wins, otherwise the buffer divided by its scale
 */
void owl_surface_get_size(owl_surface *surface, int *width, int *height) {
	owl_viewport_state *viewport = &surface->current.viewport;
	int scale = surface->current.buffer_scale > 0 ? surface->current.buffer_scale : 1;

	if (viewport->has_dst) {
		*width = viewport->dst_width;
		*height = viewport->dst_height;
	} else if (viewport->has_src) {
		*width = (int)viewport->src_width;
		*height = (int)viewport->src_height;
	} else {
		*width = surface->texture_width / scale;
		*height = surface->texture_height / scale;
	}

	float unscaled = owl_surface_unscaled_factor(surface);
	if (unscaled != 1.0f) {
		*width = (int)lroundf(*width / unscaled);
		*height = (int)lroundf(*height / unscaled);
	}
}

static void surface_send_scale(owl_surface *surface, float scale) {
	if (surface->fractional_scale_resource) {
		wp_fractional_scale_v1_send_preferred_scale(surface->fractional_scale_resource,
			(uint32_t)lroundf(scale * 120.0f));
	}
	if (wl_resource_get_version(surface->resource) >= WL_SURFACE_PREFERRED_BUFFER_SCALE_SINCE_VERSION) {
		wl_surface_send_preferred_buffer_scale(surface->resource, (int32_t)ceilf(scale));
	}
}

static void surface_send_enter(owl_surface *surface, owl_output *output, bool enter) {
	struct wl_client *client = wl_resource_get_client(surface->resource);
	struct wl_resource *resource;
	wl_resource_for_each(resource, &surface->display->output_resources) {
		if (wl_resource_get_client(resource) != client) continue;
		if (wl_resource_get_user_data(resource) != output) continue;
		if (enter) {
			wl_surface_send_enter(surface->resource, resource);
		} else {
			wl_surface_send_leave(surface->resource, resource);
		}
	}
}

/**
 * sends enter/leave and the preferred scale, subsurfaces too
 */
void owl_surface_set_output(owl_surface *surface, owl_output *output) {
	if (!surface || !surface->resource || !output) return;

	if (surface->output != output) {
		if (surface->output) surface_send_enter(surface, surface->output, false);
		surface_send_enter(surface, output, true);
		surface->output = output;
		surface->sent_scale = 0.0f;
	}
	struct wl_client *client = wl_resource_get_client(surface->resource);
	float scale = owl_xwayland_client_unscaled(surface->display, client) ? 1.0f : output->scale;
	if (surface->sent_scale != scale) {
		surface->sent_scale = scale;
		surface_send_scale(surface, scale);
	}

	owl_surface *child;
	wl_list_for_each(child, &surface->children, child_link) {
		owl_surface_set_output(child, output);
	}
}

static owl_output *window_output(owl_display *display, owl_window *window) {
	if (window->popup) {
		if (window->popup->parent_layer && window->popup->parent_layer->output) {
			return window->popup->parent_layer->output;
		}
		owl_window *root = owl_popup_root_window(window->popup);
		if (root && root != window) return window_output(display, root);
		return fallback_output(display);
	}
	if (window->output) return window->output;
	if (!window->mapped) return fallback_output(display);

	owl_output *output = owl_output_at(display,
		window->x + window->width / 2, window->y + window->height / 2);
	return output ? output : fallback_output(display);
}

void owl_update_surface_outputs(owl_display *display) {
	owl_window *window;
	wl_list_for_each(window, &display->windows, link) {
		owl_surface_set_output(window->surface, window_output(display, window));
	}
	for (int i = 0; i < display->layer_surface_count; i++) {
		owl_layer_surface *ls = display->layer_surfaces[i];
		if (ls) owl_surface_set_output(ls->surface, ls->output);
	}
	for (int i = 0; i < display->lock_surface_count; i++) {
		owl_session_lock_surface *lock = display->lock_surfaces[i];
		if (lock) owl_surface_set_output(lock->surface, lock->output);
	}
	owl_surface_set_output(display->cursor_surface, fallback_output(display));
}

void owl_scale_output_removed(owl_display *display, owl_output *output) {
	owl_surface *surface;
	wl_list_for_each(surface, &display->surfaces, link) {
		if (surface->output == output) surface->output = NULL;
	}
}

static void fractional_scale_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct wp_fractional_scale_v1_interface fractional_scale_impl = {
	.destroy = fractional_scale_destroy,
};

static void fractional_scale_destroy_handler(struct wl_resource *resource) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_surface *surface;
	wl_list_for_each(surface, &display->surfaces, link) {
		if (surface->fractional_scale_resource == resource) {
			surface->fractional_scale_resource = NULL;
		}
	}
}

static void manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void manager_get_fractional_scale(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource
    ) {
	owl_display *display = wl_resource_get_user_data(resource);
	owl_surface *surface = owl_surface_from_resource(surface_resource);
	if (!surface) return;

	if (surface->fractional_scale_resource) {
		wl_resource_post_error(resource,
			WP_FRACTIONAL_SCALE_MANAGER_V1_ERROR_FRACTIONAL_SCALE_EXISTS,
			"surface already has a fractional scale object");
		return;
	}

	struct wl_resource *fractional = wl_resource_create(client,
		&wp_fractional_scale_v1_interface, 1, id);
	if (!fractional) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(fractional, &fractional_scale_impl, display,
		fractional_scale_destroy_handler);
	surface->fractional_scale_resource = fractional;

	owl_output *output = surface->output ? surface->output : fallback_output(display);
	if (output) {
		wp_fractional_scale_v1_send_preferred_scale(fractional,
			(uint32_t)lroundf(output->scale * 120.0f));
	}
}

static const struct wp_fractional_scale_manager_v1_interface manager_impl = {
	.destroy = manager_destroy,
	.get_fractional_scale = manager_get_fractional_scale,
};

static void manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&wp_fractional_scale_manager_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, data, NULL);
}

void owl_scale_init(owl_display *display) {
	fractional_scale_global = wl_global_create(display->wayland_display,
		&wp_fractional_scale_manager_v1_interface, 1, display, manager_bind);
	if (!fractional_scale_global) {
		fprintf(stderr, "owl: failed to create fractional scale global\n");
	}
}

void owl_scale_cleanup(owl_display *display) {
	if (fractional_scale_global) {
		wl_global_destroy(fractional_scale_global);
		fractional_scale_global = NULL;
	}
}
