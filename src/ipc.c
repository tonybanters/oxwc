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

static bool ipc_send(oxwc_ipc_client *client, const char *line) {
	size_t len = strlen(line);
	char *msg = malloc(len + 2);
	if (!msg) return false;
	memcpy(msg, line, len);
	msg[len] = '\n';
	msg[len + 1] = '\0';

	size_t off = 0;
	while (off < len + 1) {
		ssize_t n = send(client->fd, msg + off, len + 1 - off, MSG_NOSIGNAL);
		if (n < 0) {
			if (errno == EINTR) continue;
			free(msg);
			return false;
		}
		off += (size_t)n;
	}
	free(msg);
	return true;
}

static void ipc_send_windows(oxwc_ipc_client *client) {
	oxwc_server *server = client->server;
	for (oxwc_toplevel *t = server->toplevels; t; t = t->next) {
		char line[768];
		snprintf(line, sizeof(line), "window\t%s\t%s",
		         t->window->app_id ? t->window->app_id : "",
		         t->window->title ? t->window->title : "");
		ipc_send(client, line);
	}
	ipc_send(client, "end");
}

static void ipc_send_keybinds(oxwc_ipc_client *client) {
	oxwc_server *server = client->server;
	for (int i = 0; i < server->config.keybind_count; i++) {
		oxwc_keybind *kb = &server->config.keybinds[i];
		char keys[256] = "";
		for (int k = 0; k < kb->key_count; k++) {
			char name[64];
			xkb_keysym_get_name(kb->keys[k].key, name, sizeof(name));
			char part[128];
			snprintf(part, sizeof(part), "%s%s%s%s%s%s",
			         k > 0 ? " " : "",
			         (kb->keys[k].mods & OWL_MOD_SUPER) ? "super+" : "",
			         (kb->keys[k].mods & OWL_MOD_ALT) ? "alt+" : "",
			         (kb->keys[k].mods & OWL_MOD_CTRL) ? "ctrl+" : "",
			         (kb->keys[k].mods & OWL_MOD_SHIFT) ? "shift+" : "",
			         name);
			strncat(keys, part, sizeof(keys) - strlen(keys) - 1);
		}

		char arg[256] = "";
		if (kb->action == ACTION_SPAWN && kb->arg.cmd) {
			snprintf(arg, sizeof(arg), "%s", kb->arg.cmd);
		} else if (kb->action == ACTION_SET_LAYOUT) {
			snprintf(arg, sizeof(arg), "%s", config_layout_name((oxwc_layout)kb->arg.i));
		} else if (kb->arg.i != 0) {
			snprintf(arg, sizeof(arg), "%d", kb->arg.i);
		}

		char line[768];
		snprintf(line, sizeof(line), "bind\t%s\t%s\t%s\t%s", keys,
		         config_action_name(kb->action), arg, kb->description ? kb->description : "");
		ipc_send(client, line);
	}
	ipc_send(client, "end");
}

static void ipc_send_bar(oxwc_ipc_client *client) {
	oxwc_bar_config *bar = &client->server->config.bar;
	char line[2048];
	snprintf(line, sizeof(line), "bar\tfont\t%s", bar->font ? bar->font : "");
	ipc_send(client, line);
	snprintf(line, sizeof(line), "bar\tposition\t%s", bar->position_bottom ? "bottom" : "top");
	ipc_send(client, line);
	snprintf(line, sizeof(line), "bar\theight\t%d", bar->height);
	ipc_send(client, line);
	snprintf(line, sizeof(line), "bar\thide_vacant\t%d", bar->hide_vacant_tags ? 1 : 0);
	ipc_send(client, line);

	const struct { const char *name; oxwc_bar_scheme *scheme; } schemes[] = {
		{"normal", &bar->scheme_normal},
		{"selected", &bar->scheme_selected},
		{"occupied", &bar->scheme_occupied},
		{"urgent", &bar->scheme_urgent},
	};
	for (size_t i = 0; i < sizeof(schemes)/sizeof(schemes[0]); i++) {
		oxwc_bar_scheme *s = schemes[i].scheme;
		snprintf(line, sizeof(line), "bar\tscheme\t%s\t%s\t%s\t%s", schemes[i].name,
		         s->fg ? s->fg : "", s->bg ? s->bg : "", s->underline ? s->underline : "");
		ipc_send(client, line);
	}

	for (int i = 0; i < bar->block_count; i++) {
		oxwc_bar_block *b = &bar->blocks[i];
		snprintf(line, sizeof(line), "bar\tblock\t%s\t%s\t%s\t%d\t%s\t%d\t%s\t%s\t%s\t%s\t%s",
		         b->type ? b->type : "", b->format ? b->format : "", b->arg ? b->arg : "",
		         b->interval, b->color ? b->color : "", b->underline ? 1 : 0,
		         b->charging ? b->charging : "", b->discharging ? b->discharging : "",
		         b->full ? b->full : "", b->battery_name ? b->battery_name : "",
		         b->click ? b->click : "");
		ipc_send(client, line);
	}
	ipc_send(client, "end");
}

