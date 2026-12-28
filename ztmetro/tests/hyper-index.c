/* What apps give Hyperscan to find: hyper-index.h */
#define _GNU_SOURCE
#include <assert.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../hyper-index.h"

static void put(const char *dir, const char *name, const char *text) {
	char path[256];
	snprintf(path, sizeof(path), "%s/%s", dir, name);
	FILE *f = fopen(path, "w");
	assert(f && fputs(text, f) >= 0 && fclose(f) == 0);
}

int main(void) {
	char dir[] = "/tmp/ztos-hyper-XXXXXX";
	struct hx x = { 0 };
	assert(mkdtemp(dir));
	hx_read(&x, "/nowhere/at/all");
	assert(x.n == 0 && !hx_has(&x, "/m/a.opus"));

	char big[4000] = "song\tsong:9\t", *at = big + strlen(big);
	for (int i = 0; i < 200; i++) at += sprintf(at, "\xc3\xa9");
	strcpy(at, "\tx\ty\n");
	char text[8000];
	snprintf(text, sizeof(text), "%s%s",
		"artist\tartist:1\tGorillaz\tartist\tgorillaz\n"
		"album\talbum:2\tDemon Days\tGorillaz\tdemon days gorillaz\t\n"
		"song\tsong:3\tFeel Good Inc\tGorillaz\tfeel good inc gorillaz demon days\t/m/a.opus\n"
		"song\tsong:4\t\xc3\x89t\xc3\xa9\tKarkwa\tete karkwa\t/m/b.opus\n"
		"song\tsong:5;reboot\tEvil\tx\tevil\t/m/c.opus\n"	/* not in a command line */
		"song\t\tNo id\tx\tno id\n"
		"song\n"
		"\n"
		"film\tfilm:1\tNot music\tx\tnot music\n", big);
	put(dir, "com.ztmusic.app", text);
	put(dir, "com.ztmusic.app.new", "artist\tartist:7\tHalf written\tx\ty\n");
	put(dir, "bad name;x", "artist\tartist:7\tNo\tx\ty\n");
	hx_read(&x, dir);
	assert(x.n == 5);
	assert(x.rows[0].kind == HX_ARTIST && !strcmp(x.rows[0].arg, "artist:1") && !strcmp(x.rows[0].app, "com.ztmusic.app"));
	assert(x.rows[2].kind == HX_SONG && !strcmp(x.rows[2].sub, "Gorillaz"));
	assert(strlen(x.rows[4].title) == 94);		/* whole letters: 47 of two bytes */
	assert(hx_has(&x, "/m/a.opus") && hx_has(&x, "/m/b.opus") && !hx_has(&x, "/m/c.opus"));

	assert(hx_score(&x.rows[2], "feel", 300) == 300);
	assert(hx_score(&x.rows[2], "gorillaz", 0) == 60);
	assert(hx_score(&x.rows[2], "gorillaz good", 0) == 60);
	assert(hx_score(&x.rows[2], "gorillaz clint", 0) == 0);
	assert(hx_score(&x.rows[3], "ete", 0) == 300);	/* typed without the accents */
	assert(hx_score(&x.rows[3], "zzz", 0) == 0);

	hx_read(&x, dir);				/* again: nothing kept twice */
	assert(x.n == 5);
	hx_free(&x);
	char cmd[300];
	snprintf(cmd, sizeof(cmd), "rm -r %s", dir);
	assert(system(cmd) == 0);
	puts("PASS: artists, albums and songs are found; half-written, odd and unsafe lines are not");
	return 0;
}
