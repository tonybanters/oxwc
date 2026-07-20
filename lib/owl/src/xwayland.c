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
#include <wayland-server-core.h>

#define XWAYLAND_MAX_DISPLAY 32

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
	struct wl_event_source *sigchld_source;
	struct wl_list xwindows;
	bool ready;
};

static int handle_displayfd(int fd, uint32_t mask, void *data) {
	owl_xwayland *xwayland = data;

	char buffer[16];
	ssize_t bytes = read(fd, buffer, sizeof(buffer) - 1);
	if (bytes <= 0) {
		fprintf(stderr, "owl: xwayland failed to start\n");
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
	if (xwayland->displayfd_source) wl_event_source_remove(xwayland->displayfd_source);
	if (xwayland->sigchld_source) wl_event_source_remove(xwayland->sigchld_source);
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
