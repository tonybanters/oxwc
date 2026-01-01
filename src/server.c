#include "dwc.h"
#include "config.h"
#include <signal.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <limits.h>
#include <time.h>
#include <math.h>
#include <linux/input-event-codes.h>
#include <wayland-server-core.h>

dwc_server *g_server = NULL;

bool server_init(dwc_server *server, const char *config_path) {
	memset(server, 0, sizeof(dwc_server));
	server->ipc_fd = -1;

	server->display = owl_display_create();
	if (!server->display) {
		fprintf(stderr, "dwc: failed to create owl display\n");
		return false;
	}

	int output_count = 0;
	owl_output **outputs = owl_display_get_outputs(server->display, &output_count);
	server->active_output = server->output_count > 0 ? outputs[0] : NULL;

	g_server = server;

	return true;
}

void server_run(dwc_server *server, const char *startup_cmd) {

	fprintf(stderr, "dwc: running on %s\n", owl_display_get_socket(server->display));
	owl_display_run(server->display);
}

void server_cleanup(dwc_server *server) {
	owl_display_destroy(server->display);
}
