// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Clock: alarms, timers, a stopwatch and the time elsewhere.
 *
 * The alarms and timers are ztos-alarmd's (see alarms.h): this shows them and
 * asks for changes, and may be closed or frozen at any time. "ztclock --ring" is
 * the screen of one that is ringing; the shell opens it over the lock.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <strings.h>

#include "zrnmetrocore.h"
#include "alarms.h"

enum page { P_ALARMS, P_TIMER, P_WATCH, P_WORLD, P_EDIT, P_NEW_TIMER, P_CITIES, P_SETTINGS, P_RING };
enum action {
	ACT_ADD = 1, ACT_EDIT, ACT_ON, ACT_SETTINGS,
	ACT_DAY, ACT_LABEL, ACT_TONE, ACT_SNOOZE_LEN, ACT_VIBRATE, ACT_SAVE, ACT_CANCEL, ACT_DELETE,
	ACT_VOLUME, ACT_RING_LEN, ACT_LOUDER, ACT_TEST,
	ACT_TIMER_NEW, ACT_TIMER_TOGGLE, ACT_TIMER_DELETE, ACT_TIMER_START, ACT_PRESET,
	ACT_WATCH_GO, ACT_WATCH_LAP,
	ACT_CITY_ADD, ACT_CITY_PICK, ACT_CITY_FIND, ACT_CITY, ACT_CITY_MENU, ACT_MENU_CLOSE,
	ACT_RING_SNOOZE, ACT_RING_STOP, ACT_NOTHING,
};

#define GREY(cr) cairo_set_source_rgb(cr, 0.6, 0.6, 0.6)
#define M ZMC_MARGIN

static struct clock_state st;
static bool have, sample;
static char trouble[120];

static void round_button(cairo_t *cr, double cx, double y, const char *glyph, const char *label, int action, int arg) {
	zmc_fg(cr);
	zmc_round_button(cr, cx, y, glyph, label, action, arg);
}

static bool ask(const char *format, ...) {
	char line[300], reply[120];
	va_list args;
	va_start(args, format);
	vsnprintf(line, sizeof(line), format, args);
	va_end(args);
	bool ok = alarm_ask(line, reply, sizeof(reply)) && !strncmp(reply, "ok", 2);
	snprintf(trouble, sizeof(trouble), "%s", ok ? "" : reply[0] ? reply + (strncmp(reply, "error ", 6) ? 0 : 6) :
		"The alarm service does not answer.");
	if (!ok) fprintf(stderr, "ztclock: '%s': %s\n", line, trouble);
	return ok;
}

static bool refresh(void) {
	static char text[60000], before[60000];
	if (sample) return false;
	bool had = have;
	have = alarm_ask("state", text, sizeof(text));
	if (!have) return had;
	if (had && !strcmp(text, before)) return false;
	memcpy(before, text, sizeof(before));
	FILE *f = fmemopen(text, strlen(text), "r");
	if (f) {
		state_read(f, &st);
		fclose(f);
	}
	return true;
}

static int64_t wall_now(void) { return sample ? 1798556400 : time(NULL); }	/* (a fixed time for pictures) */

/* ---- wheels: a number to turn with a finger ---- */

#define CELL_H	58.0
#define WHEEL_H	(3 * CELL_H)
#define CELL_W	84.0
#define ATLAS_S	2

struct wheel {
	double x, y;		/* on the page */
	int count, value;
	const char *unit;
	double pos, target, grab_y, grab_pos, vel, last_y;
	uint32_t last_ms;
	int finger;		/* -1: none */
	bool moving;
};
static struct wheel wheels[3];
static int n_wheels;
static cairo_surface_t *cells;

static void wheel_text(cairo_t *cr, int value, double cx, double y, double alpha) {
	char text[16];
	snprintf(text, sizeof(text), "%02d", value);
	cairo_push_group(cr);
	zmc_fg(cr);
	zmc_text_centred(cr, text, FONT_LIGHT, 44, cx, y - 1);
	cairo_pop_group_to_source(cr);
	cairo_paint_with_alpha(cr, alpha);
}

static int wrap(int v, int n) { return ((v % n) + n) % n; }

static void wheel_draw(cairo_t *cr, struct wheel *w) {
	for (int k = -1; k <= 1; k++) {
		wheel_text(cr, wrap(w->value + k, w->count), w->x + CELL_W / 2, w->y + (k + 1) * CELL_H, k ? 0.3 : 1);
	}
	zmc_accent(cr);
	cairo_rectangle(cr, w->x + 4, w->y + CELL_H - 1, CELL_W - 8, 2);
	cairo_rectangle(cr, w->x + 4, w->y + 2 * CELL_H - 1, CELL_W - 8, 2);
	cairo_fill(cr);
	if (w->unit) {
		GREY(cr);
		zmc_text_centred(cr, w->unit, FONT_REGULAR, 12, w->x + CELL_W / 2, w->y + WHEEL_H + 2);
	}
}

static void wheels_place(int n, const int *counts, const int *values, const char *const *units) {
	n_wheels = n;
	for (int i = 0; i < n; i++) {
		wheels[i] = (struct wheel){ .count = counts[i], .value = values[i], .pos = values[i], .target = values[i],
			.unit = units ? units[i] : NULL, .finger = -1 };
	}
}

static double wheels_draw(cairo_t *cr, double y) {
	double gap = 14, x = (zmc.width - n_wheels * CELL_W - (n_wheels - 1) * gap) / 2;
	for (int i = 0; i < n_wheels; i++, x += CELL_W + gap) {
		wheels[i].x = x;
		wheels[i].y = y;
		wheel_draw(cr, &wheels[i]);
		if (i) {
			zmc_fg(cr);
			zmc_text_centred(cr, ":", FONT_LIGHT, 40, x - gap / 2, y + CELL_H);
		}
	}
	return y + WHEEL_H + (wheels[0].unit ? 26 : 12);
}

static bool wheel_page(int page) { return page == P_EDIT || page == P_NEW_TIMER; }

/* The timer runs with the screen's frames only while something moves. (An overlay
 * must not ask for the next frame itself: zmc_present() draws at once.) */
static void tick(void);
static void beat(bool fast) {
	static int now;
	int ms = fast ? 16 : 250;
	if (ms != now) zmc_every(now = ms, tick);
}

/* One step of the wheels; false when they are at rest. */
static bool wheels_step(void) {
	bool any = false, rested = false;
	uint32_t now = zmc_now_ms();
	for (int i = 0; i < n_wheels; i++) {
		struct wheel *w = &wheels[i];
		if (!w->moving) continue;
		if (w->finger < 0) {
			double dt = fmin(50, now - w->last_ms);
			w->last_ms = now;
			w->pos += (w->target - w->pos) * (1 - exp(-dt / 70));
			if (fabs(w->target - w->pos) < 0.01) {
				w->pos = w->target = wrap((int)lround(w->target), w->count);
				w->moving = false;
				rested = true;
			}
		}
		int at = wrap((int)lround(w->pos), w->count);
		if (at != w->value) {
			w->value = at;
			zmc_haptic("tick");
		}
		any |= w->moving;
	}
	if (rested) zmc_redraw();	/* (the page has the numbers now) */
	return any;
}

