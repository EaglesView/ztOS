/* The ringer's level as the alert slider moves: ringer-slider.h */
#include <assert.h>
#include "../ringer-slider.h"

int main(void) {
	int level = 24, kept = 0;
	ringer_apply(RINGER_VIBRATE, true, 21, &level, &kept);
	assert(level == 0 && kept == 24);
	ringer_apply(RINGER_SILENT, true, 21, &level, &kept);	/* through the middle */
	assert(level == 0 && kept == 24);
	ringer_apply(RINGER_RING, true, 21, &level, &kept);
	assert(level == 24 && kept == 0);

	/* Settings gives it a level while the slider is off "ring": for later */
	level = 0, kept = 24;
	level = 10;
	ringer_apply(RINGER_VIBRATE, false, 21, &level, &kept);
	assert(level == 0 && kept == 10);

	/* moved back to "ring" while the phone was off */
	ringer_apply(RINGER_RING, false, 21, &level, &kept);
	assert(level == 10 && kept == 0);

	/* turned down to nothing by the keys: it stays there, until the slider
	 * is moved to "ring" */
	level = 0;
	ringer_apply(RINGER_RING, false, 21, &level, &kept);
	assert(level == 0);
	ringer_apply(RINGER_VIBRATE, true, 21, &level, &kept);
	ringer_apply(RINGER_RING, true, 21, &level, &kept);
	assert(level == 21);

	/* no slider: never touched */
	level = 7, kept = 0;
	ringer_apply(RINGER_NO_SLIDER, false, 21, &level, &kept);
	assert(level == 7 && kept == 0);
	int fd = ringer_slider_open();	/* (whatever this machine has) */
	if (fd >= 0) {
		close(fd);
	}
	int pos = 5;
	assert(!ringer_slider_read(-1, &pos) && pos == 5);
	puts("PASS: silent and vibrate put the ringer's level away, ring brings it back");
	return 0;
}
