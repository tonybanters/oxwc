#define _GNU_SOURCE
#include "internal.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <math.h>
#include <xcb/xcb.h>
#include <xcb/composite.h>
#include <xcb/render.h>
#include <wayland-server-core.h>

#define XWAYLAND_MAX_DISPLAY 32

enum atom_index {
	ATOM_WL_SURFACE_ID,
	ATOM_WM_PROTOCOLS,
	ATOM_WM_DELETE_WINDOW,
	ATOM_WM_TAKE_FOCUS,
	ATOM_WM_STATE,
	ATOM_WM_S0,
	ATOM_NET_SUPPORTED,
	ATOM_NET_SUPPORTING_WM_CHECK,
	ATOM_NET_WM_NAME,
	ATOM_NET_ACTIVE_WINDOW,
	ATOM_NET_WM_STATE,
	ATOM_NET_WM_STATE_FULLSCREEN,
	ATOM_UTF8_STRING,
	ATOM_COUNT,
};

static const char *atom_names[ATOM_COUNT] = {
	"WL_SURFACE_ID",
	"WM_PROTOCOLS",
	"WM_DELETE_WINDOW",
	"WM_TAKE_FOCUS",
	"WM_STATE",
	"WM_S0",
	"_NET_SUPPORTED",
	"_NET_SUPPORTING_WM_CHECK",
	"_NET_WM_NAME",
	"_NET_ACTIVE_WINDOW",
	"_NET_WM_STATE",
	"_NET_WM_STATE_FULLSCREEN",
	"UTF8_STRING",
};

typedef struct owl_xwindow {
	owl_xwayland *xwayland;
	uint32_t id;
	int x, y, width, height;
	bool override_redirect;
	bool x_mapped;
	uint32_t surface_id;
	owl_window *window;
	struct wl_list link;
} owl_xwindow;

struct owl_xwayland {
	owl_display *display;
	pid_t pid;
	int display_number;
	char display_name[16];
	int wm_fd;
	int displayfd;
	struct wl_client *client;
	struct wl_listener client_destroy_listener;
	struct wl_event_source *displayfd_source;
	struct wl_event_source *xcb_source;
	struct wl_event_source *sigchld_source;
	xcb_connection_t *xcb;
	xcb_window_t root;
	xcb_window_t wm_window;
	xcb_atom_t atoms[ATOM_COUNT];
	struct wl_list xwindows;
	bool ready;
	bool dpi_set;
};

bool owl_xwayland_is_client(owl_display *display, struct wl_client *client) {
	owl_xwayland *xwayland = display->xwayland;
	return xwayland && xwayland->client && xwayland->client == client;
}

bool owl_xwayland_client_unscaled(owl_display *display, struct wl_client *client) {
	return display->xwayland_unscaled && owl_xwayland_is_client(display, client);
}

static int output_x11_x(owl_display *display, owl_output *output) {
	int x = 0;
	for (int i = 0; i < display->output_count; i++) {
		owl_output *other = display->outputs[i];
		if (other == output || other->x + other->width > output->x) continue;
		int right = output_x11_x(display, other) + other->pixel_width;
		if (right > x) x = right;
	}
	return x;
}

static int output_x11_y(owl_display *display, owl_output *output) {
	int y = 0;
	for (int i = 0; i < display->output_count; i++) {
		owl_output *other = display->outputs[i];
		if (other == output || other->y + other->height > output->y) continue;
		int bottom = output_x11_y(display, other) + other->pixel_height;
		if (bottom > y) y = bottom;
	}
	return y;
}

/**
 * where a monitor sits in x11 space. unscaled they are their real pixel size,
 * so each one is packed against whatever is left of and above it
 */
void owl_xwayland_output_origin(
        owl_display *display,
        owl_output *output,
        int *x,
        int *y
    ) {
	*x = output_x11_x(display, output);
	*y = output_x11_y(display, output);
}

static owl_output *output_for_layout_rect(
        owl_display *display,
        int x,
        int y,
        int width,
        int height
    ) {
	owl_output *output = owl_output_at(display, x + width / 2, y + height / 2);
	if (output) return output;

	for (int i = 0; i < display->output_count; i++) {
		output = display->outputs[i];
		if (x < output->x + output->width && x + width > output->x &&
		    y < output->y + output->height && y + height > output->y) {
			return output;
		}
	}
	return display->output_count > 0 ? display->outputs[0] : NULL;
}

static owl_output *output_for_x11_rect(
        owl_display *display,
        int x,
        int y,
        int width,
        int height
    ) {
	int center_x = x + width / 2;
	int center_y = y + height / 2;
	owl_output *nearest = NULL;
	long nearest_distance = 0;

	for (int i = 0; i < display->output_count; i++) {
		owl_output *output = display->outputs[i];
		int origin_x, origin_y;
		owl_xwayland_output_origin(display, output, &origin_x, &origin_y);

		long dx = 0;
		long dy = 0;
		if (center_x < origin_x) dx = origin_x - center_x;
		if (center_x >= origin_x + output->pixel_width) dx = center_x - (origin_x + output->pixel_width - 1);
		if (center_y < origin_y) dy = origin_y - center_y;
		if (center_y >= origin_y + output->pixel_height) dy = center_y - (origin_y + output->pixel_height - 1);

		long distance = dx * dx + dy * dy;
		if (!nearest || distance < nearest_distance) {
			nearest = output;
			nearest_distance = distance;
		}
	}
	return nearest;
}

/**
 * layout rect to x11 rect, only differs when xwayland is unscaled
 */
