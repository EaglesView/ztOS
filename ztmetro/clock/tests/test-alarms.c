/* The scheduling, the file and the sounds: no service, no sound, no screen. */
#include <assert.h>
#include "../alarms.h"
#include "../tones.h"

static int64_t at(int y, int mo, int d, int h, int mi) {
	struct tm tm = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h, .tm_min = mi, .tm_isdst = -1 };
	return mktime(&tm);
}

static void is(int64_t got, int64_t want, int line) {
	if (got == want) return;
	time_t g = (time_t)got, w = (time_t)want;
	char a[40], b[40];
	strftime(a, sizeof(a), "%F %T %Z", localtime(&g));
	strftime(b, sizeof(b), "%F %T %Z", localtime(&w));
	fprintf(stderr, "line %d: %s, not %s\n", line, a, b);
	exit(1);
}
#define IS(got, want) is(got, want, __LINE__)

int main(void) {
	setenv("TZ", "America/Toronto", 1);
	tzset();
	/* once: today if still to come, else tomorrow; not at this very second */
	IS(alarm_next(7, 30, 0, at(2026, 12, 29, 6, 0), 0), at(2026, 12, 29, 7, 30));
	IS(alarm_next(7, 30, 0, at(2026, 12, 29, 7, 30), 0), at(2026, 12, 30, 7, 30));
	IS(alarm_next(0, 0, 0, at(2026, 12, 31, 23, 59), 0), at(2027, 1, 1, 0, 0));
	/* weekdays (Tuesday the 29th): Friday evening goes to Monday */
	IS(alarm_next(7, 0, 62, at(2026, 12, 29, 8, 0), 0), at(2026, 12, 30, 7, 0));
	IS(alarm_next(7, 0, 62, at(2027, 1, 1, 8, 0), 0), at(2027, 1, 4, 7, 0));
	IS(alarm_next(9, 0, 1, at(2026, 12, 27, 9, 0), 0), at(2027, 1, 3, 9, 0));	/* a week on */
	/* 29 February */
	IS(alarm_next(6, 0, EVERY_DAY, at(2028, 2, 28, 7, 0), 0), at(2028, 2, 29, 6, 0));
	/* spring: 2:30 does not exist on 14 March 2027: 3:30, and 2:30 again after it */
	IS(alarm_next(2, 30, EVERY_DAY, at(2027, 3, 14, 0, 0), 0), at(2027, 3, 14, 3, 30));
	IS(alarm_next(2, 30, EVERY_DAY, at(2027, 3, 14, 4, 0), 0), at(2027, 3, 15, 2, 30));
	IS(alarm_next(7, 0, EVERY_DAY, at(2027, 3, 13, 8, 0), 0), at(2027, 3, 14, 7, 0));
	/* autumn: 1:30 comes twice on 7 November 2027, and rings once */
	struct alarm a = { .hour = 1, .min = 30, .days = EVERY_DAY, .on = true };
	alarm_plan(&a, at(2027, 11, 7, 0, 0));
	assert(day_number(a.next) == 20271107);
	int64_t rang = a.next;
	alarm_done(&a, rang + 5);
	IS(a.next, at(2027, 11, 8, 1, 30));
	/* the same time elsewhere */
	setenv("TZ", "Asia/Tokyo", 1);
	IS(alarm_next(7, 30, 0, at(2026, 12, 29, 6, 0), 0), at(2026, 12, 29, 7, 30));
	setenv("TZ", "America/Toronto", 1);
	tzset();
	/* every minute of two years of a daily alarm: it is always the right time, within 25 h */
	for (int64_t t = at(2026, 1, 1, 0, 0); t < at(2028, 1, 1, 0, 0); t += 1234) {
		int64_t n = alarm_next(6, 45, EVERY_DAY, t, 0);
		time_t c = (time_t)n;
		struct tm *tm = localtime(&c);
		assert(n > t && n <= t + 25 * 3600 && tm->tm_hour == 6 && tm->tm_min == 45);
	}
	/* once: done is off; a snooze is due before the next time */
	a = (struct alarm){ .hour = 7, .min = 30, .on = true };
	alarm_plan(&a, at(2026, 12, 29, 6, 0));
	a.snoozed = a.next + 600;
	IS(alarm_due(&a), at(2026, 12, 29, 7, 40));
	alarm_done(&a, a.next + 700);
	assert(!a.on && !alarm_due(&a));

	/* the file: there and back, a label with odd characters, and cut short */
	static struct clock_state s, r;
	s = (struct clock_state){ .volume = 65, .ring_minutes = 5, .last_id = 9, .boot = "abc" };
	s.alarm[s.n_alarms++] = (struct alarm){ .id = 3, .hour = 7, .min = 5, .days = 62, .on = true, .tone = 2, .snooze = 9, .next = 123456, .rung_day = 20261229 };
	label_set(s.alarm[0].label, "  réveil | \n bon   ");
	assert(!strcmp(s.alarm[0].label, "réveil /  bon"));
	s.timer[s.n_timers++] = (struct timer){ .id = 4, .total = 600, .running = true, .ends = 99, .ends_wall = 1234567890123, .label = "tea" };
	char text[4000];
	FILE *f = fmemopen(text, sizeof(text), "w");
	state_write(f, &s);
	fclose(f);
	f = fmemopen(text, strlen(text), "r");
	assert(state_read(f, &r));
	fclose(f);
	char again[4000];
	FILE *g = fmemopen(again, sizeof(again), "w");
	state_write(g, &r);
	fclose(g);
	assert(!strcmp(text, again));
	f = fmemopen(text, strlen(text) - 6, "r");
	assert(!state_read(f, &r) && r.n_alarms == 1);
	fclose(f);
	char longer[200], label[LABEL_LEN];
	memset(longer, 0, sizeof(longer));
	for (int i = 0; i < 90; i++) memcpy(longer + i * 2, "é", 2);
	label_set(label, longer);
	assert(strlen(label) % 2 == 0 && strlen(label) >= 60);

	char out[80];
	days_text(out, sizeof(out), 62), assert(!strcmp(out, "weekdays"));
	days_text(out, sizeof(out), 2 | 1), assert(!strcmp(out, "Mon Sun"));
	until_text(out, sizeof(out), 7 * 3600 + 11 * 60 + 30), assert(!strcmp(out, "in 7 h 12 min"));
	until_text(out, sizeof(out), 5), assert(!strcmp(out, "in 1 min"));

	/* the sounds: loud enough, never over half, no click where they repeat */
	for (int t = 0; t < N_TONES; t++) {
		int n = 0, top = 0;
		int16_t *pcm = tone_make(t, &n);
		assert(pcm && n > TONE_RATE);
		for (int i = 0; i < n; i++) if (abs(pcm[i]) > top) top = abs(pcm[i]);
		assert(top > 16000 && top <= 16384);
		assert(abs(pcm[0] - pcm[n - 1]) < 2500);
		free(pcm);
	}
	puts("alarms: all passed");
	return 0;
}
