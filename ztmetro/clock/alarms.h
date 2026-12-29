// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Alarms and timers: what they are, when they are next due, and how they are
 * kept. Shared by the service (ztos-alarmd.c), the app (ztclock.c) and the
 * tests. The service alone writes them; the others ask it (alarm_ask).
 */
#ifndef ZT_ALARMS_H
#define ZT_ALARMS_H

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_ALARMS	64
#define MAX_TIMERS	16
#define LABEL_LEN	64
#define EVERY_DAY	127
#define LATE_S		600	/* this late (the phone was off) it still rings; later, it was missed */
#define TIMER_MAX_S	(100 * 3600 - 1)

static const char *const TONES[] = { "sunrise", "bell", "marimba", "classic", "pulse" };
#define N_TONES ((int)(sizeof(TONES) / sizeof(TONES[0])))

struct alarm {
	int id, hour, min;
	int days;		/* bit 0 is Sunday; 0: once */
	bool on, vibrate;
	int tone, snooze;	/* minutes */
	int64_t next;		/* when it is due (0: not set); passed and still here: not rung yet */
	int64_t snoozed;	/* and when again, after a snooze */
	int rung_day;		/* yyyymmdd it last rang on: once a day, whatever the clock does */
	int tries;		/* how often nobody answered it */
	char label[LABEL_LEN];
};

struct timer {
	int id;
	int total;		/* seconds */
	bool running;
	int64_t ends;		/* CLOCK_BOOTTIME, ms */
	int64_t ends_wall;	/* the same moment by the clock, for after a restart */
	int64_t left;		/* ms, while paused */
	char label[LABEL_LEN];
};

struct clock_state {
	struct alarm alarm[MAX_ALARMS];
	int n_alarms;
	struct timer timer[MAX_TIMERS];
	int n_timers;
	int volume;		/* percent; the alarms' own */
	int ring_minutes;	/* and then it snoozes by itself */
	bool louder;		/* starts soft */
	int last_id;
	char boot[40];		/* the boot the timers' `ends` belong to */
	/* what is ringing (not kept in the file) */
	char ring_kind;		/* 'a', 't' or 0 */
	int ring_id;
};