static void wheels_overlay(void) {
	bool any = false;
	for (int i = 0; i < n_wheels; i++) any |= wheels[i].moving;
	if (!any) return;
	if (!cells) {
		cells = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(8 * CELL_W * ATLAS_S), (int)(8 * CELL_H * ATLAS_S));
		cairo_t *cr = cairo_create(cells);
		cairo_scale(cr, ATLAS_S, ATLAS_S);
		for (int v = 0; v < 60; v++) {
			zmc_fg(cr);
			char text[8];
			snprintf(text, sizeof(text), "%02d", v);
			zmc_text_centred(cr, text, FONT_LIGHT, 44, (v % 8 + 0.5) * CELL_W, v / 8 * CELL_H - 1);
		}
		cairo_destroy(cr);
	}
	uint32_t bg = zmc_bg_color(), ac = zmc.accent;
	for (int i = 0; i < n_wheels; i++) {
		struct wheel *w = &wheels[i];
		if (!w->moving) continue;
		double top = w->y - zmc.scroll, bottom = top + WHEEL_H;
		zmc_gpu_rect(w->x, top, CELL_W, WHEEL_H, (bg >> 16 & 255) / 255.0, (bg >> 8 & 255) / 255.0, (bg & 255) / 255.0);
		int first = (int)floor(w->pos) - 1;
		for (int k = first; k <= first + 3; k++) {
			double y0 = top + (k - w->pos + 1) * CELL_H, y1 = y0 + CELL_H;
			double cut0 = fmax(0, top - y0), cut1 = fmax(0, y1 - bottom);
			if (cut0 + cut1 >= CELL_H) continue;
			int v = wrap(k, w->count);
			double alpha = 0.3 + 0.7 * fmax(0, 1 - fabs(k - w->pos));
			zmc_gpu_quad_region(cells, 0, v % 8 * CELL_W * ATLAS_S, (v / 8 * CELL_H + cut0) * ATLAS_S, CELL_W * ATLAS_S,
				(CELL_H - cut0 - cut1) * ATLAS_S,
				(double[4][3]){ { w->x, y0 + cut0, 0 }, { w->x + CELL_W, y0 + cut0, 0 },
					{ w->x, y1 - cut1, 0 }, { w->x + CELL_W, y1 - cut1, 0 } }, alpha);
		}
		for (int k = 1; k <= 2; k++) {
			zmc_gpu_rect(w->x + 4, top + k * CELL_H - 1, CELL_W - 8, 2, (ac >> 16 & 255) / 255.0, (ac >> 8 & 255) / 255.0,
				(ac & 255) / 255.0);
		}
	}
}

/* Without a GPU nothing moves in between: the page shows each number. */
static void wheel_changed(struct wheel *w) {
	if (zmc_gpu_ready()) {
		w->moving = true;
		beat(true);
	} else {
		w->value = wrap((int)lround(w->pos), w->count);
		zmc_redraw();
	}
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	if (phase == 0) {
		if (!wheel_page(zmc.page) || y < zmc_header_h()) return false;
		for (int i = 0; i < n_wheels; i++) {
			struct wheel *w = &wheels[i];
			double top = w->y - zmc.scroll;
			if (x < w->x - 6 || x > w->x + CELL_W + 6 || y < top || y > top + WHEEL_H) continue;
			w->finger = id;
			w->grab_y = w->last_y = y;
			w->grab_pos = w->pos;
			w->last_ms = time;
			w->vel = 0;
			return true;
		}
		return false;
	}
	for (int i = 0; i < n_wheels; i++) {
		struct wheel *w = &wheels[i];
		if (w->finger != id) continue;
		if (phase == 1) {
			double dt = time - w->last_ms;
			if (dt > 0) w->vel = 0.6 * w->vel + 0.4 * (w->last_y - y) / CELL_H / dt;
			w->last_y = y;
			w->last_ms = time;
			if (fabs(y - w->grab_y) > 4 || w->moving) {
				w->pos = w->grab_pos + (w->grab_y - y) / CELL_H;
				wheel_changed(w);
			}
			return true;
		}
		w->finger = -1;
		if (phase == 2 && !w->moving && fabs(w->last_y - w->grab_y) <= 4) {
			/* a tap on the number above or below */
			double at = (w->grab_y - (w->y - zmc.scroll)) / CELL_H;
			w->target = round(w->pos) + (at < 1 ? -1 : at > 2 ? 1 : 0);
		} else {
			double v = time - w->last_ms > 80 ? 0 : w->vel;
			w->target = round(w->pos + v * 160);
		}
		w->last_ms = zmc_now_ms();
		if (!zmc_gpu_ready()) w->pos = w->target;
		if (w->target != w->pos || w->moving) wheel_changed(w);
		return true;
	}
	return false;
}

/* What a wheel says, also while it still turns. */
static int wheel_value(int i) { return wrap((int)lround(wheels[i].finger < 0 ? wheels[i].target : wheels[i].pos), wheels[i].count); }

/* ---- alarms ---- */

static void service_line(cairo_t *cr, double *y) {
	const char *say = !have ? "The alarm service is not running: nothing will ring." : trouble;
	if (!say[0]) return;
	cairo_set_source_rgb(cr, 0.95, 0.45, 0.2);
	*y += zmc_text(cr, say, FONT_REGULAR, 14, M, *y, zmc.width - 2 * M) + 10;
}

/* As the system comes, before anyone has chosen a time zone. */
static bool no_zone(void) {
	char link[200];
	ssize_t n = sample ? 0 : readlink("/etc/localtime", link, sizeof(link) - 1);
	if (n <= 0) return false;
	link[n] = 0;
	const char *name = strrchr(link, '/');
	return name && (!strcmp(name, "/UTC") || !strcmp(name, "/UCT") || !strcmp(name, "/Universal"));
}

/* It rings, and its own screen was left: it can be answered here, too. */
static void ring_line(cairo_t *cr, double *y) {
	if (!st.ring_kind) return;
	double w = (zmc.width - 2 * M - 12) / 2;
	zmc_accent(cr);
	zmc_text(cr, "ringing now", FONT_SEMILIGHT, 23, M, *y - 4, 0);
	zmc_button(cr, M, *y + 34, w, "snooze", ACT_RING_SNOOZE, 0);
	zmc_button(cr, M + w + 12, *y + 34, w, "dismiss", ACT_RING_STOP, 0);
	*y += 94;
}