static owl_output *layout_to_x11(
        owl_display *display,
        int *x,
        int *y,
        int *width,
        int *height
    ) {
	if (!display->xwayland_unscaled) return NULL;

	owl_output *output = output_for_layout_rect(display, *x, *y, *width, *height);
	if (!output) return NULL;

	int origin_x, origin_y;
	owl_xwayland_output_origin(display, output, &origin_x, &origin_y);
	*x = origin_x + (int)lroundf((*x - output->x) * output->scale);
	*y = origin_y + (int)lroundf((*y - output->y) * output->scale);
	*width = (int)lroundf(*width * output->scale);
	*height = (int)lroundf(*height * output->scale);
	return output;
}

static owl_output *x11_to_layout(
        owl_display *display,
        int *x,
        int *y,
        int *width,
        int *height
    ) {
	if (!display->xwayland_unscaled) return NULL;

	owl_output *output = output_for_x11_rect(display, *x, *y, *width, *height);
	if (!output) return NULL;

	int origin_x, origin_y;
	owl_xwayland_output_origin(display, output, &origin_x, &origin_y);
	*x = output->x + (int)lroundf((*x - origin_x) / output->scale);
	*y = output->y + (int)lroundf((*y - origin_y) / output->scale);
	*width = (int)lroundf(*width / output->scale);
	*height = (int)lroundf(*height / output->scale);
	return output;
}

static owl_xwindow *xwindow_find(owl_xwayland *xwayland, uint32_t id) {
	owl_xwindow *xwindow;
	wl_list_for_each(xwindow, &xwayland->xwindows, link) {
		if (xwindow->id == id) return xwindow;
	}
	return NULL;
}

static void xwindow_remove_owl_window(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	owl_window *window = xwindow->window;
	if (!window) return;

	owl_display *display = xwayland->display;
	xwindow->window = NULL;

	if (window->mapped) {
		window->mapped = false;
		if (!window->override_redirect) {
			owl_invoke_window_callback(display, OWL_WINDOW_EVENT_DESTROY, window);
			owl_foreign_toplevel_closed(display, window);
		}
	}

	wl_list_remove(&window->link);
	display->window_count--;

	free(window->title);
	free(window->app_id);
	free(window);

	owl_display_request_frame(display);
}

static char *read_string_property(
        owl_xwayland *xwayland,
        xcb_window_t window,
        xcb_atom_t property,
        xcb_atom_t type
    ) {
	xcb_get_property_cookie_t cookie = xcb_get_property(xwayland->xcb, 0, window,
		property, type, 0, 2048);
	xcb_get_property_reply_t *reply = xcb_get_property_reply(xwayland->xcb, cookie, NULL);
	if (!reply) return NULL;

	int length = xcb_get_property_value_length(reply);
	if (length <= 0) {
		free(reply);
		return NULL;
	}

	char *value = malloc(length + 1);
	if (value) {
		memcpy(value, xcb_get_property_value(reply), length);
		value[length] = '\0';
	}
	free(reply);
	return value;
}

static void xwindow_update_title(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	if (!xwindow->window) return;

	char *title = read_string_property(xwayland, xwindow->id,
		xwayland->atoms[ATOM_NET_WM_NAME], xwayland->atoms[ATOM_UTF8_STRING]);
	if (!title) {
		title = read_string_property(xwayland, xwindow->id,
			XCB_ATOM_WM_NAME, XCB_ATOM_STRING);
	}

	free(xwindow->window->title);
	xwindow->window->title = title;
	owl_invoke_window_callback(xwayland->display, OWL_WINDOW_EVENT_TITLE_CHANGE,
	                           xwindow->window);
	owl_foreign_toplevel_update_title(xwayland->display, xwindow->window);
}

static void xwindow_update_class(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	if (!xwindow->window) return;

	char *wm_class = read_string_property(xwayland, xwindow->id,
		XCB_ATOM_WM_CLASS, XCB_ATOM_STRING);
	if (!wm_class) return;

	free(xwindow->window->app_id);
	xwindow->window->app_id = strdup(wm_class);
	free(wm_class);
	owl_foreign_toplevel_update_app_id(xwayland->display, xwindow->window);
}

static bool xwindow_supports_protocol(
        owl_xwayland *xwayland,
        owl_xwindow *xwindow,
        xcb_atom_t protocol
    ) {
	xcb_get_property_cookie_t cookie = xcb_get_property(xwayland->xcb, 0, xwindow->id,
		xwayland->atoms[ATOM_WM_PROTOCOLS], XCB_ATOM_ATOM, 0, 64);
	xcb_get_property_reply_t *reply = xcb_get_property_reply(xwayland->xcb, cookie, NULL);
	if (!reply) return false;

	bool found = false;
	xcb_atom_t *atoms = xcb_get_property_value(reply);
	int count = xcb_get_property_value_length(reply) / (int)sizeof(xcb_atom_t);
	for (int i = 0; i < count; i++) {
		if (atoms[i] == protocol) {
			found = true;
			break;
		}
	}
	free(reply);
	return found;
}

static bool xwindow_wants_fullscreen(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	xcb_get_property_cookie_t cookie = xcb_get_property(xwayland->xcb, 0, xwindow->id,
		xwayland->atoms[ATOM_NET_WM_STATE], XCB_ATOM_ATOM, 0, 32);
	xcb_get_property_reply_t *reply = xcb_get_property_reply(xwayland->xcb, cookie, NULL);
	if (!reply) return false;

	bool fullscreen = false;
	xcb_atom_t *atoms = xcb_get_property_value(reply);
	int count = xcb_get_property_value_length(reply) / (int)sizeof(xcb_atom_t);
	for (int i = 0; i < count; i++) {
		if (atoms[i] == xwayland->atoms[ATOM_NET_WM_STATE_FULLSCREEN]) fullscreen = true;
	}
	free(reply);
	return fullscreen;
}

/**
 * games set the fullscreen state on the window before mapping it, so it is
 * read here and applied as soon as the window exists
 */
