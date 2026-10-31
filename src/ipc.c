#define _GNU_SOURCE
#include "oxwc.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <wayland-server-core.h>

static void ipc_client_close(oxwc_ipc_client *client) {
	oxwc_server *server = client->server;
	for (int i = 0; i < server->ipc_client_count; i++) {
		if (server->ipc_clients[i] != client) continue;
		memmove(&server->ipc_clients[i], &server->ipc_clients[i + 1],
		        (server->ipc_client_count - i - 1) * sizeof(oxwc_ipc_client *));
		server->ipc_client_count--;
		break;
	}
	if (client->source) wl_event_source_remove(client->source);
	close(client->fd);
	free(client);
}

static int ipc_accept(int fd, uint32_t mask, void *data) {
	oxwc_server *server = data;

	int client_fd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (client_fd < 0) return 0;

	oxwc_ipc_client *client = calloc(1, sizeof(oxwc_ipc_client));
	if (!client) {
		close(client_fd);
		return 0;
	}
	client->server = server;
	client->fd = client_fd;

	struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
	server->ipc_clients[server->ipc_client_count++] = client;
	return 0;
}

bool ipc_init(oxwc_server *server) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	if (!runtime) runtime = "/tmp";
	const char *socket_name = owl_display_get_socket(server->display);
	if (!socket_name) socket_name = "wayland-0";

	if (asprintf(&server->ipc_path, "%s/oxwc-%s.sock", runtime, socket_name) < 0) {
		server->ipc_path = NULL;
		return false;
	}

	server->ipc_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (server->ipc_fd < 0) {
		fprintf(stderr, "oxwc: ipc socket failed: %s\n", strerror(errno));
		return false;
	}

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", server->ipc_path);
	unlink(server->ipc_path);

	if (bind(server->ipc_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
	    listen(server->ipc_fd, 8) < 0) {
		fprintf(stderr, "oxwc: ipc bind failed: %s\n", strerror(errno));
		close(server->ipc_fd);
		server->ipc_fd = -1;
		return false;
	}

	struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
	server->ipc_source = wl_event_loop_add_fd(loop, server->ipc_fd, WL_EVENT_READABLE, ipc_accept, server);
	setenv("OXWC_SOCKET", server->ipc_path, 1);
	return true;
}

void ipc_cleanup(oxwc_server *server) {
	while (server->ipc_client_count > 0) {
		ipc_client_close(server->ipc_clients[0]);
	}
	if (server->ipc_source) {
		wl_event_source_remove(server->ipc_source);
		server->ipc_source = NULL;
	}
	if (server->ipc_fd >= 0) {
		close(server->ipc_fd);
		server->ipc_fd = -1;
	}
	if (server->ipc_path) {
		unlink(server->ipc_path);
		free(server->ipc_path);
		server->ipc_path = NULL;
	}
}