static double draw_alarms(cairo_t *cr) {
	zmc.pivot_after = "stopwatch";
	double y = zmc_pivot_next(cr, "alarms", "timer", ZMC_ACT_PIVOT, P_TIMER);
	service_line(cr, &y);
	ring_line(cr, &y);
	if (no_zone()) {
		cairo_set_source_rgb(cr, 0.95, 0.45, 0.2);
		y += zmc_text(cr, "This phone's time zone is UTC. If you are not in it, alarms ring at the wrong hour: "
			"choose yours in Settings, date + time.", FONT_REGULAR, 14, M, y, zmc.width - 2 * M) + 12;
	}
	int64_t now = wall_now(), first = 0;
	int order[MAX_ALARMS];
	for (int i = 0; i < st.n_alarms; i++) {		/* by the time of day */
		int k = i;
		while (k > 0 && st.alarm[order[k - 1]].hour * 60 + st.alarm[order[k - 1]].min > st.alarm[i].hour * 60 + st.alarm[i].min) {
			order[k] = order[k - 1];
			k--;
		}
		order[k] = i;
		int64_t due = alarm_due(&st.alarm[i]);
		if (due && (!first || due < first)) first = due;
	}
	char text[160], days[60], when[40];
	if (first) until_text(when, sizeof(when), first - now), snprintf(text, sizeof(text), "next one %s", when);
	else snprintf(text, sizeof(text), "%s", st.n_alarms ? "all are off" : "none yet");
	GREY(cr);
	zmc_text(cr, text, FONT_REGULAR, 14, M, y, 0);
	y += 32;
	for (int k = 0; k < st.n_alarms; k++) {
		const struct alarm *a = &st.alarm[order[k]];
		double grey = a->on ? 1 : 0.5;
		cairo_push_group(cr);
		zmc_fg(cr);
		snprintf(text, sizeof(text), "%02d:%02d", a->hour, a->min);
		zmc_text(cr, text, FONT_LIGHT, 40, M, y - 8, 0);
		days_text(days, sizeof(days), a->days);
		if (a->on && a->snoozed) until_text(when, sizeof(when), a->snoozed - now);
		snprintf(text, sizeof(text), "%s%s%s%s%s", a->label, a->label[0] ? ", " : "", days,
			a->on && a->snoozed ? ", snoozed: " : "", a->on && a->snoozed ? when : "");
		if (a->on) zmc_accent(cr);
		else GREY(cr);
		zmc_text_line(cr, text, FONT_REGULAR, 13, M + 2, y + 45, zmc.width - 2 * M - 70);
		cairo_pop_group_to_source(cr);
		cairo_paint_with_alpha(cr, grey);
		zmc_toggle(cr, zmc.width - M - 54, y + 14, a->on);
		zmc_add_hit(zmc.width - M - 70, y - 4, 70 + M, 66, ACT_ON, a->id);
		zmc_add_hit(0, y - 4, zmc.width - M - 70, 70, ACT_EDIT, a->id);
		y += 74;
	}
	y += 8;
	round_button(cr, zmc.width / 2.0 - 45, y, "add", "new", ACT_ADD, 0);
	round_button(cr, zmc.width / 2.0 + 45, y, "edit", "settings", ACT_SETTINGS, 0);
	return y + 90;
}

static struct alarm edit;	/* id 0: a new one */
static int open_picker, preview_tone = -1;
static bool typing;

static const int SNOOZES[] = { 1, 5, 9, 10, 15, 20, 30 };
static const char *const SNOOZE_NAMES[] = { "1 minute", "5 minutes", "9 minutes", "10 minutes", "15 minutes", "20 minutes", "30 minutes" };
static const int RINGS[] = { 1, 5, 10, 15, 30 };
static const char *const RING_NAMES[] = { "1 minute", "5 minutes", "10 minutes", "15 minutes", "30 minutes" };

static int nearest(const int *list, int n, int v) {
	int best = 0;
	for (int i = 1; i < n; i++) if (abs(list[i] - v) < abs(list[best] - v)) best = i;
	return best;
}

static void edit_open(int id) {
	edit = (struct alarm){ .on = true, .vibrate = true, .snooze = 10 };
	time_t now = (time_t)wall_now() + 3600;
	struct tm tm;
	localtime_r(&now, &tm);
	edit.hour = tm.tm_hour;
	for (int i = 0; i < st.n_alarms; i++) if (id && st.alarm[i].id == id) edit = st.alarm[i];
	open_picker = 0;
	typing = false;
	trouble[0] = 0;
	wheels_place(2, (int[]){ 24, 60 }, (int[]){ edit.hour, edit.min }, NULL);
}

static double draw_edit(cairo_t *cr) {
	double y = zmc_header(cr, edit.id ? "edit alarm" : "new alarm");
	y = wheels_draw(cr, y);
	service_line(cr, &y);
	static const char *const DAY[] = { "S", "M", "T", "W", "T", "F", "S" };
	double step = (zmc.width - 2 * M) / 7.0;
	for (int i = 0; i < 7; i++) {
		int d = (i + 1) % 7;
		bool on = edit.days >> d & 1;
		double cx = M + step * (i + 0.5);
		cairo_new_path(cr);
		cairo_arc(cr, cx, y + 20, 18, 0, 2 * M_PI);
		if (on) {
			zmc_accent(cr);
			cairo_fill(cr);
		} else {
			cairo_set_source_rgb(cr, 0.45, 0.45, 0.45);
			cairo_set_line_width(cr, 1.5);
			cairo_stroke(cr);
		}
		if (on) cairo_set_source_rgb(cr, 1, 1, 1);
		else zmc_fg(cr);
		zmc_text_centred(cr, DAY[d], FONT_SEMIBOLD, 14, cx, y + 10);
		zmc_add_hit(cx - step / 2, y - 2, step, 46, ACT_DAY, d);
	}
	y += 46;
	char days[60], text[100], when[40];
	days_text(days, sizeof(days), edit.days);
	int64_t now = wall_now();
	until_text(when, sizeof(when), alarm_next(wheel_value(0), wheel_value(1), edit.days, now, 0) - now);
	snprintf(text, sizeof(text), "%s, %s", days, when);
	GREY(cr);
	zmc_text_centred(cr, text, FONT_REGULAR, 13, zmc.width / 2.0, y);
	y += 30;
	double mid = zmc.width / 2.0, gap = edit.id ? 80 : 45;
	round_button(cr, mid - gap, y, "save", "save", ACT_SAVE, 0);
	round_button(cr, mid + (edit.id ? 0 : gap), y, "cancel", "cancel", ACT_CANCEL, 0);
	if (edit.id) zmc_round_button(cr, mid + gap, y, "delete", "delete", ACT_DELETE, 0);
	y += 84;
	y = zmc_textbox(cr, y, "Name", edit.label, typing, ACT_LABEL, 0);
	y = zmc_picker(cr, y, "Sound", TONES, N_TONES, edit.tone, open_picker == ACT_TONE, ACT_TONE);
	int n = (int)(sizeof(SNOOZES) / sizeof(SNOOZES[0]));
	y = zmc_picker(cr, y, "Snooze for", SNOOZE_NAMES, n, nearest(SNOOZES, n, edit.snooze), open_picker == ACT_SNOOZE_LEN, ACT_SNOOZE_LEN);
	return zmc_switch(cr, y, "Vibrate", edit.vibrate, ACT_VIBRATE) + 20;
}

