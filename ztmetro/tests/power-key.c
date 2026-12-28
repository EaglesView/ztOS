/* The power key: a short press sleeps on release, a hold opens the power menu
 * and leaves the screen on; a stray release or a late timer does nothing. */
#define main ztmetro_main
#include "../ztmetro.c"
#undef main
#include <assert.h>

static void key(struct zt_keyboard *k, bool down) {
	struct wlr_keyboard_key_event e = { .keycode = KEY_POWER,
		.state = down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED };
	keyboard_handle_key(&k->key, &e);
}

int main(void) {
	static struct zt_server s;
	s.wl_display = wl_display_create();
	s.loop = wl_display_get_event_loop(s.wl_display);
	s.power_hold_timer = wl_event_loop_add_timer(s.loop, power_hold_fired, &s);
	struct zt_keyboard k = { .server = &s };
	/* switched off, as it ships: the key never waits for a hold */
	key(&k, false);
	assert(!s.power_down);
	s.features[FEATURE_POWER_MENU] = true;
	s.screen_on = true;
	key(&k, true);
	assert(s.power_down && s.screen_on && !s.power_menu_shown);
	/* held: the timer fires, and the release does not sleep the screen */
	s.power_menu_shown = true;
	key(&k, false);
	assert(!s.power_down && s.screen_on);
	/* a release with no press of its own does nothing */
	key(&k, false);
	assert(s.screen_on);
	/* the hold timer after the key came up opens nothing */
	s.power_menu_shown = false;
	power_hold_fired(&s);
	assert(!s.power_menu_shown);
	puts("PASS: power key press, hold, stray release and late timer");
	return 0;
}