static void xwindow_try_map(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	owl_window *window = xwindow->window;
	if (!window || !xwindow->x_mapped || window->mapped) return;
	if (!window->surface || !window->surface->has_content) return;

	owl_window_map(window);
	if (!window->override_redirect && xwindow_wants_fullscreen(xwayland, xwindow)) {
		owl_window_set_fullscreen(window, true);
	}
}

static void xwindow_pair(owl_xwayland *xwayland, owl_xwindow *xwindow, owl_surface *surface) {
	owl_display *display = xwayland->display;

	owl_window *window = calloc(1, sizeof(owl_window));
	if (!window) return;

	window->display = display;
	window->surface = surface;
	window->xwayland = true;
	window->override_redirect = xwindow->override_redirect;
	window->x11_id = xwindow->id;
	window->x = xwindow->x;
	window->y = xwindow->y;
	window->width = xwindow->width;
	window->height = xwindow->height;
	owl_output *output = x11_to_layout(display, &window->x, &window->y,
		&window->width, &window->height);
	if (output) owl_surface_set_output(surface, output);

	wl_list_insert(&display->windows, &window->link);
	display->window_count++;

	xwindow->window = window;

	xwindow_update_title(xwayland, xwindow);
	xwindow_update_class(xwayland, xwindow);
	xwindow_try_map(xwayland, xwindow);
}

void owl_xwayland_surface_committed(owl_display *display, owl_surface *surface) {
	owl_xwayland *xwayland = display->xwayland;
	if (!xwayland || !xwayland->ready || !xwayland->client) return;
	if (wl_resource_get_client(surface->resource) != xwayland->client) return;

	uint32_t resource_id = wl_resource_get_id(surface->resource);

	owl_xwindow *xwindow;
	wl_list_for_each(xwindow, &xwayland->xwindows, link) {
		if (xwindow->surface_id != resource_id) continue;
		if (!xwindow->window) {
			xwindow_pair(xwayland, xwindow, surface);
		} else {
			xwindow_try_map(xwayland, xwindow);
		}
		return;
	}

	static int unmatched_logged = 0;
	if (unmatched_logged < 20) {
		unmatched_logged++;
		fprintf(stderr, "owl: xwayland surface %u committed, no matching x11 window\n",
		        resource_id);
	}
}

void owl_xwayland_surface_destroyed(owl_display *display, owl_surface *surface) {
	owl_xwayland *xwayland = display->xwayland;
	if (!xwayland) return;

	owl_xwindow *xwindow;
	wl_list_for_each(xwindow, &xwayland->xwindows, link) {
		if (xwindow->window && xwindow->window->surface == surface) {
			xwindow_remove_owl_window(xwayland, xwindow);
			xwindow->surface_id = 0;
			return;
		}
	}
}

void owl_xwayland_window_focus(owl_window *window) {
	owl_xwayland *xwayland = window->display->xwayland;
	if (!xwayland || !xwayland->xcb) return;

	owl_xwindow *xwindow = xwindow_find(xwayland, window->x11_id);
	if (!xwindow) return;

	xcb_set_input_focus(xwayland->xcb, XCB_INPUT_FOCUS_POINTER_ROOT,
	                    xwindow->id, XCB_CURRENT_TIME);

	if (xwindow_supports_protocol(xwayland, xwindow, xwayland->atoms[ATOM_WM_TAKE_FOCUS])) {
		xcb_client_message_event_t message = {0};
		message.response_type = XCB_CLIENT_MESSAGE;
		message.format = 32;
		message.window = xwindow->id;
		message.type = xwayland->atoms[ATOM_WM_PROTOCOLS];
		message.data.data32[0] = xwayland->atoms[ATOM_WM_TAKE_FOCUS];
		message.data.data32[1] = XCB_CURRENT_TIME;
		xcb_send_event(xwayland->xcb, 0, xwindow->id,
		               XCB_EVENT_MASK_NO_EVENT, (const char *)&message);
	}

	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->root,
	                    xwayland->atoms[ATOM_NET_ACTIVE_WINDOW], XCB_ATOM_WINDOW, 32, 1,
	                    &xwindow->id);
	xcb_flush(xwayland->xcb);
}

/**
 * icccm 4.1.5, tell the client where it really is when it didn't get what it
 * asked for. without this wine clips the cursor to the wrong monitor
 */
static void send_configure_notify(owl_xwayland *xwayland, owl_xwindow *xwindow) {
	xcb_configure_notify_event_t notify = {
		.response_type = XCB_CONFIGURE_NOTIFY,
		.event = xwindow->id,
		.window = xwindow->id,
		.above_sibling = XCB_NONE,
		.x = (int16_t)xwindow->x,
		.y = (int16_t)xwindow->y,
		.width = (uint16_t)xwindow->width,
		.height = (uint16_t)xwindow->height,
		.border_width = 0,
		.override_redirect = 0,
	};
	xcb_send_event(xwayland->xcb, 0, xwindow->id, XCB_EVENT_MASK_STRUCTURE_NOTIFY,
		(const char *)&notify);
}

void owl_xwayland_window_set_fullscreen(owl_window *window, bool fullscreen) {
	owl_xwayland *xwayland = window->display->xwayland;
	if (!xwayland || !xwayland->xcb) return;

	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, window->x11_id,
		xwayland->atoms[ATOM_NET_WM_STATE], XCB_ATOM_ATOM, 32, fullscreen ? 1 : 0,
		&xwayland->atoms[ATOM_NET_WM_STATE_FULLSCREEN]);
	xcb_flush(xwayland->xcb);
}

static bool rect_on_any_output(
        owl_display *display,
        int x,
        int y,
        int width,
        int height
    ) {
	for (int i = 0; i < display->output_count; i++) {
		owl_output *output = display->outputs[i];
		if (x < output->x + output->width && x + width > output->x &&
		    y < output->y + output->height && y + height > output->y) {
			return true;
		}
	}
	return false;
}

