// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * One Superscan on one set of data. A link opened from elsewhere (Hyperscan, an
 * app, xdg-open) starts `superscan URL`; if Superscan is open already, that
 * second one hands it the address and goes. The address is one datagram on
 * $XDG_RUNTIME_DIR/superscan.sock, so it waits there if the one that is open is
 * paused in the background.
 */
#ifndef ZTBROWSER_HANDOVER_H
#define ZTBROWSER_HANDOVER_H

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define HANDOVER_URL	1024

static bool handover_path(struct sockaddr_un *to) {
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	memset(to, 0, sizeof(*to));
	to->sun_family = AF_UNIX;
	int n = runtime && *runtime ? snprintf(to->sun_path, sizeof(to->sun_path), "%s/superscan.sock", runtime) : -1;
	return n > 0 && (size_t)n < sizeof(to->sun_path);
}

/* Give `url` to the Superscan that is open. false: there is none. */
static bool handover_send(const char *url) {
	struct sockaddr_un to;
	if (!handover_path(&to)) {
		return false;
	}
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		return false;
	}
	size_t len = strlen(url);
	bool sent = sendto(fd, url, len, 0, (struct sockaddr *)&to, sizeof(to)) == (ssize_t)len;
	close(fd);
	return sent;
}

/* Take the addresses from now on: the socket to watch, -1 if another Superscan
 * takes them (or there is no runtime directory). */
static int handover_listen(void) {
	struct sockaddr_un at;
	if (!handover_path(&at)) {
		return -1;
	}
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		return -1;
	}
	if (connect(fd, (struct sockaddr *)&at, sizeof(at)) == 0) {
		close(fd);
		return -1;
	}
	unlink(at.sun_path);	/* left by one that crashed */
	if (bind(fd, (struct sockaddr *)&at, sizeof(at)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

/* The next address waiting; false: no more. */
static bool handover_next(int fd, char url[HANDOVER_URL]) {
	ssize_t n = recv(fd, url, HANDOVER_URL - 1, 0);
	if (n <= 0) {
		return false;
	}
	url[n] = 0;
	return true;
}

static void handover_end(int fd) {
	struct sockaddr_un at;
	if (fd >= 0) {
		if (handover_path(&at)) {
			unlink(at.sun_path);
		}
		close(fd);
	}
}

#endif
