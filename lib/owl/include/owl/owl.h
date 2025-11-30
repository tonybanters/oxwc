#ifndef OWL_H
#define OWL_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>

struct wl_resource;
struct wl_global;
struct wl_display;
struct wl_event_loop;
struct gbm_surface;
struct gbm_bo;
struct gbm_device;
struct libinput;
struct udev;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;
struct wl_event_source;
typedef struct owl_display owl_display;

owl_display *owl_display_create(void);
void owl_display_destroy(owl_display *display);
void owl_display_run(owl_display *display);
void owl_display_terminate(owl_display *display);
const char *owl_display_get_socket(owl_display *display);

#endif