/**
 * returns true to keep the connection open
 */
static bool ipc_handle_line(oxwc_ipc_client *client, char *line) {
	oxwc_server *server = client->server;

	char *saveptr = NULL;
	char *cmd = strtok_r(line, " \t", &saveptr);
	if (!cmd) return true;

	if (strcmp(cmd, "subscribe") == 0) {
		client->subscribed = true;
		ipc_send(client, "ok");
		oxwc_layout l = server_current_layout(server);
		char buf[256];
		snprintf(buf, sizeof(buf), "layout %s %s", config_layout_name(l),
		         server->config.layout_symbols[l] ? server->config.layout_symbols[l] : "");
		ipc_send(client, buf);
		server_broadcast_outputs(server, true);
		return true;
	}

	if (strcmp(cmd, "layout") == 0) {
		oxwc_layout l = server_current_layout(server);
		char buf[256];
		snprintf(buf, sizeof(buf), "layout %s %s", config_layout_name(l),
		         server->config.layout_symbols[l] ? server->config.layout_symbols[l] : "");
		ipc_send(client, buf);
		return client->subscribed;
	}

	if (strcmp(cmd, "outputs") == 0) {
		server_broadcast_outputs(server, true);
		return client->subscribed;
	}

	if (strcmp(cmd, "windows") == 0) {
		ipc_send_windows(client);
		return client->subscribed;
	}

	if (strcmp(cmd, "keybinds") == 0) {
		ipc_send_keybinds(client);
		return client->subscribed;
	}

	if (strcmp(cmd, "bar") == 0) {
		ipc_send_bar(client);
		return client->subscribed;
	}

	if (strcmp(cmd, "reload") == 0) {
		bool ok = config_reload(server);
		if (ok) server_apply_config(server);
		ipc_send(client, ok ? "ok" : "error config failed to load");
		return client->subscribed;
	}

	if (strcmp(cmd, "dispatch") == 0) {
		char *action_name = strtok_r(NULL, " \t", &saveptr);
		char *rest = strtok_r(NULL, "", &saveptr);
		oxwc_action action = config_action_from_name(action_name);
		if (action == ACTION_NONE) {
			ipc_send(client, "error unknown action");
			return client->subscribed;
		}
		int32_t int_arg = 0;
		if (rest) {
			char *end = NULL;
			long v = strtol(rest, &end, 10);
			if (end && *end == '\0') int_arg = (int32_t)v;
		}
		bool ok = server_dispatch(server, action, int_arg, rest);
		ipc_send(client, ok ? "ok" : "error dispatch failed");
		return client->subscribed;
	}

	ipc_send(client, "error unknown command");
	return client->subscribed;
}

static int ipc_client_readable(int fd, uint32_t mask, void *data) {
	oxwc_ipc_client *client = data;

	if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) {
		ipc_client_close(client);
		return 0;
	}

	ssize_t n = recv(client->fd, client->buf + client->buf_len,
	                 sizeof(client->buf) - client->buf_len - 1, 0);
	if (n <= 0) {
		if (n < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
		ipc_client_close(client);
		return 0;
	}
	client->buf_len += (size_t)n;
	client->buf[client->buf_len] = '\0';

	char *start = client->buf;
	char *nl;
	while ((nl = strchr(start, '\n')) != NULL) {
		*nl = '\0';
		if (!ipc_handle_line(client, start)) {
			ipc_client_close(client);
			return 0;
		}
		start = nl + 1;
	}

	size_t remaining = client->buf_len - (size_t)(start - client->buf);
	memmove(client->buf, start, remaining);
	client->buf_len = remaining;
	if (client->buf_len >= sizeof(client->buf) - 1) {
		ipc_client_close(client);
	}
	return 0;
}

static int ipc_accept(int fd, uint32_t mask, void *data) {
	oxwc_server *server = data;

	int client_fd = accept4(fd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
	if (client_fd < 0) return 0;

	if (server->ipc_client_count >= OXWC_MAX_IPC_CLIENTS) {
		close(client_fd);
		return 0;
	}

	oxwc_ipc_client *client = calloc(1, sizeof(oxwc_ipc_client));
	if (!client) {
		close(client_fd);
		return 0;
	}
	client->server = server;
	client->fd = client_fd;

	struct wl_event_loop *loop = owl_display_get_event_loop(server->display);
	client->source = wl_event_loop_add_fd(loop, client_fd, WL_EVENT_READABLE, ipc_client_readable, client);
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

void ipc_broadcast(oxwc_server *server, const char *fmt, ...) {
	if (!server || server->ipc_client_count == 0) return;

	char line[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);

	for (int i = 0; i < server->ipc_client_count;) {
		oxwc_ipc_client *client = server->ipc_clients[i];
		if (!client->subscribed) {
			i++;
			continue;
		}
		if (!ipc_send(client, line)) {
			ipc_client_close(client);
			continue;
		}
		i++;
	}
}
