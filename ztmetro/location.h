/* Account preference shared with org.ztos.Location1 and ztos.location.
 * This switch only grants network positioning. GNSS has its own controls. */
#pragma once
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static bool wifi_location_available(void) {
	return access("/usr/share/dbus-1/services/org.ztos.Location1.service", R_OK) == 0;
}

static bool wifi_location_path(char *path) {
	const char *home = getenv("HOME");
	if (!home || home[0] != '/') return false;
	int n = snprintf(path, PATH_MAX, "%s/.config/ztmetro/network-location", home);
	return n > 0 && n < PATH_MAX;
}

static bool wifi_location_enabled(void) {
	char path[PATH_MAX], buf[2];
	if (!wifi_location_path(path)) return false;
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) return false;
	struct stat st;
	bool on = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == getuid() &&
		(st.st_mode & 07777) == 0600 && st.st_size == 2 && read(fd, buf, 2) == 2 &&
		buf[0] == '1' && buf[1] == '\n';
	close(fd);
	return on;
}

static bool wifi_location_set(bool enable) {
	char path[PATH_MAX];
	if (!wifi_location_path(path)) return false;
	if (!enable) return unlink(path) == 0;
	if (wifi_location_enabled()) return true;
	/* The shell already keeps config and tiles in this directory. */
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) return false;
	bool ok = write(fd, "1\n", 2) == 2;
	if (close(fd) || !ok) {
		unlink(path);
		return false;
	}
	return wifi_location_enabled();
}
