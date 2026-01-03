#ifndef DWC_CONFIG_H
#define DWC_CONFIG_H

#include <stdbool.h>
#include <stdint.h>
#include <xkbcommon/xkbcommon.h>
#include <owl/owl.h>

typedef struct dwc_server dwc_server;

typedef struct {
	int gap_inner;
	int gap_outer;
	bool smart_gaps;
	bool gaps_enabled;
	int border_width;
	int repeat_rate;
	int repeat_delay;
	uint32_t modkey;

	char *terminal;
	char *startup_cmd;
	int tag_count;
	bool warp_cursor;
	bool warp_cursor_on_send;
	float master_factor;
	int num_master;
	bool tap_to_click;
	bool natural_scroll;
	char *accel_profile;
} dwc_config;

#endif
