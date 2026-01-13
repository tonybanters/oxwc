#ifndef DWC_TYPES_H
#define DWC_TYPES_H

#include <owl/owl.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include "config.h"

typedef struct dwc_toplevel dwc_toplevel;
typedef struct dwc_server dwc_server;

struct dwc_toplevel {
	dwc_server *server;
	owl_window *window;
	owl_output *output;
	bool is_fullscreen;
	bool is_floating;
	int preset_index;
	dwc_toplevel *next;
	dwc_toplevel *prev;
};

struct dwc_server {
	owl_display *display;

	dwc_config config;

	dwc_toplevel *toplevels;
	int toplevel_count;

	bool gaps_enabled;
	int output_count;
	owl_output *active_output;
	dwc_toplevel *grabbed;
	dwc_toplevel *hovered;
	uint32_t resize_edges;

	int ipc_fd;
	char *ipc_path;
};

#endif
