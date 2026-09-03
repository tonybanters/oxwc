#include "oxwc.h"
#include <getopt.h>
#include <stdio.h>

int main(int argc, char *argv[]) {
	char *startup_cmd = NULL;
	char *config_path = NULL;

	int c;
	while ((c = getopt(argc, argv, "s:c:h")) != -1) {
		switch (c) {
		case 's':
			startup_cmd = optarg;
			break;
		case 'c':
			config_path = optarg;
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

	oxwc_server server = {0};
	if (!server_init(&server, config_path)) {
		return 1;
	}

	server_run(&server, startup_cmd);
	server_cleanup(&server);
	return 0;
}
