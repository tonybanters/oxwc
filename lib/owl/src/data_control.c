#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wayland-server-protocol.h>
#include "ext-data-control-v1-protocol.h"
#include "wlr-data-control-unstable-v1-protocol.h"

typedef struct owl_control_device {
	owl_display *display;
	struct wl_resource *resource;
	bool wlr;
	struct wl_list link;
} owl_control_device;

static struct wl_global *wlr_manager_global = NULL;

/**
 * ext-data-control is wlr-data-control renamed, same opcodes, so one
 * implementation does both. wl-clipboard 2.2 only knows the wlr one
 */
static bool is_wlr(struct wl_resource *resource) {
	return strncmp(wl_resource_get_class(resource), "zwlr_", 5) == 0;
}

typedef struct owl_control_source {
	owl_display *display;
	struct wl_resource *resource;
	char *mime_types[OWL_MAX_MIME_TYPES];
	int mime_type_count;
	owl_data_source *data;
	owl_primary_source *primary;
} owl_control_source;

static void resource_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void offer_destroy_handler(struct wl_resource *resource) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (!offer) return;
	if (offer->source) wl_list_remove(&offer->link);
	free(offer);
}

static void offer_receive(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type,
        int32_t fd
    ) {
	owl_data_offer *offer = wl_resource_get_user_data(resource);
	if (offer && offer->source) owl_data_source_send(offer->source, mime_type, fd);
	close(fd);
}

static const struct ext_data_control_offer_v1_interface offer_impl = {
	.receive = offer_receive,
	.destroy = resource_destroy,
};

static void primary_offer_destroy_handler(struct wl_resource *resource) {
	owl_primary_offer *offer = wl_resource_get_user_data(resource);
	if (!offer) return;
	if (offer->source) wl_list_remove(&offer->link);
	free(offer);
}

static void primary_offer_receive(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type,
        int32_t fd
    ) {
	owl_primary_offer *offer = wl_resource_get_user_data(resource);
	if (offer && offer->source) owl_primary_source_send(offer->source, mime_type, fd);
	close(fd);
}

static const struct ext_data_control_offer_v1_interface primary_offer_impl = {
	.receive = primary_offer_receive,
	.destroy = resource_destroy,
};

static struct wl_resource *create_offer_resource(owl_control_device *device) {
	return wl_resource_create(wl_resource_get_client(device->resource),
		device->wlr ? &zwlr_data_control_offer_v1_interface : &ext_data_control_offer_v1_interface,
		1, 0);
}

static void device_send_selection(owl_control_device *device) {
	owl_data_source *source = device->display->clipboard_source;
	if (!source) {
		ext_data_control_device_v1_send_selection(device->resource, NULL);
		return;
	}

	owl_data_offer *offer = calloc(1, sizeof(*offer));
	if (!offer) return;
	offer->resource = create_offer_resource(device);
	if (!offer->resource) {
		free(offer);
		return;
	}
	offer->display = device->display;
	offer->source = source;
	wl_list_insert(&source->offers, &offer->link);
	wl_resource_set_implementation(offer->resource, &offer_impl, offer, offer_destroy_handler);

	ext_data_control_device_v1_send_data_offer(device->resource, offer->resource);
	for (int i = 0; i < source->mime_type_count; i++) {
		ext_data_control_offer_v1_send_offer(offer->resource, source->mime_types[i]);
	}
	ext_data_control_device_v1_send_selection(device->resource, offer->resource);
}

static void device_send_primary(owl_control_device *device) {
	if (device->wlr && wl_resource_get_version(device->resource) < 2) return;

	owl_primary_source *source = device->display->primary_source;
	if (!source) {
		ext_data_control_device_v1_send_primary_selection(device->resource, NULL);
		return;
	}

	owl_primary_offer *offer = calloc(1, sizeof(*offer));
	if (!offer) return;
	offer->resource = create_offer_resource(device);
	if (!offer->resource) {
		free(offer);
		return;
	}
	offer->display = device->display;
	offer->source = source;
	wl_list_insert(&source->offers, &offer->link);
	wl_resource_set_implementation(offer->resource, &primary_offer_impl, offer,
		primary_offer_destroy_handler);

	ext_data_control_device_v1_send_data_offer(device->resource, offer->resource);
	for (int i = 0; i < source->mime_type_count; i++) {
		ext_data_control_offer_v1_send_offer(offer->resource, source->mime_types[i]);
	}
	ext_data_control_device_v1_send_primary_selection(device->resource, offer->resource);
}

/**
 * every data-control device gets a fresh offer, or NULL if there is no selection
 */
void owl_data_control_send_selection(owl_display *display) {
	owl_control_device *device;
	wl_list_for_each(device, &display->data_control_devices, link) {
		device_send_selection(device);
	}
}

void owl_data_control_send_primary(owl_display *display) {
	owl_control_device *device;
	wl_list_for_each(device, &display->data_control_devices, link) {
		device_send_primary(device);
	}
}

static void source_destroy_handler(struct wl_resource *resource) {
	owl_control_source *source = wl_resource_get_user_data(resource);
	if (!source) return;

	if (source->data) {
		source->data->resource = NULL;
		owl_data_source_release(source->data);
	}
	if (source->primary) {
		source->primary->resource = NULL;
		owl_primary_source_release(source->primary);
	}
	for (int i = 0; i < source->mime_type_count; i++) {
		free(source->mime_types[i]);
	}
	free(source);
}

