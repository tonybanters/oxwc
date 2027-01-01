#include "oxwc.h"
#include <getopt.h>
#include <stdio.h>

int main(int argc, char *argv[]) {
	char *startup_cmd = NULL;
	char *config_path = NULL;

	bool should_gen_config = false;

	int c;
	while ((c = getopt(argc, argv, "s:c:gh")) != -1) {
		switch (c) {
		case 's':
			startup_cmd = optarg;
			break;
		case 'c':
			config_path = optarg;
			break;
		case 'g':
			should_gen_config = true;
			break;
		default:
			printf("Usage: %s [-s startup command] [-c config.lua]\n", argv[0]);
			return 0;
		}
	}
	if (optind < argc) {
		printf("Usage: %s [-s startup command] [-c config.lua]\n", argv[0]);
		return 0;
	}

	config_path = resolve_config_path(config_path);

	if (should_gen_config) {
		gen_config(config_path);
		return 0;
	}

	oxwc_server server = {0};
	if (!server_init(&server, config_path)) {
		return 1;
	}

	server_run(&server, startup_cmd);
	server_cleanup(&server);
	return 0;
}