static double draw_settings(cairo_t *cr) {
	double y = zmc_header(cr, "settings");
	service_line(cr, &y);
	zmc_slider(cr, M, y, zmc.width - 2 * M, st.volume, "Alarm volume", ACT_VOLUME);
	y += 56;
	GREY(cr);
	y += zmc_text(cr, "Only for alarms and timers. They ring through the phone's speaker, also when it is on silent "
		"or media is turned down.", FONT_REGULAR, 13, M, y, zmc.width - 2 * M) + 14;
	y = zmc_button(cr, M, y, 150, "try it", ACT_TEST, 0) + 8;
	y = zmc_switch(cr, y, "Start softly", st.louder, ACT_LOUDER);
	int n = (int)(sizeof(RINGS) / sizeof(RINGS[0]));
	y = zmc_picker(cr, y, "Ring for", RING_NAMES, n, nearest(RINGS, n, st.ring_minutes), open_picker == ACT_RING_LEN, ACT_RING_LEN);
	GREY(cr);
	y += zmc_text(cr, "If nobody answers, it snoozes and rings again, three times in all.", FONT_REGULAR, 13, M, y,
		zmc.width - 2 * M) + 20;
	return y;
}

/* ---- timers ---- */

static void span_text(char *out, size_t size, int64_t s) {
	if (s >= 3600) snprintf(out, size, "%d:%02d:%02d", (int)(s / 3600), (int)(s / 60 % 60), (int)(s % 60));
	else snprintf(out, size, "%d:%02d", (int)(s / 60), (int)(s % 60));
}

static int64_t timer_left(const struct timer *t) {
	int64_t ms = t->running ? t->ends - boot_ms() : t->left;
	return ms <= 0 ? 0 : (ms + 999) / 1000;
}

static double draw_timer(cairo_t *cr) {
	zmc.pivot_after = "world";
	double y = zmc_pivot_next(cr, "timer", "stopwatch", ZMC_ACT_PIVOT, P_WATCH);
	service_line(cr, &y);
	ring_line(cr, &y);
	char text[100], total[24];
	for (int i = 0; i < st.n_timers; i++) {
		const struct timer *t = &st.timer[i];
		int64_t left = timer_left(t);
		span_text(text, sizeof(text), left);
		if (t->running) zmc_fg(cr);
		else GREY(cr);
		zmc_text(cr, text, FONT_LIGHT, 54, M, y - 12, 0);
		span_text(total, sizeof(total), t->total);
		snprintf(text, sizeof(text), "%s%s%s", t->label, t->label[0] ? ", " : "", total);
		GREY(cr);
		zmc_text_line(cr, text, FONT_REGULAR, 13, M + 2, y + 56, 170);
		double w = zmc.width - 2 * M, bar = w * fmin(1, (double)left / t->total);
		cairo_set_source_rgb(cr, 0.2, 0.2, 0.2);
		cairo_rectangle(cr, M, y + 92, w, 4);
		cairo_fill(cr);
		zmc_accent(cr);
		cairo_rectangle(cr, M, y + 92, bar, 4);
		cairo_fill(cr);
		zmc_button(cr, zmc.width - M - 88, y - 2, 88, t->running ? "pause" : "go on", ACT_TIMER_TOGGLE, t->id);
		zmc_button(cr, zmc.width - M - 88, y + 44, 88, "remove", ACT_TIMER_DELETE, t->id);
		y += 116;
	}
	if (!st.n_timers) {
		GREY(cr);
		zmc_text(cr, "none running", FONT_REGULAR, 14, M, y, 0);
		y += 32;
	}
	static const int PRESET[] = { 1, 3, 5, 10, 15, 30 };
	double w = (zmc.width - 2 * M - 20) / 3.0;
	for (int i = 0; i < 6; i++) {
		snprintf(text, sizeof(text), "%d min", PRESET[i]);
		zmc_button(cr, M + (i % 3) * (w + 10), y + i / 3 * 50, w, text, ACT_PRESET, PRESET[i] * 60);
	}
	y += 112;
	round_button(cr, zmc.width / 2.0, y, "add", "other", ACT_TIMER_NEW, 0);
	return y + 90;
}

static char timer_label[LABEL_LEN];

static double draw_new_timer(cairo_t *cr) {
	double y = zmc_header(cr, "new timer");
	y = wheels_draw(cr, y);
	service_line(cr, &y);
	round_button(cr, zmc.width / 2.0 - 45, y, "save", "start", ACT_TIMER_START, 0);
	round_button(cr, zmc.width / 2.0 + 45, y, "cancel", "cancel", ACT_CANCEL, 0);
	y += 84;
	return zmc_textbox(cr, y, "Name", timer_label, typing, ACT_LABEL, 0) + 20;
}

/* ---- the stopwatch: kept in a file, so it goes on with the app closed ---- */

#define MAX_LAPS 100
static struct { bool running; int64_t since, before; int n_laps; int64_t lap[MAX_LAPS]; } watch;

static void boot_name(char out[40]) {
	FILE *f = fopen("/proc/sys/kernel/random/boot_id", "r");
	if (!f || fscanf(f, "%39s", out) != 1) snprintf(out, 40, "-");
	if (f) fclose(f);
}

static void watch_file(bool save) {
	char path[400], boot[40], was[40];
	boot_name(boot);
	clock_path(path, sizeof(path), "stopwatch");
	FILE *f = fopen(path, save ? "w" : "r");
	if (!f) return;
	if (save) {
		fprintf(f, "%s %d %lld %lld %d", boot, watch.running, (long long)watch.since, (long long)watch.before, watch.n_laps);
		for (int i = 0; i < watch.n_laps; i++) fprintf(f, " %lld", (long long)watch.lap[i]);
		fputc('\n', f);
	} else {
		int running, laps;
		long long since, before, lap;
		if (fscanf(f, "%39s %d %lld %lld %d", was, &running, &since, &before, &laps) == 5) {
			watch.running = running && !strcmp(was, boot);	/* (a restart stops it) */
			watch.since = since;
			watch.before = before;
			while (watch.n_laps < MAX_LAPS && watch.n_laps < laps && fscanf(f, "%lld", &lap) == 1) watch.lap[watch.n_laps++] = lap;
		}
	}
	fclose(f);
}

static int64_t watch_ms(void) { return watch.before + (watch.running ? boot_ms() - watch.since : 0); }

