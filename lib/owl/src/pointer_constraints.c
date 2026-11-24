#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "relative-pointer-unstable-v1-protocol.h"
#include "pointer-constraints-unstable-v1-protocol.h"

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

static void constraint_activate(owl_pointer_constraint *constraint) {
	if (constraint->active || constraint->spent || !constraint->resource) return;
	constraint->active = true;
	active_constraint = constraint;
	if (constraint->locks) {
		zwp_locked_pointer_v1_send_locked(constraint->resource);
	} else {
		zwp_confined_pointer_v1_send_confined(constraint->resource);
	}
}

static void constraint_deactivate(owl_pointer_constraint *constraint) {
	if (!constraint->active) return;
	constraint->active = false;
	if (active_constraint == constraint) active_constraint = NULL;
	if (!constraint->persistent) constraint->spent = true;
	if (!constraint->resource) return;
	if (constraint->locks) {
		zwp_locked_pointer_v1_send_unlocked(constraint->resource);
	} else {
		zwp_confined_pointer_v1_send_unconfined(constraint->resource);
	}
}

static void constraint_destroy_handler(struct wl_resource *resource) {
	owl_pointer_constraint *constraint = wl_resource_get_user_data(resource);
	if (!constraint) return;
	if (active_constraint == constraint) active_constraint = NULL;
	wl_list_remove(&constraint->link);
	free(constraint);
}

static void constraint_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void constraint_set_region(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *region
    ) {
}

static void locked_pointer_set_cursor_position_hint(
        struct wl_client *client,
        struct wl_resource *resource,
        wl_fixed_t x,
        wl_fixed_t y
    ) {
}

static const struct zwp_locked_pointer_v1_interface locked_pointer_impl = {
	.destroy = constraint_destroy,
	.set_cursor_position_hint = locked_pointer_set_cursor_position_hint,
	.set_region = constraint_set_region,
};

static const struct zwp_confined_pointer_v1_interface confined_pointer_impl = {
	.destroy = constraint_destroy,
	.set_region = constraint_set_region,
};

static void constraint_create(
        struct wl_client *client,
        struct wl_resource *manager,
        uint32_t id,
        struct wl_resource *surface_resource,
        uint32_t lifetime,
        bool locks
    ) {
	owl_display *display = wl_resource_get_user_data(manager);
	owl_surface *surface = owl_surface_from_resource(surface_resource);

	owl_pointer_constraint *other;
	wl_list_for_each(other, &constraints, link) {
		if (other->surface == surface && !other->spent) {
			wl_resource_post_error(manager, ZWP_POINTER_CONSTRAINTS_V1_ERROR_ALREADY_CONSTRAINED,
				"surface already has a pointer constraint");
			return;
		}
	}

	owl_pointer_constraint *constraint = calloc(1, sizeof(owl_pointer_constraint));
	if (!constraint) {
		wl_client_post_no_memory(client);
		return;
	}

	constraint->resource = wl_resource_create(client,
		locks ? &zwp_locked_pointer_v1_interface : &zwp_confined_pointer_v1_interface, 1, id);
	if (!constraint->resource) {
		free(constraint);
		wl_client_post_no_memory(client);
		return;
	}

	constraint->display = display;
	constraint->surface = surface;
	constraint->locks = locks;
	constraint->persistent = lifetime == ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT;
	wl_list_insert(&constraints, &constraint->link);

	if (locks) {
		wl_resource_set_implementation(constraint->resource, &locked_pointer_impl,
			constraint, constraint_destroy_handler);
	} else {
		wl_resource_set_implementation(constraint->resource, &confined_pointer_impl,
			constraint, constraint_destroy_handler);
	}

	if (surface && display->pointer_focus == surface && !active_constraint) {
		constraint_activate(constraint);
	}
}

static void constraints_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void constraints_lock_pointer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface,
        struct wl_resource *pointer,
        struct wl_resource *region,
        uint32_t lifetime
    ) {
	constraint_create(client, resource, id, surface, lifetime, true);
}

static void constraints_confine_pointer(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface,
        struct wl_resource *pointer,
        struct wl_resource *region,
        uint32_t lifetime
    ) {
	constraint_create(client, resource, id, surface, lifetime, false);
}

static const struct zwp_pointer_constraints_v1_interface constraints_impl = {
	.destroy = constraints_destroy,
	.lock_pointer = constraints_lock_pointer,
	.confine_pointer = constraints_confine_pointer,
};

static void constraints_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&zwp_pointer_constraints_v1_interface, 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &constraints_impl, data, NULL);
}

bool owl_pointer_is_locked(owl_display *display) {
	return active_constraint && active_constraint->locks;
}

/**
 * keeps a confined pointer on its surface. tries each axis on its own first so
 * the pointer slides along the edge instead of sticking
 */
void owl_pointer_confine(owl_display *display, double old_x, double old_y) {
	owl_pointer_constraint *constraint = active_constraint;
	if (!constraint || constraint->locks) return;

	double x = display->pointer_x;
	double y = display->pointer_y;
	if (owl_surface_at(display, x, y) == constraint->surface) return;

	if (owl_surface_at(display, x, old_y) == constraint->surface) {
		display->pointer_y = old_y;
	} else if (owl_surface_at(display, old_x, y) == constraint->surface) {
		display->pointer_x = old_x;
	} else {
		display->pointer_x = old_x;
		display->pointer_y = old_y;
	}
}

void owl_pointer_constraints_focus_changed(owl_display *display, owl_surface *surface) {
	if (active_constraint && active_constraint->surface != surface) {
		constraint_deactivate(active_constraint);
	}
	if (!surface || active_constraint) return;

	owl_pointer_constraint *constraint;
	wl_list_for_each(constraint, &constraints, link) {
		if (constraint->surface == surface && !constraint->spent) {
			constraint_activate(constraint);
			return;
		}
	}
}

void owl_pointer_constraints_surface_destroyed(owl_display *display, owl_surface *surface) {
	owl_pointer_constraint *constraint;
	wl_list_for_each(constraint, &constraints, link) {
		if (constraint->surface != surface) continue;
		constraint_deactivate(constraint);
		constraint->surface = NULL;
		constraint->spent = true;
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

	constraints_global = wl_global_create(display->wayland_display,
		&zwp_pointer_constraints_v1_interface, 1, display, constraints_bind);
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