/**
 * windows on a hidden tag are parked off screen and the x client is not told.
 * wine unmaps a window it thinks left the screen
 */
void owl_xwayland_window_configure(
        owl_window *window,
        int x,
        int y,
        int width,
        int height
    ) {
	owl_xwayland *xwayland = window->display->xwayland;
	if (!xwayland || !xwayland->xcb) return;

	owl_xwindow *xwindow = xwindow_find(xwayland, window->x11_id);
	if (!xwindow) return;

	owl_display *display = window->display;
	bool keep_width = width <= 0;
	bool keep_height = height <= 0;
	if (keep_width) width = display->xwayland_unscaled ? window->width : xwindow->width;
	if (keep_height) height = display->xwayland_unscaled ? window->height : xwindow->height;
	if (!rect_on_any_output(display, x, y, width, height)) return;

	owl_output *output = layout_to_x11(display, &x, &y, &width, &height);
	if (output && window->surface) owl_surface_set_output(window->surface, output);

	xwindow->x = x;
	xwindow->y = y;
	if (!keep_width || output) xwindow->width = width;
	if (!keep_height || output) xwindow->height = height;

	uint32_t values[4] = {
		(uint32_t)xwindow->x, (uint32_t)xwindow->y,
		(uint32_t)xwindow->width, (uint32_t)xwindow->height,
	};
	xcb_configure_window(xwayland->xcb, xwindow->id,
		XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
		XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
	send_configure_notify(xwayland, xwindow);
	xcb_flush(xwayland->xcb);
}

void owl_xwayland_window_close(owl_window *window) {
	owl_xwayland *xwayland = window->display->xwayland;
	if (!xwayland || !xwayland->xcb) return;

	owl_xwindow *xwindow = xwindow_find(xwayland, window->x11_id);
	if (!xwindow) return;

	if (xwindow_supports_protocol(xwayland, xwindow, xwayland->atoms[ATOM_WM_DELETE_WINDOW])) {
		xcb_client_message_event_t message = {0};
		message.response_type = XCB_CLIENT_MESSAGE;
		message.format = 32;
		message.window = xwindow->id;
		message.type = xwayland->atoms[ATOM_WM_PROTOCOLS];
		message.data.data32[0] = xwayland->atoms[ATOM_WM_DELETE_WINDOW];
		message.data.data32[1] = XCB_CURRENT_TIME;
		xcb_send_event(xwayland->xcb, 0, xwindow->id,
		               XCB_EVENT_MASK_NO_EVENT, (const char *)&message);
	} else {
		xcb_kill_client(xwayland->xcb, xwindow->id);
	}
	xcb_flush(xwayland->xcb);
}

/**
 * sets Xft.dpi on the root window from the biggest scale, x11 only has one dpi.
 * other resources are kept
 */
static void xwm_update_dpi(owl_xwayland *xwayland) {
	owl_display *display = xwayland->display;

	float scale = 1.0f;
	for (int i = 0; i < display->output_count; i++) {
		if (display->outputs[i]->scale > scale) scale = display->outputs[i]->scale;
	}
	bool wanted = display->xwayland_unscaled && scale > 1.0f;
	if (!wanted && !xwayland->dpi_set) return;

	xcb_get_property_cookie_t cookie = xcb_get_property(xwayland->xcb, 0, xwayland->root,
		XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 0, 1 << 20);
	xcb_get_property_reply_t *reply = xcb_get_property_reply(xwayland->xcb, cookie, NULL);
	if (reply && reply->bytes_after > 0) {
		free(reply);
		return;
	}

	const char *old = reply ? xcb_get_property_value(reply) : "";
	int old_length = reply ? xcb_get_property_value_length(reply) : 0;
	char *resources = malloc((size_t)old_length + 64);
	if (!resources) {
		free(reply);
		return;
	}

	int length = 0;
	int line_start = 0;
	for (int i = 0; i <= old_length; i++) {
		if (i < old_length && old[i] != '\n') continue;
		int line_length = i - line_start;
		if (line_length > 0 && strncmp(old + line_start, "Xft.dpi:", 8) != 0) {
			memcpy(resources + length, old + line_start, line_length);
			length += line_length;
			resources[length++] = '\n';
		}
		line_start = i + 1;
	}
	if (wanted) {
		length += snprintf(resources + length, 64, "Xft.dpi:\t%d\n",
			(int)lroundf(96.0f * scale));
	}

	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->root,
		XCB_ATOM_RESOURCE_MANAGER, XCB_ATOM_STRING, 8, length, resources);
	xwayland->dpi_set = wanted;

	free(resources);
	free(reply);
}

void owl_xwayland_outputs_changed(owl_display *display) {
	owl_xwayland *xwayland = display->xwayland;
	if (!xwayland || !xwayland->ready || !xwayland->xcb) return;

	owl_xwindow *xwindow;
	wl_list_for_each(xwindow, &xwayland->xwindows, link) {
		owl_window *window = xwindow->window;
		if (!window || !window->mapped || window->override_redirect) continue;
		owl_xwayland_window_configure(window, window->x, window->y,
			window->width, window->height);
	}

	xwm_update_dpi(xwayland);
	xcb_flush(xwayland->xcb);
}

void owl_display_set_xwayland_unscaled(owl_display *display, bool unscaled) {
	if (!display || display->xwayland_unscaled == unscaled) return;

	display->xwayland_unscaled = unscaled;
	owl_surface *surface;
	wl_list_for_each(surface, &display->surfaces, link) {
		surface->sent_scale = 0.0f;
	}
	owl_update_surface_outputs(display);
	owl_outputs_resend_xwayland(display);
	owl_display_request_frame(display);
}

