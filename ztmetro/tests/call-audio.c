/* What the shell tells ztnotifyd of a call: once as it rings or is dialled, and
 * once when it is over. A ztnotifyd of the test's own writes down what it hears. */
#define main ztmetro_main
#include "../ztmetro.c"
#undef main
#include <assert.h>

static struct zt_server s;
static char dir[] = "/tmp/ztmetro-call-audio-XXXXXX";

static void expect(const char *what) {
	char path[160], said[80] = "";
	snprintf(path, sizeof(path), "%s/said", dir);
	for (int i = 0; i < (what[0] ? 400 : 20) && !said[0]; i++) {
		usleep(5000);
		FILE *f = fopen(path, "r");
		if (f) {
			if (!fgets(said, sizeof(said), f)) said[0] = 0;
			fclose(f);
		}
	}
	unlink(path);
	if (strcmp(said, what)) fprintf(stderr, "told \"%s\", not \"%s\"\n", said, what);
	assert(!strcmp(said, what));
}

static void phone(bool incoming, bool up) {
	s.call_incoming = incoming, s.call_modem = up;
	call_update(&s, true);
}

int main(void) {
	assert(mkdtemp(dir));
	char path[4200];
	snprintf(path, sizeof(path), "%s/ztnotifyd", dir);
	FILE *f = fopen(path, "w");
	assert(f);
	fprintf(f, "#!/bin/sh\necho \"$*\" > %s/new && mv %s/new %s/said\n", dir, dir, dir);
	fclose(f);
	chmod(path, 0755);
	snprintf(path, sizeof(path), "%s:%s", dir, getenv("PATH"));
	setenv("PATH", path, 1);
	signal(SIGCHLD, SIG_IGN);

	phone(true, false), phone(false, true), phone(false, false);
	expect("");	/* off, as it ships */

	s.features[FEATURE_AUDIO_FOCUS] = true;
	phone(false, false); expect("");
	phone(true, false); expect("--audio call\n");
	phone(false, true); expect("");		/* answered: the same call */
	phone(false, true); expect("");
	phone(false, false); expect("--audio call-over\n");
	phone(true, false); expect("--audio call\n");
	s.features[FEATURE_AUDIO_FOCUS] = false;	/* switched off as it rings */
	phone(true, false); expect("");
	phone(false, false); expect("--audio call-over\n");	/* not answered */

	snprintf(path, sizeof(path), "%s/ztnotifyd", dir);
	unlink(path);
	rmdir(dir);
	puts("PASS: ztnotifyd hears of each call once, and of its end");
	return 0;
}
