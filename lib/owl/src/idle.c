#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "idle-inhibit-unstable-v1-protocol.h"

static bool idle_is_inhibited(owl_display *display) {
	owl_idle_inhibitor *inhibitor;
	wl_list_for_each(inhibitor, &display->idle_inhibitors, link) {
		if (inhibitor->surface && inhibitor->surface->has_content) {
			return true;
		}
	}
	return false;
}

static void inhibitor_destroy_handler(struct wl_resource *resource) {
	owl_idle_inhibitor *inhibitor = wl_resource_get_user_data(resource);
	if (!inhibitor) return;
	wl_list_remove(&inhibitor->link);
	free(inhibitor);
}

static void inhibitor_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwp_idle_inhibitor_v1_interface inhibitor_interface = {
	.destroy = inhibitor_destroy,
};

static void inhibit_manager_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void inhibit_manager_create_inhibitor(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *surface_resource
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_idle_inhibitor *inhibitor = calloc(1, sizeof(owl_idle_inhibitor));
	if (!inhibitor) {
		wl_resource_post_no_memory(resource);
		return;
	}

	uint32_t version = wl_resource_get_version(resource);
	inhibitor->resource = wl_resource_create(client, &zwp_idle_inhibitor_v1_interface, version, id);
	if (!inhibitor->resource) {
		free(inhibitor);
		wl_resource_post_no_memory(resource);
		return;
	}

	inhibitor->display = display;
	inhibitor->surface = owl_surface_from_resource(surface_resource);

	wl_resource_set_implementation(inhibitor->resource, &inhibitor_interface,
	                               inhibitor, inhibitor_destroy_handler);
	wl_list_insert(&display->idle_inhibitors, &inhibitor->link);
}

static const struct zwp_idle_inhibit_manager_v1_interface inhibit_manager_interface = {
	.destroy = inhibit_manager_destroy,
	.create_inhibitor = inhibit_manager_create_inhibitor,
};

static void inhibit_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	struct wl_resource *resource = wl_resource_create(client,
		&zwp_idle_inhibit_manager_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &inhibit_manager_interface, display, NULL);
}

void owl_idle_init(owl_display *display) {
	wl_list_init(&display->idle_notifications);
	wl_list_init(&display->idle_inhibitors);
	if (!display->idle_notifier_global) {
		fprintf(stderr, "owl: failed to create ext_idle_notifier_v1 global\n");
	}

	display->idle_inhibit_manager_global = wl_global_create(display->wayland_display,
		&zwp_idle_inhibit_manager_v1_interface, 1, display, inhibit_manager_bind);
	if (!display->idle_inhibit_manager_global) {
		fprintf(stderr, "owl: failed to create zwp_idle_inhibit_manager_v1 global\n");
	}
}

void owl_idle_cleanup(owl_display *display) {

	if (display->idle_notifier_global) {
		wl_global_destroy(display->idle_notifier_global);
		display->idle_notifier_global = NULL;
	}
	if (display->idle_inhibit_manager_global) {
		wl_global_destroy(display->idle_inhibit_manager_global);
		display->idle_inhibit_manager_global = NULL;
	}
}

void owl_idle_inhibitor_surface_destroyed(owl_display *display, owl_surface *surface) {
	owl_idle_inhibitor *inhibitor;
	wl_list_for_each(inhibitor, &display->idle_inhibitors, link) {
		if (inhibitor->surface == surface) {
			inhibitor->surface = NULL;
		}
	}
}