static void source_offer(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *mime_type
    ) {
	owl_control_source *source = wl_resource_get_user_data(resource);
	if (!source) return;
	if (source->data || source->primary) {
		wl_resource_post_error(resource, EXT_DATA_CONTROL_SOURCE_V1_ERROR_INVALID_OFFER,
			"offer sent after the source was set as a selection");
		return;
	}
	if (source->mime_type_count >= OWL_MAX_MIME_TYPES) return;

	char *copy = strdup(mime_type);
	if (copy) source->mime_types[source->mime_type_count++] = copy;
}

static const struct ext_data_control_source_v1_interface source_impl = {
	.offer = source_offer,
	.destroy = resource_destroy,
};

/**
 * posts used_source and returns NULL if the source was already set
 */
static owl_control_source *claim_source(
        struct wl_resource *device_resource,
        struct wl_resource *source_resource
    ) {
	owl_control_source *source = wl_resource_get_user_data(source_resource);
	if (!source || source->data || source->primary) {
		wl_resource_post_error(device_resource, EXT_DATA_CONTROL_DEVICE_V1_ERROR_USED_SOURCE,
			"source was already used");
		return NULL;
	}
	return source;
}

static void device_set_selection(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *source_resource
    ) {
	owl_control_device *device = wl_resource_get_user_data(resource);
	if (!device) return;

	owl_data_source *data = NULL;
	if (source_resource) {
		owl_control_source *source = claim_source(resource, source_resource);
		if (!source) return;

		data = calloc(1, sizeof(*data));
		if (!data) {
			wl_resource_post_no_memory(resource);
			return;
		}
		data->display = device->display;
		data->resource = source->resource;
		data->control = true;
		wl_list_init(&data->offers);
		memcpy(data->mime_types, source->mime_types, sizeof(source->mime_types));
		data->mime_type_count = source->mime_type_count;
		source->mime_type_count = 0;
		source->data = data;
	}
	owl_selection_set(device->display, data);
}

static void device_set_primary_selection(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *source_resource
    ) {
	owl_control_device *device = wl_resource_get_user_data(resource);
	if (!device) return;

	owl_primary_source *primary = NULL;
	if (source_resource) {
		owl_control_source *source = claim_source(resource, source_resource);
		if (!source) return;

		primary = calloc(1, sizeof(*primary));
		if (!primary) {
			wl_resource_post_no_memory(resource);
			return;
		}
		primary->display = device->display;
		primary->resource = source->resource;
		primary->control = true;
		wl_list_init(&primary->offers);
		memcpy(primary->mime_types, source->mime_types, sizeof(source->mime_types));
		primary->mime_type_count = source->mime_type_count;
		source->mime_type_count = 0;
		source->primary = primary;
	}
	owl_primary_set(device->display, primary);
}

static const struct ext_data_control_device_v1_interface device_impl = {
	.set_selection = device_set_selection,
	.destroy = resource_destroy,
	.set_primary_selection = device_set_primary_selection,
};

static void device_destroy_handler(struct wl_resource *resource) {
	owl_control_device *device = wl_resource_get_user_data(resource);
	if (!device) return;
	wl_list_remove(&device->link);
	free(device);
}

static void manager_create_data_source(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_control_source *source = calloc(1, sizeof(*source));
	if (!source) {
		wl_resource_post_no_memory(resource);
		return;
	}
	source->display = wl_resource_get_user_data(resource);
	source->resource = wl_resource_create(client,
		is_wlr(resource) ? &zwlr_data_control_source_v1_interface : &ext_data_control_source_v1_interface,
		1, id);
	if (!source->resource) {
		free(source);
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(source->resource, &source_impl, source, source_destroy_handler);
}

static void manager_get_data_device(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id,
        struct wl_resource *seat
    ) {
	owl_control_device *device = calloc(1, sizeof(*device));
	if (!device) {
		wl_resource_post_no_memory(resource);
		return;
	}
	device->display = wl_resource_get_user_data(resource);
	device->wlr = is_wlr(resource);
	device->resource = wl_resource_create(client,
		device->wlr ? &zwlr_data_control_device_v1_interface : &ext_data_control_device_v1_interface,
		wl_resource_get_version(resource), id);
	if (!device->resource) {
		free(device);
		wl_resource_post_no_memory(resource);
		return;
	}
	wl_resource_set_implementation(device->resource, &device_impl, device, device_destroy_handler);
	wl_list_insert(&device->display->data_control_devices, &device->link);

	device_send_selection(device);
	device_send_primary(device);
}

static const struct ext_data_control_manager_v1_interface manager_impl = {
	.create_data_source = manager_create_data_source,
	.get_data_device = manager_get_data_device,
	.destroy = resource_destroy,
};

static void manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&ext_data_control_manager_v1_interface, version < 1 ? version : 1, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, data, NULL);
}

static void wlr_manager_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	struct wl_resource *resource = wl_resource_create(client,
		&zwlr_data_control_manager_v1_interface, version < 2 ? version : 2, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &manager_impl, data, NULL);
}

void owl_data_control_init(owl_display *display) {
	wl_list_init(&display->data_control_devices);
	display->data_control_manager_global = wl_global_create(display->wayland_display,
		&ext_data_control_manager_v1_interface, 1, display, manager_bind);
	if (!display->data_control_manager_global) {
		fprintf(stderr, "owl: failed to create data control global\n");
	}
	wlr_manager_global = wl_global_create(display->wayland_display,
		&zwlr_data_control_manager_v1_interface, 2, display, wlr_manager_bind);
}

void owl_data_control_cleanup(owl_display *display) {
	if (display->data_control_manager_global) {
		wl_global_destroy(display->data_control_manager_global);
		display->data_control_manager_global = NULL;
	}
	if (wlr_manager_global) {
		wl_global_destroy(wlr_manager_global);
		wlr_manager_global = NULL;
	}
}