static void watch_text(char *out, size_t size, int64_t ms) {
	if (ms >= 3600000) snprintf(out, size, "%d:%02d:%02d.%d", (int)(ms / 3600000), (int)(ms / 60000 % 60), (int)(ms / 1000 % 60), (int)(ms / 100 % 10));
	else snprintf(out, size, "%02d:%02d.%02d", (int)(ms / 60000), (int)(ms / 1000 % 60), (int)(ms / 10 % 100));
}

#define FIG_W	36.0
#define FIG_H	76.0
#define FIG_S	3
static double watch_y;

static double fig_w(char c) { return isdigit((unsigned char)c) ? FIG_W : 17; }

static void watch_draw(cairo_t *cr, const char *text, double y) {
	double w = 0;
	for (const char *c = text; *c; c++) w += fig_w(*c);
	double x = (zmc.width - w) / 2;
	zmc_fg(cr);
	for (const char *c = text; *c; c++) {
		zmc_text_centred(cr, (char[2]){ *c, 0 }, FONT_LIGHT, 60, x + fig_w(*c) / 2, y - 4);
		x += fig_w(*c);
	}
}

static void watch_overlay(void) {
	static cairo_surface_t *figures;
	static const char SET[] = "0123456789:.";
	if (!watch.running) return;
	if (!figures) {
		figures = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(12 * FIG_W * FIG_S), (int)(FIG_H * FIG_S));
		cairo_t *cr = cairo_create(figures);
		cairo_scale(cr, FIG_S, FIG_S);
		zmc_fg(cr);
		for (int i = 0; i < 12; i++) zmc_text_centred(cr, (char[2]){ SET[i], 0 }, FONT_LIGHT, 60, (i + 0.5) * FIG_W, -4);
		cairo_destroy(cr);
	}
	char text[32];
	watch_text(text, sizeof(text), watch_ms());
	double w = 0, y = watch_y - zmc.scroll;
	for (const char *c = text; *c; c++) w += fig_w(*c);
	double x = (zmc.width - w) / 2;
	uint32_t bg = zmc_bg_color();
	zmc_gpu_rect(0, y, zmc.width, FIG_H, (bg >> 16 & 255) / 255.0, (bg >> 8 & 255) / 255.0, (bg & 255) / 255.0);
	for (const char *c = text; *c; c++) {
		int i = (int)(strchr(SET, *c) - SET);
		double cx = x + fig_w(*c) / 2;
		zmc_gpu_quad_region(figures, 0, i * FIG_W * FIG_S, 0, FIG_W * FIG_S, FIG_H * FIG_S,
			(double[4][3]){ { cx - FIG_W / 2, y, 0 }, { cx + FIG_W / 2, y, 0 },
				{ cx - FIG_W / 2, y + FIG_H, 0 }, { cx + FIG_W / 2, y + FIG_H, 0 } }, 1);
		x += fig_w(*c);
	}
}

static double draw_watch(cairo_t *cr) {
	zmc.pivot_after = "alarms";
	double y = zmc_pivot_next(cr, "stopwatch", "world", ZMC_ACT_PIVOT, P_WORLD);
	char text[60], lap[32];
	watch_y = y;
	watch_text(text, sizeof(text), watch_ms());
	watch_draw(cr, text, y);
	y += FIG_H + 8;
	double w = (zmc.width - 2 * M - 12) / 2;
	zmc_button(cr, M, y, w, watch.running ? "stop" : watch.before ? "go on" : "start", ACT_WATCH_GO, 0);
	zmc_button(cr, M + w + 12, y, w, watch.running || !watch.before ? "lap" : "reset", ACT_WATCH_LAP, 0);
	y += 62;
	for (int i = watch.n_laps - 1; i >= 0; i--) {
		watch_text(lap, sizeof(lap), watch.lap[i] - (i ? watch.lap[i - 1] : 0));
		watch_text(text, sizeof(text), watch.lap[i]);
		char number[12];
		snprintf(number, sizeof(number), "%d", i + 1);
		GREY(cr);
		zmc_text(cr, number, FONT_REGULAR, 15, M, y + 4, 0);
		zmc_text(cr, text, FONT_REGULAR, 15, zmc.width - M - zmc_text_width(text, FONT_REGULAR, 15), y + 4, 0);
		zmc_fg(cr);
		zmc_text(cr, lap, FONT_SEMILIGHT, 21, M + 50, y - 2, 0);
		y += 34;
	}
	return y + 20;
}

/* ---- the time elsewhere ---- */

#define MAX_CITIES 24
#define MAX_ZONES 900
static char city[MAX_CITIES][64];
static int n_cities, city_menu = -1;
static char (*zone)[64];
static int n_zones;
static char find[40];

static const char *place(const char *name) {
	static char out[64];
	const char *slash = strrchr(name, '/');
	snprintf(out, sizeof(out), "%s", slash ? slash + 1 : name);
	for (char *c = out; *c; c++) if (*c == '_') *c = ' ';
	return out;
}

static struct tm time_in(const char *name, int64_t at) {
	static char kept[100];
	const char *tz = getenv("TZ");
	bool had = tz != NULL;
	if (had) snprintf(kept, sizeof(kept), "%s", tz);
	char value[80];
	snprintf(value, sizeof(value), ":%.70s", name);
	setenv("TZ", value, 1);
	tzset();
	time_t t = (time_t)at;
	struct tm tm;
	localtime_r(&t, &tm);
	if (had) setenv("TZ", kept, 1);
	else unsetenv("TZ");
	tzset();
	return tm;
}

static void cities_file(bool save) {
	char path[400];
	clock_path(path, sizeof(path), "cities");
	FILE *f = fopen(path, save ? "w" : "r");
	if (!f) return;
	if (save) for (int i = 0; i < n_cities; i++) fprintf(f, "%s\n", city[i]);
	else while (n_cities < MAX_CITIES && fscanf(f, "%63s", city[n_cities]) == 1) n_cities++;
	fclose(f);
}

static void zone_add(const char *name) {
	static const char *const SKIP[] = { "Etc/", "US/", "Canada/", "Brazil/", "Mexico/", "Chile/", "SystemV/" };
	if (!strchr(name, '/') || n_zones >= MAX_ZONES || strlen(name) > 63) return;
	for (size_t i = 0; i < sizeof(SKIP) / sizeof(SKIP[0]); i++) if (!strncmp(name, SKIP[i], strlen(SKIP[i]))) return;
	for (int i = 0; i < n_zones; i++) if (!strcmp(zone[i], name)) return;
	snprintf(zone[n_zones++], 64, "%s", name);
}

static int zone_order(const void *a, const void *b) {
	char first[64];
	snprintf(first, sizeof(first), "%s", place(a));
	return strcasecmp(first, place(b));
}