static inline int day_number(int64_t t) {
	time_t at = (time_t)t;
	struct tm tm;
	localtime_r(&at, &tm);
	return (tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}

/* The first time after `after` that it is hour:min on one of the days, not on
 * the day `not_on` (it rang then). A time that the clocks jump over in spring
 * is an hour later; one that comes twice in autumn counts once (not_on). */
static inline int64_t alarm_next(int hour, int min, int days, int64_t after, int not_on) {
	time_t from = (time_t)after;
	struct tm base;
	tzset();
	localtime_r(&from, &base);
	for (int d = 0; d <= 8; d++) {
		struct tm day = base;
		day.tm_mday += d;
		day.tm_hour = 12;
		day.tm_min = day.tm_sec = 0;
		day.tm_isdst = -1;
		mktime(&day);		/* (noon always exists: the day and its weekday) */
		if (days && !(days >> day.tm_wday & 1)) continue;
		int number = (day.tm_year + 1900) * 10000 + (day.tm_mon + 1) * 100 + day.tm_mday;
		if (number == not_on) continue;
		struct tm tm = day;
		tm.tm_hour = hour;
		tm.tm_min = min;
		tm.tm_isdst = -1;
		int64_t t = (int64_t)mktime(&tm);
		if (tm.tm_mday != day.tm_mday || tm.tm_hour * 60 + tm.tm_min < hour * 60 + min) t += 3600;
		if (t > after) return t;
	}
	return 0;
}

static inline void alarm_plan(struct alarm *a, int64_t now) {
	a->snoozed = 0;
	a->tries = 0;
	a->next = a->on ? alarm_next(a->hour, a->min, a->days, now, a->rung_day) : 0;
}

static inline int64_t alarm_due(const struct alarm *a) {
	return !a->on ? 0 : a->snoozed ? a->snoozed : a->next;
}

/* It has rung and been answered (or given up on): on to the next time. */
static inline void alarm_done(struct alarm *a, int64_t now) {
	if (a->next) a->rung_day = day_number(a->next);
	if (!a->days) {
		a->on = false;
		a->rung_day = 0;
	}
	alarm_plan(a, now);
}

/* A label: one line, whole characters. */
static inline void label_set(char *to, const char *from) {
	size_t n = 0;
	while (*from == ' ') from++;
	for (; *from && n < LABEL_LEN - 1; from++) {
		unsigned char c = (unsigned char)*from;
		if (c >= 32 && c != 127) to[n++] = (char)(c == '|' ? '/' : c);
	}
	if (*from) {		/* cut: not through a character */
		while (n && ((unsigned char)to[n - 1] & 0xc0) == 0x80) n--;
		if (n && ((unsigned char)to[n - 1] & 0x80)) n--;
	}
	while (n && to[n - 1] == ' ') n--;
	to[n] = 0;
}

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* The state as text: in the file, and as the service's answer to "state". */
static inline void state_write(FILE *f, const struct clock_state *s) {
	fprintf(f, "ztclock 1\nvolume %d\nringminutes %d\nlouder %d\nlast %d\nboot %s\n", s->volume, s->ring_minutes,
		s->louder, s->last_id, s->boot[0] ? s->boot : "-");
	for (int i = 0; i < s->n_alarms; i++) {
		const struct alarm *a = &s->alarm[i];
		fprintf(f, "alarm %d %d %d %d %d %d %d %d %lld %lld %d %d |%s\n", a->id, a->hour, a->min, a->days, a->on,
			a->vibrate, a->tone, a->snooze, (long long)a->next, (long long)a->snoozed, a->rung_day, a->tries, a->label);
	}
	for (int i = 0; i < s->n_timers; i++) {
		const struct timer *t = &s->timer[i];
		fprintf(f, "timer %d %d %d %lld %lld %lld |%s\n", t->id, t->total, t->running, (long long)t->ends,
			(long long)t->ends_wall, (long long)t->left, t->label);
	}
	if (s->ring_kind) fprintf(f, "ring %c %d\n", s->ring_kind, s->ring_id);
	fprintf(f, "end\n");
}

/* Returns false if it is not a whole state (a file cut short). */
static inline bool state_read(FILE *f, struct clock_state *s) {
	char line[512];
	bool head = false, end = false;
	memset(s, 0, sizeof(*s));
	s->volume = 80;
	s->ring_minutes = 10;
	s->louder = true;
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\n")] = 0;
		char *label = strchr(line, '|');
		int v[8];
		long long w[4];
		char kind;
		if (!strcmp(line, "ztclock 1")) head = true;
		else if (!strcmp(line, "end")) end = true;
		else if (sscanf(line, "volume %d", v) == 1) s->volume = clampi(v[0], 5, 100);
		else if (sscanf(line, "ringminutes %d", v) == 1) s->ring_minutes = clampi(v[0], 1, 60);
		else if (sscanf(line, "louder %d", v) == 1) s->louder = v[0] != 0;
		else if (sscanf(line, "last %d", v) == 1) s->last_id = v[0];
		else if (sscanf(line, "boot %39s", s->boot) == 1) continue;
		else if (sscanf(line, "ring %c %d", &kind, v) == 2) {
			s->ring_kind = kind;
			s->ring_id = v[0];
		} else if (label && s->n_alarms < MAX_ALARMS && !strncmp(line, "alarm ", 6)) {
			struct alarm *a = &s->alarm[s->n_alarms];
			if (sscanf(line, "alarm %d %d %d %d %d %d %d %d %lld %lld %d %d", &a->id, &a->hour, &a->min, &a->days,
					&v[0], &v[1], &a->tone, &a->snooze, &w[0], &w[1], &a->rung_day, &a->tries) != 12) continue;
			a->hour = clampi(a->hour, 0, 23);
			a->min = clampi(a->min, 0, 59);
			a->days &= EVERY_DAY;
			a->tone = clampi(a->tone, 0, N_TONES - 1);
			a->snooze = clampi(a->snooze, 1, 60);
			a->on = v[0] != 0;
			a->vibrate = v[1] != 0;
			a->next = w[0];
			a->snoozed = w[1];
			label_set(a->label, label + 1);
			s->n_alarms++;
		} else if (label && s->n_timers < MAX_TIMERS && !strncmp(line, "timer ", 6)) {
			struct timer *t = &s->timer[s->n_timers];
			if (sscanf(line, "timer %d %d %d %lld %lld %lld", &t->id, &t->total, &v[0], &w[0], &w[1], &w[2]) != 6) continue;
			t->total = clampi(t->total, 1, TIMER_MAX_S);
			t->running = v[0] != 0;
			t->ends = w[0];
			t->ends_wall = w[1];
			t->left = w[2];
			label_set(t->label, label + 1);
			s->n_timers++;
		}
	}
	return head && end;
}