static void handle_create_notify(owl_xwayland *xwayland, xcb_create_notify_event_t *event) {
	if (event->window == xwayland->wm_window) return;

	owl_xwindow *xwindow = calloc(1, sizeof(owl_xwindow));
	if (!xwindow) return;

	xwindow->xwayland = xwayland;
	xwindow->id = event->window;
	xwindow->x = event->x;
	xwindow->y = event->y;
	xwindow->width = event->width;
	xwindow->height = event->height;
	xwindow->override_redirect = event->override_redirect;
	wl_list_insert(&xwayland->xwindows, &xwindow->link);

	uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
	xcb_change_window_attributes(xwayland->xcb, xwindow->id, XCB_CW_EVENT_MASK, &mask);
}

static void handle_destroy_notify(owl_xwayland *xwayland, xcb_destroy_notify_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
	if (!xwindow) return;

	xwindow_remove_owl_window(xwayland, xwindow);
	wl_list_remove(&xwindow->link);
	free(xwindow);
}

static void handle_map_request(owl_xwayland *xwayland, xcb_map_request_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);

	xcb_map_window(xwayland->xcb, event->window);

	if (xwindow) {
		uint32_t state[2] = { 1, XCB_WINDOW_NONE };
		xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwindow->id,
		                    xwayland->atoms[ATOM_WM_STATE], xwayland->atoms[ATOM_WM_STATE],
		                    32, 2, state);
	}
	xcb_flush(xwayland->xcb);
}

static void handle_map_notify(owl_xwayland *xwayland, xcb_map_notify_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
	if (!xwindow) return;

	xwindow->x_mapped = true;
	xwindow->override_redirect = event->override_redirect;
	if (xwindow->window) {
		xwindow->window->override_redirect = event->override_redirect;
	}
	xwindow_try_map(xwayland, xwindow);
}

/**
 * icccm 4.1.4, WM_STATE has to go to withdrawn here. wine waits for it before
 * mapping the window again
 */
static void handle_unmap_notify(owl_xwayland *xwayland, xcb_unmap_notify_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
	if (!xwindow) return;

	xwindow->x_mapped = false;
	xwindow->surface_id = 0;
	xwindow_remove_owl_window(xwayland, xwindow);

	if (!xwindow->override_redirect) {
		uint32_t state[2] = { 0, XCB_WINDOW_NONE };
		xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwindow->id,
		                    xwayland->atoms[ATOM_WM_STATE], xwayland->atoms[ATOM_WM_STATE],
		                    32, 2, state);
	}
}

static void handle_configure_request(owl_xwayland *xwayland, xcb_configure_request_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);

	if (xwindow && xwindow->window && xwindow->window->mapped &&
	    !xwindow->window->override_redirect) {
		uint32_t values[4] = {
			(uint32_t)xwindow->x, (uint32_t)xwindow->y,
			(uint32_t)xwindow->width, (uint32_t)xwindow->height,
		};
		xcb_configure_window(xwayland->xcb, event->window,
			XCB_CONFIG_WINDOW_X | XCB_CONFIG_WINDOW_Y |
			XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT, values);
		send_configure_notify(xwayland, xwindow);
		xcb_flush(xwayland->xcb);
		return;
	}

	uint32_t values[7];
	int value_count = 0;
	uint16_t mask = 0;

	if (event->value_mask & XCB_CONFIG_WINDOW_X) {
		mask |= XCB_CONFIG_WINDOW_X;
		values[value_count++] = event->x;
	}
	if (event->value_mask & XCB_CONFIG_WINDOW_Y) {
		mask |= XCB_CONFIG_WINDOW_Y;
		values[value_count++] = event->y;
	}
	if (event->value_mask & XCB_CONFIG_WINDOW_WIDTH) {
		mask |= XCB_CONFIG_WINDOW_WIDTH;
		values[value_count++] = event->width;
	}
	if (event->value_mask & XCB_CONFIG_WINDOW_HEIGHT) {
		mask |= XCB_CONFIG_WINDOW_HEIGHT;
		values[value_count++] = event->height;
	}
	if (event->value_mask & XCB_CONFIG_WINDOW_BORDER_WIDTH) {
		mask |= XCB_CONFIG_WINDOW_BORDER_WIDTH;
		values[value_count++] = event->border_width;
	}

	if (mask) {
		xcb_configure_window(xwayland->xcb, event->window, mask, values);
		xcb_flush(xwayland->xcb);
	}
}

static void handle_configure_notify(owl_xwayland *xwayland, xcb_configure_notify_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
	if (!xwindow) return;

	xwindow->x = event->x;
	xwindow->y = event->y;
	xwindow->width = event->width;
	xwindow->height = event->height;
	xwindow->override_redirect = event->override_redirect;

	if (xwindow->window && xwindow->window->override_redirect) {
		owl_window *window = xwindow->window;
		window->x = event->x;
		window->y = event->y;
		window->width = event->width;
		window->height = event->height;
		owl_output *output = x11_to_layout(xwayland->display, &window->x, &window->y,
			&window->width, &window->height);
		if (output && window->surface) owl_surface_set_output(window->surface, output);
		owl_display_request_frame(xwayland->display);
	}
}