static void zones_load(void) {
	if (zone) return;
	zone = calloc(MAX_ZONES, sizeof(*zone));
	char line[400], name[64];
	FILE *f = zone ? fopen("/usr/share/zoneinfo/tzdata.zi", "r") : NULL;
	/* zones, and links: the other names a city goes by (Montreal is one) */
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "Z %63s", name) == 1 || sscanf(line, "L %*s %63s", name) == 1) zone_add(name);
	}
	if (f) fclose(f);
	if (zone) qsort(zone, (size_t)n_zones, sizeof(*zone), zone_order);
}

static double draw_world(cairo_t *cr) {
	zmc.pivot_after = "timer";
	double y = zmc_pivot_next(cr, "world", "alarms", ZMC_ACT_PIVOT, P_ALARMS);
	int64_t now = wall_now();
	time_t t = (time_t)now;
	struct tm here;
	localtime_r(&t, &here);
	char text[100], link[200] = "";
	ssize_t n = readlink("/etc/localtime", link, sizeof(link) - 1);
	link[n > 0 ? n : 0] = 0;
	zmc_fg(cr);
	snprintf(text, sizeof(text), "%02d:%02d", here.tm_hour, here.tm_min);
	zmc_text(cr, text, FONT_LIGHT, 64, M, y - 16, 0);
	strftime(text, sizeof(text), "%A, %B %-d", &here);
	GREY(cr);
	zmc_text(cr, text, FONT_REGULAR, 14, M + 2, y + 66, 0);
	zmc_accent(cr);
	const char *name = link[0] ? place(link) : "here";
	zmc_text(cr, name, FONT_REGULAR, 14, zmc.width - M - zmc_text_width(name, FONT_REGULAR, 14), y + 66, 0);
	y += 104;
	double menu_y = 0;
	for (int i = 0; i < n_cities; i++) {
		struct tm there = time_in(city[i], now);
		int minutes = (there.tm_hour - here.tm_hour) * 60 + there.tm_min - here.tm_min;
		int day = there.tm_year != here.tm_year ? (there.tm_year > here.tm_year ? 1 : -1) :
			there.tm_yday > here.tm_yday ? 1 : there.tm_yday < here.tm_yday ? -1 : 0;
		minutes += day * 1440;
		char off[30];
		if (!minutes) snprintf(off, sizeof(off), "the same time");
		else if (minutes % 60) snprintf(off, sizeof(off), "%c%d:%02d h", minutes < 0 ? '-' : '+', abs(minutes) / 60, abs(minutes) % 60);
		else snprintf(off, sizeof(off), "%c%d h", minutes < 0 ? '-' : '+', abs(minutes) / 60);
		zmc_fg(cr);
		zmc_text_line(cr, place(city[i]), FONT_SEMILIGHT, 25, M, y - 4, zmc.width - 2 * M - 100);
		snprintf(text, sizeof(text), "%02d:%02d", there.tm_hour, there.tm_min);
		zmc_text(cr, text, FONT_LIGHT, 34, zmc.width - M - zmc_text_width(text, FONT_LIGHT, 34), y - 8, 0);
		snprintf(text, sizeof(text), "%s%s", day > 0 ? "tomorrow, " : day < 0 ? "yesterday, " : "", off);
		GREY(cr);
		zmc_text(cr, text, FONT_REGULAR, 12.5, M, y + 29, 0);
		zmc_add_hit(0, y - 6, zmc.width, 58, ACT_CITY, i);
		if (i == city_menu) menu_y = y + 50;
		y += 62;
	}
	round_button(cr, zmc.width / 2.0, y + 6, "add", "add", ACT_CITY_ADD, 0);
	y += 96;
	if (menu_y > 0) {
		static const char *const ITEMS[] = { "remove" };
		zmc_menu(cr, menu_y, ITEMS, 1, ACT_CITY_MENU, ACT_MENU_CLOSE);
		y = fmax(y, menu_y + 80);
	}
	return y;
}

static bool city_fits(const char *name) {
	if (!find[0]) {
		static const char *const USUAL[] = { "Montreal", "New York", "Los Angeles", "London", "Paris", "Berlin", "Moscow",
			"Dubai", "Kolkata", "Shanghai", "Tokyo", "Sydney", "Sao Paulo", "Mexico City", "Johannesburg", "Vancouver" };
		for (size_t i = 0; i < sizeof(USUAL) / sizeof(USUAL[0]); i++) if (!strcmp(place(name), USUAL[i])) return true;
		return false;
	}
	return strcasestr(place(name), find) != NULL;
}

static double draw_cities(cairo_t *cr) {
	double y = zmc_header(cr, "add a city");
	y = zmc_textbox(cr, y, "Find", find, typing, ACT_CITY_FIND, 0);
	int shown = 0;
	for (int i = 0; i < n_zones && shown < 40; i++) {
		if (!city_fits(zone[i])) continue;
		zmc_fg(cr);
		zmc_text(cr, place(zone[i]), FONT_SEMILIGHT, 23, M, y, 0);
		zmc_add_hit(0, y - 4, zmc.width, 44, ACT_CITY_PICK, i);
		y += 44;
		shown++;
	}
	if (!shown) {
		GREY(cr);
		zmc_text(cr, n_zones ? "Not known. Try the nearest large city." : "This phone has no list of cities.", FONT_REGULAR, 14, M, y, 0);
		y += 30;
	}
	return y + 20;
}

/* ---- ringing ---- */

static uint32_t ring_shown_at;

static double draw_ring(cairo_t *cr) {
	const struct alarm *a = NULL;
	const struct timer *t = NULL;
	for (int i = 0; i < st.n_alarms; i++) if (st.ring_kind == 'a' && st.alarm[i].id == st.ring_id) a = &st.alarm[i];
	for (int i = 0; i < st.n_timers; i++) if (st.ring_kind == 't' && st.timer[i].id == st.ring_id) t = &st.timer[i];
	time_t now = (time_t)wall_now();
	struct tm tm;
	localtime_r(&now, &tm);
	char text[100];
	double mid = zmc.width / 2.0, h = zmc.height;
	snprintf(text, sizeof(text), "%02d:%02d", tm.tm_hour, tm.tm_min);
	zmc_fg(cr);
	zmc_text_centred(cr, text, FONT_LIGHT, 104, mid, h * 0.07);
	const char *label = a ? a->label : t ? t->label : "";
	if (label[0]) zmc_text_line(cr, label, FONT_SEMILIGHT, 26, fmax(M, mid - zmc_text_width(label, FONT_SEMILIGHT, 26) / 2),
		h * 0.07 + 140, zmc.width - 2 * M);
	else zmc_text_centred(cr, t ? "The time is up" : "Alarm", FONT_SEMILIGHT, 26, mid, h * 0.07 + 140);
	/* the large one is the one to hit half asleep */
	double top = h * 0.42, big = h * 0.27;
	zmc_accent(cr);
	cairo_rectangle(cr, M, top, zmc.width - 2 * M, big);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text_centred(cr, t ? "one minute more" : "snooze", FONT_SEMILIGHT, 34, mid, top + big / 2 - (t ? 26 : 38));
	if (a) {
		snprintf(text, sizeof(text), "%d minute%s", a->snooze, a->snooze == 1 ? "" : "s");
		zmc_text_centred(cr, text, FONT_REGULAR, 15, mid, top + big / 2 + 12);
	}
	zmc_add_hit(M, top, zmc.width - 2 * M, big, ACT_RING_SNOOZE, 0);
	double low = top + big + 16, tall = h * 0.15;
	zmc_fg(cr);
	cairo_set_line_width(cr, 2);
	cairo_rectangle(cr, M + 1, low + 1, zmc.width - 2 * M - 2, tall - 2);
	cairo_stroke(cr);
	zmc_text_centred(cr, t ? "stop" : "dismiss", FONT_SEMILIGHT, 28, mid, low + tall / 2 - 21);
	zmc_add_hit(M, low, zmc.width - 2 * M, tall, ACT_RING_STOP, 0);
	return h;
}

