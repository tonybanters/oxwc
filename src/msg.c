#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>

static int connect_socket(void) {
	const char *path = getenv("OXWC_SOCKET");
	char buf[108];
	if (!path) {
		const char *runtime = getenv("XDG_RUNTIME_DIR");
		const char *display = getenv("WAYLAND_DISPLAY");
		if (!runtime || !display) {
			fprintf(stderr, "oxwc-msg: OXWC_SOCKET is not set\n");
			return -1;
		}
		snprintf(buf, sizeof(buf), "%s/oxwc-%s.sock", runtime, display);
		path = buf;
	}

	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	if (fd < 0) return -1;

	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
		fprintf(stderr, "oxwc-msg: cannot connect to %s: %s\n", path, strerror(errno));
		close(fd);
		return -1;
	}
	return fd;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: oxwc-msg <command> [args...]\n"
		                "commands: layout, windows, keybinds, reload, subscribe, dispatch <action> [arg]\n");
		return 1;
	}

	int fd = connect_socket();
	if (fd < 0) return 1;

	char line[1024] = "";
	for (int i = 1; i < argc; i++) {
		if (i > 1) strncat(line, " ", sizeof(line) - strlen(line) - 1);
		strncat(line, argv[i], sizeof(line) - strlen(line) - 1);
	}
	strncat(line, "\n", sizeof(line) - strlen(line) - 1);

	if (write(fd, line, strlen(line)) < 0) {
		close(fd);
		return 1;
	}

	char buf[4096];
	ssize_t n;
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		fwrite(buf, 1, (size_t)n, stdout);
		fflush(stdout);
	}
	close(fd);
	return 0;
}
