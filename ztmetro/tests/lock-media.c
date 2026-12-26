/* What is playing, on the lock screen: when it is there, and what a finger on
 * it does. A playerctl of the test's own writes down what it is told. */
#define main ztmetro_main
#include "../ztmetro.c"
#undef main
#include <assert.h>

static struct zt_server s;
static char dir[] = "/tmp/ztmetro-lock-media-XXXXXX", said[128];

/* the last thing playerctl was told, "" when nothing within the wait */
static const char *told(void) {
	char path[160];
	snprintf(path, sizeof(path), "%s/said", dir);
	said[0] = 0;
	for (int i = 0; i < 40 && !said[0]; i++) {
		usleep(5000);
		FILE *f = fopen(path, "r");
		if (f) {
			if (!fgets(said, sizeof(said), f)) said[0] = 0;
			fclose(f);
		}
	}
	unlink(path);
	return said;
}

/* a finger down on button k, moved by dy, and up */
static void finger(int k, double dy) {
	double x = s.lock_media_x + lock_media_button(&s, k, NULL), y = LOCK_MEDIA_Y + LOCK_MEDIA_H - 29;
	touch_begin(&s, 1, x, y, 1000);
	if (dy == 0) assert(s.lock_media_pressed == k);
	for (int i = 1; dy != 0 && i <= 4; i++) touch_update(&s, 1, x, y + dy * i / 4, 1000 + i * 20);
	touch_end(&s, 1, 1200, false);
	assert(s.lock_media_pressed == -1);
}

static void media(bool playing) {
	s.media = true;
	media_playing_set(&s, playing);
	draw_lock_media(&s);
}

int main(void) {
	assert(mkdtemp(dir));
	char path[4200];
	snprintf(path, sizeof(path), "%s/playerctl", dir);
	FILE *f = fopen(path, "w");
	assert(f);
	fprintf(f, "#!/bin/sh\necho \"$*\" > %s/new && mv %s/new %s/said\n", dir, dir, dir);
	fclose(f);
	chmod(path, 0755);
	snprintf(path, sizeof(path), "%s:%s", dir, getenv("PATH"));
	setenv("PATH", path, 1);
	signal(SIGCHLD, SIG_IGN);

	s.wl_display = wl_display_create();
	s.loop = wl_display_get_event_loop(s.wl_display);
	s.long_press_timer = wl_event_loop_add_timer(s.loop, volume_hide, &s);
	s.pc_tick_timer = wl_event_loop_add_timer(s.loop, volume_hide, &s);
	s.width = 360, s.height = 740, s.scale = 1;
	s.locked = s.screen_on = s.lock_enabled = true;
	s.keyring_tried = true;	/* (unlocking opens no keyring here) */
	s.lock_media_pressed = -1;
	s.volume_y = -(VOLUME_H + MEDIA_H + OUTPUT_H);
	s.lock_media_x = 12;
	snprintf(s.media_player, sizeof(s.media_player), "ztmusic");

	/* switched off, which is how it ships: never there, whatever plays */
	media(true);
	assert(!s.lock_media_on && lock_media_at(&s, 200, LOCK_MEDIA_Y + LOCK_MEDIA_H - 29) == -1);
	s.features[FEATURE_LOCK_MEDIA] = true;
	draw_lock_media(&s);
	assert(s.lock_media_on);
	s.media = s.media_playing = false;

	/* nothing playing, or a player found paused: not there, nothing to touch */
	draw_lock_media(&s);
	assert(!s.lock_media_on && lock_media_at(&s, 200, LOCK_MEDIA_Y + LOCK_MEDIA_H - 29) == -1);
	media(false);
	assert(!s.lock_media_on);

	/* playing: each button tells the player that is shown */
	media(true);
	assert(s.lock_media_on);
	finger(0, 0);
	assert(!strcmp(told(), "-p ztmusic previous\n"));
	finger(2, 0);
	assert(!strcmp(told(), "-p ztmusic next\n"));
	finger(1, 0);
	assert(!strcmp(told(), "-p ztmusic play-pause\n") && !s.media_playing);

	/* paused, it stays for a while, then goes */
	assert(s.lock_media_on);
	s.media_rest_ms = now_ms() - LOCK_MEDIA_REST - 1000;
	draw_lock_media(&s);
	assert(!s.lock_media_on);
	media(true);
	assert(s.lock_media_on && !s.media_rest_ms);

	/* a swipe that starts on a button is a swipe: no command, and it unlocks */
	finger(1, -60);
	assert(s.locked && !told()[0]);
	finger(1, -400);
	assert(!s.locked && !told()[0]);

	/* under the passcode's pad, the volume's banner or an unlocked screen: no buttons */
	double x = s.lock_media_x + lock_media_button(&s, 1, NULL), y = LOCK_MEDIA_Y + LOCK_MEDIA_H - 29;
	s.locked = true, s.lock_y = 0;
	assert(lock_media_at(&s, x, y) == 1);
	s.pc_pad = true;
	assert(lock_media_at(&s, x, y) == -1);
	s.pc_pad = false, s.volume_y = 0;
	assert(lock_media_at(&s, x, y) == -1);
	s.volume_y = -(VOLUME_H + MEDIA_H + OUTPUT_H);

	/* the player is gone */
	s.media = false;
	draw_lock_media(&s);
	assert(!s.lock_media_on && lock_media_at(&s, x, y) == -1);

	snprintf(path, sizeof(path), "%s/playerctl", dir);
	unlink(path);
	rmdir(dir);
	puts("PASS: the lock screen's player: when it shows, its buttons, swipes from them, what covers it");
	return 0;
}
