#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <wayland-server-protocol.h>
#include "xdg-activation-v1-protocol.h"

#define OWL_MAX_ACTIVATION_TOKENS 32

static void token_destroy_handler(struct wl_resource *resource) {
	owl_activation_token *token = wl_resource_get_user_data(resource);
	if (!token) return;
	token->resource = NULL;
	if (!token->committed) {
		wl_list_remove(&token->link);
		free(token->token);
		free(token);
	}
}

static void token_set_serial(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t serial,
        struct wl_resource *seat
    ) {
}

static void token_set_app_id(
        struct wl_client *client,
        struct wl_resource *resource,
        const char *app_id
    ) {
}

static void token_set_surface(
        struct wl_client *client,
        struct wl_resource *resource,
        struct wl_resource *surface
    ) {
}

static void token_commit(struct wl_client *client, struct wl_resource *resource) {
	owl_activation_token *token = wl_resource_get_user_data(resource);
	if (!token || token->committed) return;

	owl_display *display = token->display;

	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);

	char buffer[64];
	snprintf(buffer, sizeof(buffer), "owl-%u-%lx",
	         ++display->activation_token_serial, (unsigned long)ts.tv_nsec);
	token->token = strdup(buffer);
	token->committed = true;

	xdg_activation_token_v1_send_done(resource, token->token);
}

static void token_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static const struct xdg_activation_token_v1_interface token_interface = {
	.set_serial = token_set_serial,
	.set_app_id = token_set_app_id,
	.set_surface = token_set_surface,
	.commit = token_commit,
	.destroy = token_destroy,
};

static void activation_destroy(struct wl_client *client, struct wl_resource *resource) {
	wl_resource_destroy(resource);
}

static void activation_get_activation_token(
        struct wl_client *client,
        struct wl_resource *resource,
        uint32_t id
    ) {
	owl_display *display = wl_resource_get_user_data(resource);

	owl_activation_token *token = calloc(1, sizeof(owl_activation_token));
	if (!token) {
		wl_resource_post_no_memory(resource);
		return;
	}

	uint32_t version = wl_resource_get_version(resource);
	token->resource = wl_resource_create(client, &xdg_activation_token_v1_interface, version, id);
	if (!token->resource) {
		free(token);
		wl_resource_post_no_memory(resource);
		return;
	}

	token->display = display;
	wl_list_insert(&display->activation_tokens, &token->link);

	wl_resource_set_implementation(token->resource, &token_interface,
	                               token, token_destroy_handler);
}

static const struct xdg_activation_v1_interface activation_interface = {
	.destroy = activation_destroy,
	.get_activation_token = activation_get_activation_token,
};

static void activation_bind(
        struct wl_client *client,
        void *data,
        uint32_t version,
        uint32_t id
    ) {
	owl_display *display = data;

	struct wl_resource *resource = wl_resource_create(client,
		&xdg_activation_v1_interface, version, id);
	if (!resource) {
		wl_client_post_no_memory(client);
		return;
	}
	wl_resource_set_implementation(resource, &activation_interface, display, NULL);
}

void owl_activation_init(owl_display *display) {
	wl_list_init(&display->activation_tokens);

	display->activation_global = wl_global_create(display->wayland_display,
		&xdg_activation_v1_interface, 1, display, activation_bind);
	if (!display->activation_global) {
		fprintf(stderr, "owl: failed to create xdg_activation_v1 global\n");
		return;
	}
}

void owl_activation_cleanup(owl_display *display) {
	owl_activation_token *token, *tmp;
	wl_list_for_each_safe(token, tmp, &display->activation_tokens, link) {
		if (token->resource) {
			wl_resource_set_user_data(token->resource, NULL);
		}
		wl_list_remove(&token->link);
		free(token->token);
		free(token);
	}

	if (display->activation_global) {
		wl_global_destroy(display->activation_global);
		display->activation_global = NULL;
	}
}