static void handle_client_message(owl_xwayland *xwayland, xcb_client_message_event_t *event) {
	if (event->type == xwayland->atoms[ATOM_WL_SURFACE_ID]) {
		owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
		if (!xwindow) {
			fprintf(stderr, "owl: WL_SURFACE_ID for unknown x11 window %u\n", event->window);
			return;
		}

		xwindow->surface_id = event->data.data32[0];

		struct wl_resource *resource = wl_client_get_object(xwayland->client,
			xwindow->surface_id);
		if (resource) {
			owl_surface *surface = owl_surface_from_resource(resource);
			if (surface && !xwindow->window) {
				xwindow_pair(xwayland, xwindow, surface);
			}
		}
		return;
	}

	if (event->type == xwayland->atoms[ATOM_NET_WM_STATE]) {
		owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
		if (!xwindow || !xwindow->window || !xwindow->window->mapped) return;
		xcb_atom_t fullscreen = xwayland->atoms[ATOM_NET_WM_STATE_FULLSCREEN];
		if (event->data.data32[1] != fullscreen && event->data.data32[2] != fullscreen) return;

		uint32_t action = event->data.data32[0];
		bool wanted = action == 2 ? !xwindow->window->fullscreen : action == 1;
		if (wanted != xwindow->window->fullscreen) {
			owl_window_set_fullscreen(xwindow->window, wanted);
		}
		return;
	}

	if (event->type == xwayland->atoms[ATOM_NET_ACTIVE_WINDOW]) {
		owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
		if (xwindow && xwindow->window && xwindow->window->mapped) {
			owl_invoke_window_callback(xwayland->display,
				OWL_WINDOW_EVENT_ACTIVATE_REQUEST, xwindow->window);
		}
	}
}

static void handle_property_notify(owl_xwayland *xwayland, xcb_property_notify_event_t *event) {
	owl_xwindow *xwindow = xwindow_find(xwayland, event->window);
	if (!xwindow || !xwindow->window) return;

	if (event->atom == xwayland->atoms[ATOM_NET_WM_NAME] || event->atom == XCB_ATOM_WM_NAME) {
		xwindow_update_title(xwayland, xwindow);
	} else if (event->atom == XCB_ATOM_WM_CLASS) {
		xwindow_update_class(xwayland, xwindow);
	}
}

static int handle_xcb_event(int fd, uint32_t mask, void *data) {
	owl_xwayland *xwayland = data;

	if (xcb_connection_has_error(xwayland->xcb)) {
		fprintf(stderr, "owl: xwayland connection error\n");
		wl_event_source_remove(xwayland->xcb_source);
		xwayland->xcb_source = NULL;
		return 0;
	}

	xcb_generic_event_t *event;
	while ((event = xcb_poll_for_event(xwayland->xcb)) != NULL) {
		switch (event->response_type & 0x7f) {
		case XCB_CREATE_NOTIFY:
			handle_create_notify(xwayland, (xcb_create_notify_event_t *)event);
			break;
		case XCB_DESTROY_NOTIFY:
			handle_destroy_notify(xwayland, (xcb_destroy_notify_event_t *)event);
			break;
		case XCB_MAP_REQUEST:
			handle_map_request(xwayland, (xcb_map_request_event_t *)event);
			break;
		case XCB_MAP_NOTIFY:
			handle_map_notify(xwayland, (xcb_map_notify_event_t *)event);
			break;
		case XCB_UNMAP_NOTIFY:
			handle_unmap_notify(xwayland, (xcb_unmap_notify_event_t *)event);
			break;
		case XCB_CONFIGURE_REQUEST:
			handle_configure_request(xwayland, (xcb_configure_request_event_t *)event);
			break;
		case XCB_CONFIGURE_NOTIFY:
			handle_configure_notify(xwayland, (xcb_configure_notify_event_t *)event);
			break;
		case XCB_CLIENT_MESSAGE:
			handle_client_message(xwayland, (xcb_client_message_event_t *)event);
			break;
		case XCB_PROPERTY_NOTIFY:
			handle_property_notify(xwayland, (xcb_property_notify_event_t *)event);
			break;
		default:
			break;
		}
		free(event);
	}

	xcb_flush(xwayland->xcb);
	return 0;
}

static xcb_render_pictformat_t find_argb32_format(xcb_connection_t *xcb) {
	xcb_render_query_pict_formats_reply_t *reply = xcb_render_query_pict_formats_reply(
		xcb, xcb_render_query_pict_formats(xcb), NULL);
	if (!reply) {
		return 0;
	}

	xcb_render_pictformat_t format = 0;
	xcb_render_pictforminfo_iterator_t it = xcb_render_query_pict_formats_formats_iterator(reply);
	for (; it.rem; xcb_render_pictforminfo_next(&it)) {
		if (it.data->type == XCB_RENDER_PICT_TYPE_DIRECT && it.data->depth == 32 &&
		    it.data->direct.alpha_shift == 24 && it.data->direct.red_shift == 16) {
			format = it.data->id;
			break;
		}
	}
	free(reply);
	return format;
}

static void set_root_cursor(owl_xwayland *xwayland) {
	xcb_connection_t *xcb = xwayland->xcb;
	xcb_render_pictformat_t format = find_argb32_format(xcb);
	if (!format) {
		return;
	}

	int width, height, hotspot_x, hotspot_y;
	const uint8_t *pixels = owl_cursor_shape_image(0, &width, &height, &hotspot_x, &hotspot_y);

	xcb_pixmap_t pixmap = xcb_generate_id(xcb);
	xcb_gcontext_t gc = xcb_generate_id(xcb);
	xcb_render_picture_t picture = xcb_generate_id(xcb);
	xcb_cursor_t cursor = xcb_generate_id(xcb);

	xcb_create_pixmap(xcb, 32, pixmap, xwayland->root, width, height);
	xcb_create_gc(xcb, gc, pixmap, 0, NULL);
	xcb_put_image(xcb, XCB_IMAGE_FORMAT_Z_PIXMAP, pixmap, gc, width, height, 0, 0, 0, 32,
	              width * height * 4, pixels);
	xcb_render_create_picture(xcb, picture, pixmap, format, 0, NULL);
	xcb_render_create_cursor(xcb, cursor, picture, hotspot_x, hotspot_y);
	xcb_change_window_attributes(xcb, xwayland->root, XCB_CW_CURSOR, &cursor);

	xcb_free_cursor(xcb, cursor);
	xcb_render_free_picture(xcb, picture);
	xcb_free_gc(xcb, gc);
	xcb_free_pixmap(xcb, pixmap);
}