/* ---- all of it ---- */

static double render(cairo_t *cr, int page) {
	switch (page) {
	case P_ALARMS: return draw_alarms(cr);
	case P_TIMER: return draw_timer(cr);
	case P_WATCH: return draw_watch(cr);
	case P_WORLD: return draw_world(cr);
	case P_EDIT: return draw_edit(cr);
	case P_NEW_TIMER: return draw_new_timer(cr);
	case P_CITIES: return draw_cities(cr);
	case P_SETTINGS: return draw_settings(cr);
	case P_RING: return draw_ring(cr);
	}
	return 0;
}

static void overlay(int page) {
	if (wheel_page(page)) wheels_overlay();
	else if (page == P_WATCH) watch_overlay();
}

static void keyboard(bool on) {
	if (typing != on) zmc_keyboard(on);
	typing = on;
}

static void leave(int page) {
	keyboard(false);
	open_picker = 0;
	if (preview_tone >= 0) ask("preview stop"), preview_tone = -1;
	zmc_go(page, -1);
}

static void activate(int action, int arg) {
	if (action != ACT_LABEL && action != ACT_CITY_FIND && typing && action != ACT_CITY_PICK) keyboard(false);
	switch (action) {
	case ACT_ADD: edit_open(0); zmc_go(P_EDIT, 1); return;
	case ACT_EDIT: edit_open(arg); zmc_go(P_EDIT, 1); return;
	case ACT_SETTINGS: open_picker = 0; trouble[0] = 0; zmc_go(P_SETTINGS, 1); return;
	case ACT_ON:
		for (int i = 0; i < st.n_alarms; i++) {
			if (st.alarm[i].id == arg) ask("%s %d", st.alarm[i].on ? "off" : "on", arg);
		}
		break;
	case ACT_DAY: edit.days ^= 1 << arg; zmc_haptic("click"); break;
	case ACT_LABEL:
	case ACT_CITY_FIND: keyboard(true); break;
	case ACT_VIBRATE: edit.vibrate = !edit.vibrate; break;
	case ACT_TONE:
		if (arg < 0) open_picker = open_picker == action ? 0 : action;
		else {
			edit.tone = arg;
			open_picker = 0;
			if (ask("preview %d", arg)) preview_tone = arg;
		}
		break;
	case ACT_SNOOZE_LEN:
	case ACT_RING_LEN:
		if (arg < 0) open_picker = open_picker == action ? 0 : action;
		else {
			open_picker = 0;
			if (action == ACT_SNOOZE_LEN) edit.snooze = SNOOZES[arg];
			else ask("ringminutes %d", RINGS[arg]);
		}
		break;
	case ACT_SAVE: {
		char what[24] = "add";
		if (edit.id) snprintf(what, sizeof(what), "set %d", edit.id);
		if (!ask("%s %d:%02d %d %d %d %d %s", what, wheel_value(0), wheel_value(1), edit.days, edit.tone, edit.vibrate,
				edit.snooze, edit.label)) break;	/* it says why, and nothing typed is lost */
		zmc_haptic("click");
		refresh();
		leave(P_ALARMS);
		return;
	}
	case ACT_DELETE: if (!ask("delete %d", edit.id)) break; refresh(); leave(P_ALARMS); return;
	case ACT_CANCEL: trouble[0] = 0; leave(zmc.page == P_NEW_TIMER ? P_TIMER : P_ALARMS); return;
	case ACT_LOUDER: ask("louder %d", !st.louder); break;
	case ACT_TEST: ask("preview 0"); break;
	case ACT_TIMER_NEW:
		timer_label[0] = 0;
		wheels_place(3, (int[]){ 24, 60, 60 }, (int[]){ 0, 5, 0 }, (const char *const[]){ "hours", "minutes", "seconds" });
		zmc_go(P_NEW_TIMER, 1);
		return;
	case ACT_TIMER_START: {
		int s = wheel_value(0) * 3600 + wheel_value(1) * 60 + wheel_value(2);
		if (!ask("timer add %d %s", s, timer_label)) break;
		refresh();
		leave(P_TIMER);
		return;
	}
	case ACT_PRESET: ask("timer add %d", arg); break;
	case ACT_TIMER_TOGGLE:
		for (int i = 0; i < st.n_timers; i++) {
			if (st.timer[i].id == arg) ask("timer %s %d", st.timer[i].running ? "pause" : "resume", arg);
		}
		break;
	case ACT_TIMER_DELETE: ask("timer delete %d", arg); break;
	case ACT_WATCH_GO:
		if (watch.running) watch.before = watch_ms();
		else watch.since = boot_ms();
		watch.running = !watch.running;
		beat(watch.running);
		watch_file(true);
		zmc_haptic("click");
		break;
	case ACT_WATCH_LAP:
		if (watch.running) {
			if (watch.n_laps < MAX_LAPS) watch.lap[watch.n_laps++] = watch_ms();
		} else watch.before = watch.n_laps = 0;
		watch_file(true);
		break;
	case ACT_CITY_ADD: find[0] = 0; zones_load(); zmc_go(P_CITIES, 1); return;
	case ACT_CITY_PICK:
		if (n_cities < MAX_CITIES) {
			bool there = false;
			for (int i = 0; i < n_cities; i++) there |= !strcmp(city[i], zone[arg]);
			if (!there) snprintf(city[n_cities++], sizeof(city[0]), "%s", zone[arg]);
			cities_file(true);
		}
		leave(P_WORLD);
		return;
	case ACT_CITY: city_menu = arg; break;
	case ACT_MENU_CLOSE: city_menu = -1; break;
	case ACT_CITY_MENU:
		if (city_menu >= 0 && city_menu < n_cities) {
			memmove(city[city_menu], city[city_menu + 1], sizeof(city[0]) * (size_t)(n_cities - city_menu - 1));
			n_cities--;
			cities_file(true);
		}
		city_menu = -1;
		break;
	case ACT_RING_SNOOZE:
	case ACT_RING_STOP:
		/* (not by the finger that was already on the glass as it came up) */
		if (zmc.page == P_RING && zmc_now_ms() - ring_shown_at < 600) break;
		ask(action == ACT_RING_SNOOZE ? "snooze" : "dismiss");
		/* another may be due at the same time: this screen is then its own */
		refresh();
		ring_shown_at = zmc_now_ms();
		if (zmc.page != P_RING) break;
		if (!have || !st.ring_kind) {
			zmc_quit();
			return;
		}
		break;
	}
	refresh();
	zmc_redraw();
}

