#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "relative-pointer-unstable-v1-protocol.h"

typedef struct owl_pointer_constraint {
	struct wl_resource *resource;
	owl_display *display;
	owl_surface *surface;
	bool locks;
	bool persistent;
	bool active;
	bool spent;
	struct wl_list link;
} owl_pointer_constraint;

static struct wl_global *relative_pointer_global = NULL;
static struct wl_global *constraints_global = NULL;
static struct wl_list relative_pointers;
static struct wl_list constraints;
static owl_pointer_constraint *active_constraint = NULL;

static void relative_pointer_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwp_relative_pointer_v1_interface relative_pointer_impl = {
	.destroy = relative_pointer_destroy,
};

static void relative_pointer_destroy_handler(struct wl_resource *resource) {
	wl_list_remove(wl_resource_get_link(resource));
}

static void relative_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void relative_manager_get_relative_pointer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *pointer
    ) {
	struct wl_resource *relative = wl_resource_create(client,
		&zwp_relative_pointer_v1_interface, 1, id);
	if (!relative) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(relative, &relative_pointer_impl, NULL,
		relative_pointer_destroy_handler);
	wl_list_insert(&relative_pointers, wl_resource_get_link(relative));
}

static const struct zwp_relative_pointer_manager_v1_interface relative_manager_impl = {
	.destroy = relative_manager_destroy,
	.get_relative_pointer = relative_manager_get_relative_pointer,
};

static void relative_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&zwp_relative_pointer_manager_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &relative_manager_impl, data, NULL);
}

/**
 * raw mouse deltas for whoever has pointer focus. sent on every motion, also
 * while the pointer is locked and wl_pointer.motion is not
 */
void owl_relative_pointer_send(
        owl_display *display,
        uint64_t time_usec,
        double dx,
        double dy,
        double dx_unaccel,
        double dy_unaccel
    ) {
	owl_surface *focus = display->pointer_focus;
	if (!focus || !focus->resource) return;
	struct wl_client *client = wl_resource_get_client(focus->resource);

	struct wl_resource *resource;
	wl_resource_for_each(resource, &relative_pointers) {
		if (wl_resource_get_client(resource) != client) continue;
		zwp_relative_pointer_v1_send_relative_motion(resource,
			(uint32_t)(time_usec >> 32), (uint32_t)time_usec,
			wl_fixed_from_double(dx), wl_fixed_from_double(dy),
			wl_fixed_from_double(dx_unaccel), wl_fixed_from_double(dy_unaccel));
	}
}

void owl_pointer_constraints_init(owl_display *display) {
	wl_list_init(&relative_pointers);
	wl_list_init(&constraints);
	active_constraint = NULL;

	relative_pointer_global = wl_global_create(display->wayland_display,
		&zwp_relative_pointer_manager_v1_interface, 1, display, relative_manager_bind);
	if (!relative_pointer_global) {
		fprintf(stderr, "owl: failed to create relative pointer global\n");
	}
	if (!constraints_global) {
		fprintf(stderr, "owl: failed to create pointer constraints global\n");
	}
}

void owl_pointer_constraints_cleanup(owl_display *display) {
	if (relative_pointer_global) {
		wl_global_destroy(relative_pointer_global);
		relative_pointer_global = NULL;
	}
	if (constraints_global) {
		wl_global_destroy(constraints_global);
		constraints_global = NULL;
	}
}
