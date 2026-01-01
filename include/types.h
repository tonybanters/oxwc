#ifndef DWC_TYPES_H
#define DWC_TYPES_H

#include <owl/owl.h>
#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include "config.h"
typedef struct dwc_server dwc_server;

struct dwc_server {
	owl_display *display;

	bool gaps_enabled;
	int output_count;
	owl_output *active_output;
	uint32_t resize_edges;

	int ipc_fd;
};

#endif
