/* Who may be heard: what ztnotifyd tells the players as they start, as a call
 * comes and goes, and as the headphones go. No bus: what it says is written down. */
#define _GNU_SOURCE
#include <stdio.h>
#include <string.h>
static char said[400];
static void note(const char *name, const char *verb) {
	size_t n = strlen(said);
	snprintf(said + n, sizeof(said) - n, "%s %s;", name, verb);
}
#define PLAYER_TELL note
#define main ztnotifyd_main
#include "../ztnotifyd.c"
#undef main
#include <assert.h>

/* one look at the players: "a+" plays, "a-" does not, and the rest are gone */
static void look(const char *players) {
	char all[100], *save = NULL;
	snprintf(all, sizeof(all), "%s", players);
	heard_begin();
	for (char *p = strtok_r(all, " ", &save); p; p = strtok_r(NULL, " ", &save)) {
		size_t n = strlen(p) - 1;
		bool playing = p[n] == '+';
		p[n] = 0;
		heard_player(p, playing);
	}
	heard_end();
}

static void expect(const char *what) {
	if (strcmp(said, what)) fprintf(stderr, "said \"%s\", not \"%s\"\n", said, what);
	assert(!strcmp(said, what));
	said[0] = 0;
}

static void afresh(bool on) {
	n_heard = 0, heard_before = in_call = false;
	features[FEATURE_AUDIO_FOCUS] = on;
}

int main(void) {
	/* off, as it ships: nobody is told anything */
	afresh(false);
	look("a+"); look("a+ b+"); audio_call(true); audio_call(false); audio_output_lost();
	expect("");

	/* the one that starts is heard; what played already when we came is left alone */
	afresh(true);
	look("a+ b+"); expect("");
	look("a- b+"); look("a+ b+"); expect("b Pause;");
	look("a+ b-"); look("a+ b-"); expect("");
	look("a+ b- c+"); expect("a Pause;");	/* a new program */

	/* a call: what played waits and goes on; what was paused stays paused */
	afresh(true);
	look("a+ b-"); audio_call(true); expect("a Pause;");
	audio_call(true); expect("");
	look("a+ b-");				/* (it has not got round to it yet) */
	look("a- b-"); audio_call(false); expect("a Play;");
	look("a+ b-"); audio_call(false); expect("");

	/* started and stopped by hand during the call: its end changes nothing */
	audio_call(true); expect("a Pause;");
	look("a- b-"); look("a+ b-"); look("a- b-");
	audio_call(false); expect("");

	/* the player is closed during the call */
	look("a+"); audio_call(true); expect("a Pause;");
	look(""); audio_call(false); expect("");

	/* switched off during the call: what was held is still let go */
	afresh(true);
	look("a+"); audio_call(true); look("a-"); expect("a Pause;");
	features[FEATURE_AUDIO_FOCUS] = false;
	audio_call(false); expect("a Play;");

	/* the headphones go: silence, and no music from the speaker after a call */
	afresh(true);
	look("a+ b-"); audio_output_lost(); expect("a Pause;");
	look("a+ b-"); audio_call(true); look("a- b-"); expect("a Pause;");
	audio_output_lost(); audio_call(false); expect("");

	puts("PASS: one player at a time, calls, headphones gone");
	return 0;
}
