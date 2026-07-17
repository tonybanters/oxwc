#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <wayland-server-protocol.h>
#include "ext-idle-notify-v1-protocol.h"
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

static int notification_timer_fire(void *data) {
	owl_idle_notification *notification = data;

	if (idle_is_inhibited(notification->display)) {
		wl_event_source_timer_update(notification->timer, notification->timeout_ms);
		return 0;
	}

	if (!notification->idled) {
		notification->idled = true;
		ext_idle_notification_v1_send_idled(notification->resource);
	}
	return 0;
}

void owl_idle_notify_activity(owl_display *display) {
	owl_idle_notification *notification;
	wl_list_for_each(notification, &display->idle_notifications, link) {
		if (notification->idled) {
			notification->idled = false;
			ext_idle_notification_v1_send_resumed(notification->resource);
		}
		wl_event_source_timer_update(notification->timer, notification->timeout_ms);
	}
}

static void notification_destroy_handler(struct wl_resource *resource) {
	owl_idle_notification *notification = wl_resource_get_user_data(resource);
	if (!notification) return;
	if (notification->timer) wl_event_source_remove(notification->timer);
	wl_list_remove(&notification->link);
	free(notification);
}

static void notification_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct ext_idle_notification_v1_interface notification_interface = {
	.destroy = notification_destroy,
};

static void notifier_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void notifier_get_idle_notification(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        uint32_t timeout,
        struct wl_resource *seat
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_idle_notification *notification = calloc(1, sizeof(owl_idle_notification));
	if (!notification) {
		wl_resource_post_no_memory(resource);
		return;
	}

	uint32_t version = wl_resource_get_version(resource);
	notification->resource = wl_resource_create(client, &ext_idle_notification_v1_interface, version, id);
	if (!notification->resource) {
		free(notification);
		wl_resource_post_no_memory(resource);
		return;
	}

	notification->display = display;
	notification->timeout_ms = timeout > 0 ? timeout : 1;
	notification->idled = false;
	notification->timer = wl_event_loop_add_timer(display->event_loop,
		notification_timer_fire, notification);

	wl_resource_set_implementation(notification->resource, &notification_interface,
	                               notification, notification_destroy_handler);
	wl_list_insert(&display->idle_notifications, &notification->link);

	wl_event_source_timer_update(notification->timer, notification->timeout_ms);
}

static const struct ext_idle_notifier_v1_interface notifier_interface = {
	.destroy = notifier_destroy,
	.get_idle_notification = notifier_get_idle_notification,
};

static void notifier_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;
	uint32_t bound_version = version < 1 ? version : 1;

	struct wl_resource *resource = wl_resource_create(client,
		&ext_idle_notifier_v1_interface, bound_version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &notifier_interface, display, NULL);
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

	display->idle_notifier_global = wl_global_create(display->wayland_display,
		&ext_idle_notifier_v1_interface, 1, display, notifier_bind);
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
	owl_idle_notification *notification, *notification_tmp;
	wl_list_for_each_safe(notification, notification_tmp, &display->idle_notifications, link) {
		if (notification->timer) {
			wl_event_source_remove(notification->timer);
			notification->timer = NULL;
		}
	}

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