void owl_xwayland_cursor_theme_changed(owl_display *display) {
	owl_xwayland *xwayland = display->xwayland;
	if (!xwayland || !xwayland->ready || !xwayland->xcb) {
		return;
	}
	set_root_cursor(xwayland);
	xcb_flush(xwayland->xcb);
}

static bool xwm_start(owl_xwayland *xwayland) {
	xwayland->xcb = xcb_connect_to_fd(xwayland->wm_fd, NULL);
	if (!xwayland->xcb || xcb_connection_has_error(xwayland->xcb)) {
		fprintf(stderr, "owl: failed to connect to xwayland wm fd\n");
		return false;
	}

	const xcb_setup_t *setup = xcb_get_setup(xwayland->xcb);
	xcb_screen_iterator_t iterator = xcb_setup_roots_iterator(setup);
	xwayland->root = iterator.data->root;

	xcb_intern_atom_cookie_t cookies[ATOM_COUNT];
	for (int i = 0; i < ATOM_COUNT; i++) {
		cookies[i] = xcb_intern_atom(xwayland->xcb, 0,
			strlen(atom_names[i]), atom_names[i]);
	}
	for (int i = 0; i < ATOM_COUNT; i++) {
		xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(xwayland->xcb,
			cookies[i], NULL);
		if (reply) {
			xwayland->atoms[i] = reply->atom;
			free(reply);
		}
	}

	uint32_t mask = XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
	                XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY |
	                XCB_EVENT_MASK_PROPERTY_CHANGE;
	xcb_change_window_attributes(xwayland->xcb, xwayland->root, XCB_CW_EVENT_MASK, &mask);

	xcb_composite_redirect_subwindows(xwayland->xcb, xwayland->root,
	                                  XCB_COMPOSITE_REDIRECT_MANUAL);
	set_root_cursor(xwayland);

	xwayland->wm_window = xcb_generate_id(xwayland->xcb);
	xcb_create_window(xwayland->xcb, XCB_COPY_FROM_PARENT, xwayland->wm_window,
	                  xwayland->root, 0, 0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
	                  iterator.data->root_visual, 0, NULL);

	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->wm_window,
	                    xwayland->atoms[ATOM_NET_WM_NAME],
	                    xwayland->atoms[ATOM_UTF8_STRING], 8, 3, "owl");
	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->wm_window,
	                    xwayland->atoms[ATOM_NET_SUPPORTING_WM_CHECK],
	                    XCB_ATOM_WINDOW, 32, 1, &xwayland->wm_window);
	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->root,
	                    xwayland->atoms[ATOM_NET_SUPPORTING_WM_CHECK],
	                    XCB_ATOM_WINDOW, 32, 1, &xwayland->wm_window);

	xcb_atom_t supported[3] = {
		xwayland->atoms[ATOM_NET_WM_STATE],
		xwayland->atoms[ATOM_NET_WM_STATE_FULLSCREEN],
		xwayland->atoms[ATOM_NET_ACTIVE_WINDOW],
	};
	xcb_change_property(xwayland->xcb, XCB_PROP_MODE_REPLACE, xwayland->root,
	                    xwayland->atoms[ATOM_NET_SUPPORTED], XCB_ATOM_ATOM, 32, 3, supported);

	xcb_set_selection_owner(xwayland->xcb, xwayland->wm_window,
	                        xwayland->atoms[ATOM_WM_S0], XCB_CURRENT_TIME);

	xcb_flush(xwayland->xcb);

	xwayland->xcb_source = wl_event_loop_add_fd(xwayland->display->event_loop,
		xcb_get_file_descriptor(xwayland->xcb), WL_EVENT_READABLE,
		handle_xcb_event, xwayland);

	xwayland->ready = true;
	xwm_update_dpi(xwayland);
	xcb_flush(xwayland->xcb);
	fprintf(stderr, "owl: xwayland ready on %s\n", xwayland->display_name);
	return true;
}

static int handle_displayfd(int fd, uint32_t mask, void *data) {
	owl_xwayland *xwayland = data;

	char buffer[16];
	ssize_t bytes = read(fd, buffer, sizeof(buffer) - 1);
	if (bytes <= 0) {
		fprintf(stderr, "owl: xwayland failed to start\n");
	} else {
		xwm_start(xwayland);
	}

	wl_event_source_remove(xwayland->displayfd_source);
	xwayland->displayfd_source = NULL;
	close(xwayland->displayfd);
	xwayland->displayfd = -1;
	return 0;
}

static int handle_sigchld(int signal_number, void *data) {
	owl_xwayland *xwayland = data;

	pid_t pid;
	int status;
	while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
		if (xwayland && pid == xwayland->pid) {
			fprintf(stderr, "owl: xwayland exited\n");
			xwayland->pid = -1;
			if (xwayland->xcb_source) {
				wl_event_source_remove(xwayland->xcb_source);
				xwayland->xcb_source = NULL;
			}
			xwayland->ready = false;
		}
	}
	return 0;
}

static int find_free_display(void) {
	for (int i = 0; i < XWAYLAND_MAX_DISPLAY; i++) {
		char lock_path[64];
		char socket_path[64];
		snprintf(lock_path, sizeof(lock_path), "/tmp/.X%d-lock", i);
		snprintf(socket_path, sizeof(socket_path), "/tmp/.X11-unix/X%d", i);

		struct stat lock_stat;
		struct stat socket_stat;
		if (stat(lock_path, &lock_stat) != 0 && stat(socket_path, &socket_stat) != 0) {
			return i;
		}
	}
	return -1;
}

static void handle_client_destroy(struct wl_listener *listener, void *data) {
	owl_xwayland *xwayland = wl_container_of(listener, xwayland, client_destroy_listener);
	xwayland->client = NULL;
}

