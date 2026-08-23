#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "wlr-foreign-toplevel-management-unstable-v1-protocol.h"

static void handle_send_state(owl_foreign_handle *handle) {
	if (!handle->window) return;

	struct wl_array states;
	wl_array_init(&states);

	if (handle->window->focused) {
		uint32_t *state = wl_array_add(&states, sizeof(uint32_t));
		*state = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED;
	}
	if (handle->window->fullscreen) {
		uint32_t *state = wl_array_add(&states, sizeof(uint32_t));
		*state = ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN;
	}

	zwlr_foreign_toplevel_handle_v1_send_state(handle->resource, &states);
	wl_array_release(&states);
}

static void handle_send_full(owl_foreign_handle *handle) {
	if (!handle->window) return;

	zwlr_foreign_toplevel_handle_v1_send_title(handle->resource,
		handle->window->title ? handle->window->title : "");
	zwlr_foreign_toplevel_handle_v1_send_app_id(handle->resource,
		handle->window->app_id ? handle->window->app_id : "");
	handle_send_state(handle);
	zwlr_foreign_toplevel_handle_v1_send_done(handle->resource);
}

static void handle_destroy_handler(struct wl_resource *resource) {
	owl_foreign_handle *handle = wl_resource_get_user_data(resource);
	if (!handle) return;
	wl_list_remove(&handle->link);
	free(handle);
}

static void handle_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct zwlr_foreign_toplevel_handle_v1_interface handle_interface = {
	.destroy = handle_destroy,
};

static void create_handle(owl_display *display, owl_foreign_manager *manager, owl_window *window) {
	owl_foreign_handle *handle = calloc(1, sizeof(owl_foreign_handle));
	if (!handle) return;

	struct wl_client *client = wl_resource_get_client(manager->resource);
	uint32_t version = wl_resource_get_version(manager->resource);

	handle->resource = wl_resource_create(client,
		&zwlr_foreign_toplevel_handle_v1_interface, version, 0);
	if (!handle->resource) {
		free(handle);
		return;
	}

	handle->display = display;
	handle->window = window;
	wl_resource_set_implementation(handle->resource, &handle_interface,
	                               handle, handle_destroy_handler);
	wl_list_insert(&display->foreign_handles, &handle->link);

	zwlr_foreign_toplevel_manager_v1_send_toplevel(manager->resource, handle->resource);
	handle_send_full(handle);
}

static void manager_destroy_handler(struct wl_resource *resource) {
	owl_foreign_manager *manager = wl_resource_get_user_data(resource);
	if (!manager) return;
	wl_list_remove(&manager->link);
	free(manager);
}

static void manager_stop(struct wl_client *client, struct wl_resource *resource) {
	zwlr_foreign_toplevel_manager_v1_send_finished(resource);
	wl_resource_destroy(resource);
}

static const struct zwlr_foreign_toplevel_manager_v1_interface manager_interface = {
	.stop = manager_stop,
};

static void manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	owl_foreign_manager *manager = calloc(1, sizeof(owl_foreign_manager));
	if (!manager) {
		wl_client_post_no_memory(client);
		return;
	}

	uint32_t bound_version = version < 3 ? version : 3;
	manager->resource = wl_resource_create(client,
		&zwlr_foreign_toplevel_manager_v1_interface, bound_version, id);
	if (!manager->resource) {
		free(manager);
		wl_client_post_no_memory(client);
		return;
	}

	manager->display = display;
	wl_resource_set_implementation(manager->resource, &manager_interface,
	                               manager, manager_destroy_handler);
	wl_list_insert(&display->foreign_managers, &manager->link);

	owl_window *window;
	wl_list_for_each(window, &display->windows, link) {
		if (window->mapped && !window->override_redirect) {
			create_handle(display, manager, window);
		}
	}
}

void owl_foreign_toplevel_map(owl_display *display, owl_window *window) {
	if (window->override_redirect) return;

	owl_foreign_manager *manager;
	wl_list_for_each(manager, &display->foreign_managers, link) {
		create_handle(display, manager, window);
	}
}

void owl_foreign_toplevel_update_title(owl_display *display, owl_window *window) {
	owl_foreign_handle *handle;
	wl_list_for_each(handle, &display->foreign_handles, link) {
		if (handle->window == window) {
			zwlr_foreign_toplevel_handle_v1_send_title(handle->resource,
				window->title ? window->title : "");
			zwlr_foreign_toplevel_handle_v1_send_done(handle->resource);
		}
	}
}

void owl_foreign_toplevel_update_app_id(owl_display *display, owl_window *window) {
	owl_foreign_handle *handle;
	wl_list_for_each(handle, &display->foreign_handles, link) {
		if (handle->window == window) {
			zwlr_foreign_toplevel_handle_v1_send_app_id(handle->resource,
				window->app_id ? window->app_id : "");
			zwlr_foreign_toplevel_handle_v1_send_done(handle->resource);
		}
	}
}

void owl_foreign_toplevel_update_state(owl_display *display, owl_window *window) {
	owl_foreign_handle *handle;
	wl_list_for_each(handle, &display->foreign_handles, link) {
		if (handle->window == window) {
			handle_send_state(handle);
			zwlr_foreign_toplevel_handle_v1_send_done(handle->resource);
		}
	}
}

void owl_foreign_toplevel_closed(owl_display *display, owl_window *window) {
	owl_foreign_handle *handle;
	wl_list_for_each(handle, &display->foreign_handles, link) {
		if (handle->window == window) {
			zwlr_foreign_toplevel_handle_v1_send_closed(handle->resource);
			handle->window = NULL;
		}
	}
}

void owl_foreign_toplevel_init(owl_display *display) {
	wl_list_init(&display->foreign_managers);
	wl_list_init(&display->foreign_handles);

	display->foreign_manager_global = wl_global_create(display->wayland_display,
		&zwlr_foreign_toplevel_manager_v1_interface, 3, display, manager_bind);
	if (!display->foreign_manager_global) {
		fprintf(stderr, "owl: failed to create zwlr_foreign_toplevel_manager_v1 global\n");
		return;
	}
}

void owl_foreign_toplevel_cleanup(owl_display *display) {
	if (display->foreign_manager_global) {
		wl_global_destroy(display->foreign_manager_global);
		display->foreign_manager_global = NULL;
	}
}