static inline int64_t boot_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_BOOTTIME, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static inline void clock_path(char *out, size_t size, const char *name) {
	const char *data = getenv("XDG_DATA_HOME"), *home = getenv("HOME");
	if (data && data[0]) snprintf(out, size, "%s/ztos/clock/%s", data, name);
	else snprintf(out, size, "%s/.local/share/ztos/clock/%s", home ? home : "", name);
}

static inline bool alarm_address(struct sockaddr_un *to) {
	const char *run = getenv("XDG_RUNTIME_DIR");
	to->sun_family = AF_UNIX;
	return run && snprintf(to->sun_path, sizeof(to->sun_path), "%s/ztos-alarm.sock", run) < (int)sizeof(to->sun_path);
}

/* One request to the service, and its answer. False: it is not there. */
static inline bool alarm_ask(const char *line, char *reply, size_t size) {
	struct sockaddr_un to = { 0 };
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	struct timeval wait = { .tv_sec = 2 };
	ssize_t n = -1;
	if (fd >= 0 && alarm_address(&to) && !connect(fd, (struct sockaddr *)&to, sizeof(to))) {
		setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
		if (send(fd, line, strlen(line), MSG_NOSIGNAL) == (ssize_t)strlen(line)) n = recv(fd, reply, size - 1, 0);
	}
	if (fd >= 0) close(fd);
	reply[n > 0 ? n : 0] = 0;
	return n > 0;
}

/* "in 7 h 12 min" */
static inline void until_text(char *out, size_t size, int64_t seconds) {
	int64_t m = (seconds + 59) / 60;
	if (m < 1) m = 1;
	if (m >= 48 * 60) snprintf(out, size, "in %d days", (int)(m / 1440));
	else if (m >= 60 && m % 60) snprintf(out, size, "in %d h %d min", (int)(m / 60), (int)(m % 60));
	else if (m >= 60) snprintf(out, size, "in %d h", (int)(m / 60));
	else snprintf(out, size, "in %d min", (int)m);
}

static inline void days_text(char *out, size_t size, int days) {
	static const char *const NAMES[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
	if (!days) { snprintf(out, size, "once"); return; }
	if (days == EVERY_DAY) { snprintf(out, size, "every day"); return; }
	if (days == 62) { snprintf(out, size, "weekdays"); return; }
	if (days == 65) { snprintf(out, size, "weekends"); return; }
	size_t n = 0;
	out[0] = 0;
	for (int i = 1; i <= 7 && n < size; i++) {	/* from Monday */
		if (days >> (i % 7) & 1) n += (size_t)snprintf(out + n, size - n, "%s%s", n ? " " : "", NAMES[i % 7]);
	}
}

#endif