bool owl_xwayland_init(owl_display *display) {
	if (getenv("OWL_NO_XWAYLAND")) {
		fprintf(stderr, "owl: xwayland disabled by OWL_NO_XWAYLAND\n");
		return false;
	}

	owl_xwayland *xwayland = calloc(1, sizeof(owl_xwayland));
	if (!xwayland) return false;

	xwayland->display = display;
	xwayland->wm_fd = -1;
	xwayland->displayfd = -1;
	xwayland->pid = -1;
	wl_list_init(&xwayland->xwindows);

	xwayland->display_number = find_free_display();
	if (xwayland->display_number < 0) {
		fprintf(stderr, "owl: no free X display\n");
		free(xwayland);
		return false;
	}
	snprintf(xwayland->display_name, sizeof(xwayland->display_name),
	         ":%d", xwayland->display_number);

	int wl_pair[2];
	int wm_pair[2];
	int display_pipe[2];

	if (socketpair(AF_UNIX, SOCK_STREAM, 0, wl_pair) != 0) {
		free(xwayland);
		return false;
	}
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, wm_pair) != 0) {
		close(wl_pair[0]);
		close(wl_pair[1]);
		free(xwayland);
		return false;
	}
	if (pipe(display_pipe) != 0) {
		close(wl_pair[0]);
		close(wl_pair[1]);
		close(wm_pair[0]);
		close(wm_pair[1]);
		free(xwayland);
		return false;
	}

	xwayland->pid = fork();
	if (xwayland->pid < 0) {
		close(wl_pair[0]);
		close(wl_pair[1]);
		close(wm_pair[0]);
		close(wm_pair[1]);
		close(display_pipe[0]);
		close(display_pipe[1]);
		free(xwayland);
		return false;
	}

	if (xwayland->pid == 0) {
		close(wl_pair[0]);
		close(wm_pair[0]);
		close(display_pipe[0]);

		char wayland_socket_str[16];
		char displayfd_str[16];
		char wm_fd_str[16];
		snprintf(wayland_socket_str, sizeof(wayland_socket_str), "%d", wl_pair[1]);
		snprintf(displayfd_str, sizeof(displayfd_str), "%d", display_pipe[1]);
		snprintf(wm_fd_str, sizeof(wm_fd_str), "%d", wm_pair[1]);

		setenv("WAYLAND_SOCKET", wayland_socket_str, 1);
		unsetenv("DISPLAY");

		sigset_t mask;
		sigemptyset(&mask);
		sigprocmask(SIG_SETMASK, &mask, NULL);
		signal(SIGPIPE, SIG_DFL);

		execlp("Xwayland", "Xwayland", xwayland->display_name,
		       "-rootless", "-core", "-noreset",
		       "-displayfd", displayfd_str,
		       "-wm", wm_fd_str,
		       (char *)NULL);
		fprintf(stderr, "owl: failed to exec Xwayland: %s\n", strerror(errno));
		_exit(1);
	}

	close(wl_pair[1]);
	close(wm_pair[1]);
	close(display_pipe[1]);

	xwayland->wm_fd = wm_pair[0];
	xwayland->displayfd = display_pipe[0];

	xwayland->client = wl_client_create(display->wayland_display, wl_pair[0]);
	if (!xwayland->client) {
		fprintf(stderr, "owl: failed to create xwayland wl_client\n");
		close(wl_pair[0]);
	} else {
		xwayland->client_destroy_listener.notify = handle_client_destroy;
		wl_client_add_destroy_listener(xwayland->client,
			&xwayland->client_destroy_listener);
	}

	xwayland->displayfd_source = wl_event_loop_add_fd(display->event_loop,
		xwayland->displayfd, WL_EVENT_READABLE, handle_displayfd, xwayland);

	xwayland->sigchld_source = wl_event_loop_add_signal(display->event_loop,
		SIGCHLD, handle_sigchld, xwayland);

	setenv("DISPLAY", xwayland->display_name, 1);

	display->xwayland = xwayland;
	fprintf(stderr, "owl: xwayland starting on %s (pid %d)\n",
	        xwayland->display_name, xwayland->pid);
	return true;
}

void owl_xwayland_cleanup(owl_display *display) {
	owl_xwayland *xwayland = display->xwayland;
	if (!xwayland) return;

	owl_xwindow *xwindow, *tmp;
	wl_list_for_each_safe(xwindow, tmp, &xwayland->xwindows, link) {
		xwindow_remove_owl_window(xwayland, xwindow);
		wl_list_remove(&xwindow->link);
		free(xwindow);
	}

	if (xwayland->xcb_source) wl_event_source_remove(xwayland->xcb_source);
	if (xwayland->displayfd_source) wl_event_source_remove(xwayland->displayfd_source);
	if (xwayland->sigchld_source) wl_event_source_remove(xwayland->sigchld_source);
	if (xwayland->xcb) xcb_disconnect(xwayland->xcb);
	else if (xwayland->wm_fd >= 0) close(xwayland->wm_fd);
	if (xwayland->displayfd >= 0) close(xwayland->displayfd);

	if (xwayland->pid > 0) {
		kill(xwayland->pid, SIGTERM);

		bool exited = false;
		for (int i = 0; i < 50; i++) {
			if (waitpid(xwayland->pid, NULL, WNOHANG) == xwayland->pid) {
				exited = true;
				break;
			}
			struct timespec delay = { .tv_sec = 0, .tv_nsec = 10000000 };
			nanosleep(&delay, NULL);
		}
		if (!exited) {
			fprintf(stderr, "owl: xwayland ignored SIGTERM, killing\n");
			kill(xwayland->pid, SIGKILL);
			waitpid(xwayland->pid, NULL, 0);
		}
	}

	display->xwayland = NULL;
	free(xwayland);
}

const char *owl_display_get_x11_display(owl_display *display) {
	if (!display || !display->xwayland || !display->xwayland->ready) return NULL;
	return display->xwayland->display_name;
}
