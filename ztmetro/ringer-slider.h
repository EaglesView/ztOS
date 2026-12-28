/* A phone's switch for the ringer (the OnePlus alert slider): silent, vibrate
 * or ring, as Linux has it: an input device with ABS_SND_PROFILE, whose value
 * is the place it is in. Its last value can be asked for at any time, so one
 * moved while the phone was off is known too. Included by ztmetro.c, and tested
 * by tests/ringer-slider.c. */
#pragma once
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#ifndef ABS_SND_PROFILE
#define ABS_SND_PROFILE	0x22
#endif

enum ringer_pos { RINGER_NO_SLIDER = -1, RINGER_SILENT, RINGER_VIBRATE, RINGER_RING };

/* The device, or -1: most phones have none. */
static int ringer_slider_open(void) {
	for (int i = 0; i < 32; i++) {
		/* (asked of sysfs first: opening every input device takes long) */
		char path[80], caps[160] = "";
		snprintf(path, sizeof(path), "/sys/class/input/event%d/device/capabilities/abs", i);
		FILE *f = fopen(path, "re");
		if (!f) {
			continue;
		}
		bool any = fgets(caps, sizeof(caps), f) != NULL;
		fclose(f);
		if (!any || !strcmp(caps, "0\n")) {
			continue;
		}
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0) {
			continue;
		}
		unsigned char bits[ABS_CNT / 8 + 1] = { 0 };
		if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(bits)), bits) >= 0 &&
				(bits[ABS_SND_PROFILE / 8] >> (ABS_SND_PROFILE % 8) & 1)) {
			return fd;
		}
		close(fd);
	}
	return -1;
}

/* Where it is now; what it sent until here is read and done with. false: the
 * device is gone. */
static bool ringer_slider_read(int fd, int *pos) {
	struct input_event events[16];
	ssize_t n;
	while ((n = read(fd, events, sizeof(events))) > 0) {
	}
	if (n < 0 && errno != EAGAIN && errno != EINTR) {
		return false;
	}
	struct input_absinfo at;
	if (ioctl(fd, EVIOCGABS(ABS_SND_PROFILE), &at) < 0) {
		return false;
	}
	if (at.value >= RINGER_SILENT && at.value <= RINGER_RING) {
		*pos = at.value;
	}
	return true;
}

/* The ringer's level for a place of the slider. Off "ring" it is zero, and the
 * level it had waits in *kept; back there it returns. `moved`: just now, by
 * hand, and "ring" then rings, at `usual` if it had been turned all the way
 * down. */
static void ringer_apply(int pos, bool moved, int usual, int *level, int *kept) {
	if (pos == RINGER_SILENT || pos == RINGER_VIBRATE) {
		if (*level > 0) {
			*kept = *level;
			*level = 0;
		}
	} else if (pos == RINGER_RING) {
		if (*level == 0 && (*kept > 0 || moved)) {
			*level = *kept > 0 ? *kept : usual;
		}
		*kept = 0;
	}
}