static void slide(int action, int percent, bool done) {
	if (action != ACT_VOLUME) return;
	st.volume = clampi(percent, 5, 100);
	if (done) {
		ask("volume %d", st.volume);
		ask("preview 0");	/* so that it can be heard */
		zmc_redraw();
	}
}

static void typed(const char *text) {
	char *to = zmc.page == P_CITIES ? find : zmc.page == P_NEW_TIMER ? timer_label : edit.label;
	size_t size = zmc.page == P_CITIES ? sizeof(find) : LABEL_LEN, n = strlen(to);
	if (!typing) return;
	if (!strcmp(text, "\n")) {
		keyboard(false);
	} else if (!strcmp(text, "\b")) {
		while (n && ((unsigned char)to[n - 1] & 0xc0) == 0x80) n--;
		if (n) to[n - 1] = 0;
	} else if (n + strlen(text) < size && (unsigned char)text[0] >= 32) strcat(to, text);
}

static bool back(void) {
	if (typing) {
		keyboard(false);
		zmc_redraw();
		return true;
	}
	if (city_menu >= 0) {
		city_menu = -1;
		zmc_redraw();
		return true;
	}
	switch (zmc.page) {
	case P_EDIT: case P_SETTINGS: trouble[0] = 0; leave(P_ALARMS); return true;
	case P_NEW_TIMER: leave(P_TIMER); return true;
	case P_CITIES: leave(P_WORLD); return true;
	case P_RING: return true;		/* only an answer closes it */
	}
	return false;
}

static void arrived(int page) {
	zmc_pivot_changed();
	refresh();
	(void)page;
}

static void tick(void) {
	static int64_t second;
	static uint32_t looked;
	bool turning = wheels_step(), counting = zmc.page == P_WATCH && watch.running && zmc.active && zmc_gpu_ready();
	bool fast = zmc.page != P_RING && (turning || counting);
	if (zmc.page != P_RING) beat(fast);
	if (fast) zmc_present();
	if (zmc_now_ms() - looked < 240 && fast) return;	/* the service: four times a second */
	looked = zmc_now_ms();
	int64_t now = time(NULL);
	if (now / 60 != second / 60) tzset();
	bool changed = refresh(), new_second = now != second, new_minute = now / 60 != second / 60;
	second = now;
	if (zmc.page == P_RING) {
		if (!have || !st.ring_kind) zmc_quit();
		else if (changed || new_minute) zmc_redraw();
		return;
	}
	bool counts = false;
	for (int i = 0; i < st.n_timers; i++) counts |= st.timer[i].running;
	bool idle = !zmc.touching && !zmc.anim_active;
	if (changed || new_minute || (idle && new_second && ((zmc.page == P_TIMER && counts) || (zmc.page == P_WATCH && watch.running))))
		zmc_redraw();
}

static const struct zmc_app app = {
	.app_id = "ztclock", .title = "Clock", .caps = "CLOCK", .render = render, .activate = activate, .slide = slide,
	.back = back, .arrived = arrived, .text = typed, .overlay = overlay, .touch = touch,
};
static const struct zmc_app ring_app = {
	.app_id = "ztalarm", .title = "Alarm", .caps = "", .render = render, .activate = activate, .back = back, .fixed = true,
};

static void made_up(void) {
	sample = have = true;
	st = (struct clock_state){ .volume = 80, .ring_minutes = 10, .louder = true };
	st.alarm[st.n_alarms++] = (struct alarm){ .id = 1, .hour = 7, .min = 30, .days = 62, .on = true, .snooze = 10, .label = "work", .vibrate = true };
	st.alarm[st.n_alarms++] = (struct alarm){ .id = 2, .hour = 9, .min = 15, .days = 65, .on = true, .snooze = 10 };
	st.alarm[st.n_alarms++] = (struct alarm){ .id = 3, .hour = 6, .min = 5, .snooze = 5, .label = "airport" };
	for (int i = 0; i < st.n_alarms; i++) alarm_plan(&st.alarm[i], wall_now());
	st.timer[st.n_timers++] = (struct timer){ .id = 4, .total = 600, .left = 383000, .label = "tea", .running = false };
	st.timer[st.n_timers++] = (struct timer){ .id = 5, .total = 5400, .running = true, .ends = boot_ms() + 4000000 };
	watch.before = 83450;
	watch.n_laps = 2;
	watch.lap[0] = 40120;
	watch.lap[1] = 71990;
	n_cities = 0;
	snprintf(city[n_cities++], 64, "Asia/Tokyo");
	snprintf(city[n_cities++], 64, "Europe/Paris");
	snprintf(city[n_cities++], 64, "Asia/Kolkata");
}

int main(int argc, char **argv) {
	if (argc >= 4 && !strcmp(argv[1], "--render")) {
		int page = atoi(argv[2]);
		made_up();
		if (page == P_EDIT) edit_open(1);
		if (page == P_NEW_TIMER) wheels_place(3, (int[]){ 24, 60, 60 }, (int[]){ 0, 5, 0 }, (const char *const[]){ "hours", "minutes", "seconds" });
		if (page == P_CITIES) zones_load();
		if (page == P_RING) st.ring_kind = 'a', st.ring_id = 1;
		return zmc_render_png(page == P_RING ? &ring_app : &app, page, 664, argv[3]);
	}
	if (argc >= 2 && !strcmp(argv[1], "--ring")) {
		refresh();
		if (!have || !st.ring_kind) return 0;
		setenv("ZTMETRO_NO_ENTRANCE", "1", 1);	/* (at once: no turnstile) */
		ring_shown_at = zmc_now_ms();
		zmc_every(300, tick);
		return zmc_run(&ring_app, P_RING);
	}
	refresh();
	if (!have && system("systemctl --user start ztos-alarmd.service >/dev/null 2>&1") == 0) {
		for (int i = 0; i < 20 && !have; i++) {
			usleep(25000);
			refresh();
		}
	}
	watch_file(false);
	cities_file(false);
	beat(false);
	return zmc_run(&app, argc >= 2 && !strcmp(argv[1], "--timer") ? P_TIMER : P_ALARMS);
}
