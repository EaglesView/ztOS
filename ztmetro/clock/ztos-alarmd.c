// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztos-alarmd: keeps the alarms and timers, and rings.
 *
 * It is a service and not the Clock app, because the shell freezes apps that are
 * not in front, and an app can be closed. The app, the shell's keys and anything
 * else ask it over a socket; "ztos-alarm" is the same program as a command:
 *
 *	ztos-alarm state
 *	ztos-alarm add 7:30 DAYS TONE VIBRATE SNOOZE LABEL	DAYS: 62 weekdays, 0 once
 *	ztos-alarm timer add 600 tea
 *	ztos-alarm dismiss | snooze
 *
 * An alarm's time is moved on only once it has been answered, so one that was
 * ringing when the service or the phone went down rings again when it is back.
 *
 * The sound goes straight to the phone's speaker with a level of its own, past
 * the volume of media (ztos-soundd's output) and the ringer's.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <pulse/simple.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/timerfd.h>

#include "alarms.h"
#include "tones.h"
#include "../core/zrnvibe.h"

#define TIMER_RINGS_MS	(5 * 60000)
#define GIVES_UP	3	/* rings unanswered this often, and then it was missed */
#define SOFT_MS		25000	/* from soft to its full level */

static struct clock_state st;
static int64_t ring_since, preview_until;
static bool quiet_ring;		/* a call is on: no screen, and softly */
static pid_t vibe_pid;
static volatile sig_atomic_t stopping;

static void stop_signal(int number) { (void)number; stopping = 1; }

/* A child inherits what is blocked, and could then not be told to stop. */
static void unblocked(bool on) {
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	pthread_sigmask(on ? SIG_UNBLOCK : SIG_BLOCK, &set, NULL);
}

/* The motor's process, gone within a third of a second whatever it is at. */
static void vibe_end(void) {
	if (vibe_pid <= 0) return;
	kill(vibe_pid, SIGTERM);
	for (int i = 0; i < 60; i++) {
		if (waitpid(vibe_pid, NULL, WNOHANG) != 0) {
			vibe_pid = 0;
			return;
		}
		usleep(5000);
	}
	kill(vibe_pid, SIGKILL);
	waitpid(vibe_pid, NULL, 0);
	vibe_pid = 0;
}

static void say(const char *format, ...) {
	va_list args;
	va_start(args, format);
	vfprintf(stderr, format, args);
	va_end(args);
	fputc('\n', stderr);
}

/* ---- the shell ---- */

static void shell_tell(const char *line) {
	char path[256], text[400];
	const char *run = getenv("XDG_RUNTIME_DIR");
	snprintf(path, sizeof(path), "%s/ztmetro.ctl", run ? run : "/nowhere");
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		say("the shell is not there for: %s", line);
		return;
	}
	int n = snprintf(text, sizeof(text), "%s\n", line);
	if (write(fd, text, (size_t)n) != n) say("the shell did not take: %s", line);
	close(fd);
}

static void notify(const char *title, const char *text) {
	char line[300];
	snprintf(line, sizeof(line), "notify Clock|%s|%s", title, text);
	shell_tell(line);
}

static bool in_call(void) {
	char line[128];
	bool on = false;
	FILE *f = fopen("/run/ztoscorenetworking/status", "r");
	while (f && fgets(line, sizeof(line), f)) {
		if (!strncmp(line, "call=", 5)) on = line[5] && line[5] != '\n' && strncmp(line + 5, "idle", 4) && strncmp(line + 5, "none", 4);
	}
	if (f) fclose(f);
	return on;
}

/* ---- the file ---- */

static bool keep(void) {
	char path[400], part[410], folder[400];
	clock_path(path, sizeof(path), "state");
	snprintf(part, sizeof(part), "%s.part", path);
	snprintf(folder, sizeof(folder), "%s", path);
	for (char *p = folder + 1; (p = strchr(p, '/')); p++) {
		*p = 0;
		mkdir(folder, 0700);
		*p = '/';
	}
	struct clock_state file = st;
	file.ring_kind = 0;
	FILE *f = fopen(part, "w");
	bool ok = f != NULL;
	if (f) {
		state_write(f, &file);
		ok = fflush(f) == 0 && fsync(fileno(f)) == 0;
		ok = fclose(f) == 0 && ok;
	}
	if (ok) ok = rename(part, path) == 0;
	if (!ok) say("could not save %s: %s", path, strerror(errno));
	return ok;
}

static void load(void) {
	char path[400], bad[410], boot[40] = "-";
	clock_path(path, sizeof(path), "state");
	FILE *f = fopen(path, "r");
	bool whole = false;
	if (f) {
		whole = state_read(f, &st);
		fclose(f);
		if (!whole) {
			snprintf(bad, sizeof(bad), "%s.bad", path);
			say("%s is not whole: kept as %s, and what could be read is used", path, bad);
			rename(path, bad);
		}
	} else {
		st = (struct clock_state){ .volume = 80, .ring_minutes = 10, .louder = true };
	}
	st.ring_kind = 0;
	f = fopen("/proc/sys/kernel/random/boot_id", "r");
	if (f) {
		if (fscanf(f, "%39s", boot) != 1) snprintf(boot, sizeof(boot), "-");
		fclose(f);
	}
	if (strcmp(boot, st.boot)) {	/* the phone was restarted: timers go on by the clock */
		int64_t now = boot_ms(), wall = (int64_t)time(NULL) * 1000;
		for (int i = 0; i < st.n_timers; i++) {
			if (st.timer[i].running) st.timer[i].ends = now + st.timer[i].ends_wall - wall;
		}
		snprintf(st.boot, sizeof(st.boot), "%s", boot);
	}
}

/* ---- sound ---- */

static struct {
	pthread_t thread;
	bool running;
	atomic_bool stop;
	int tone;
	atomic_int percent;
	bool soft;
} sound;

/* The phone's own speaker, not what media plays through, so that neither its
 * volume nor headphones left plugged in keep an alarm from being heard. */
static void find_speaker(char *out, size_t size) {
	const char *set = getenv("ZTOS_ALARM_SINK");
	char line[400], first[200] = "";
	out[0] = 0;
	if (set && set[0]) {
		snprintf(out, size, "%s", set);
		return;
	}
	FILE *p = popen("timeout -k 1 3 pactl list short sinks 2>/dev/null", "re");
	while (p && fgets(line, sizeof(line), p)) {
		char name[200];
		if (sscanf(line, "%*s %199s", name) != 1 || strncmp(name, "alsa_output", 11)) continue;
		if (strcasestr(name, "speaker")) {
			snprintf(out, size, "%s", name);
		} else if (!first[0]) snprintf(first, sizeof(first), "%s", name);
	}
	if (p) pclose(p);
	if (!out[0]) snprintf(out, size, "%s", first);
}

static int sink_percent(const char *sink) {
	char command[320], line[300];
	int percent = -1;
	snprintf(command, sizeof(command), "timeout -k 1 3 pactl get-sink-volume '%s' 2>/dev/null", sink);
	FILE *p = popen(command, "re");
	while (p && fgets(line, sizeof(line), p)) {
		char *at = strchr(line, '%');
		if (!at || percent >= 0) continue;
		while (at > line && isdigit((unsigned char)at[-1])) at--;
		percent = atoi(at);
	}
	if (p) pclose(p);
	return percent;
}

static void sink_set(const char *sink, int percent) {
	char command[400];
	snprintf(command, sizeof(command), "timeout -k 1 3 pactl set-sink-mute '%s' 0; timeout -k 1 3 pactl set-sink-volume '%s' %d%%",
		sink, sink, percent);
	if (system(command)) say("could not set the volume of %s", sink);
}

static bool safe_name(const char *s) {
	return s[0] && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:") == strlen(s);
}

static void *sound_run(void *arg) {
	(void)arg;
	int frames = 0, at = 0, error = 0, failures = 0;
	int16_t *loop = tone_make(sound.tone, &frames), block[1200];
	char sink[200];
	find_speaker(sink, sizeof(sink));
	int was = safe_name(sink) ? sink_percent(sink) : -1, base = 100;
	if (was >= 0) {
		base = was > sound.percent ? was : sound.percent;
		if (base > 100) base = 100;
		if (was < base) sink_set(sink, base);	/* (no sound engine: this is media's volume, too) */
	}
	int64_t begun = boot_ms();
	pa_simple *out = NULL;
	pa_sample_spec spec = { .format = PA_SAMPLE_S16LE, .rate = TONE_RATE, .channels = 1 };
	pa_buffer_attr attr = { .maxlength = (uint32_t)-1, .tlength = TONE_RATE / 5 * 2, .prebuf = (uint32_t)-1,
		.minreq = (uint32_t)-1, .fragsize = (uint32_t)-1 };
	while (loop && !sound.stop) {
		if (!out) {
			/* the speaker by name; if that fails, whatever there is
			 * (but never aloud when it is being tried: ZTOS_ALARM_SINK) */
			const char *dev = sink[0] && (failures % 2 == 0 || getenv("ZTOS_ALARM_SINK")) ? sink : NULL;
			out = pa_simple_new(NULL, "ztOS Clock", PA_STREAM_PLAYBACK, dev, "Alarm", &spec, NULL, &attr, &error);
			if (!out) {
				if (failures++ < 5) say("no sound through %s: error %d, trying again", dev ? dev : "the default", error);
				for (int i = 0; i < 10 && !sound.stop; i++) usleep(50000);
				continue;
			}
			say("sounding %s through %s at %d%%", TONES[sound.tone], dev ? dev : "the default", (int)sound.percent);
		}
		double soft = !sound.soft ? 1 : 0.35 + 0.65 * fmin(1, (double)(boot_ms() - begun) / SOFT_MS);
		double gain = pow(fmin(1, sound.percent * soft / base), 3);	/* as the sound server's own volumes go */
		for (int i = 0; i < 1200; i++) {
			block[i] = (int16_t)lround(loop[at] * gain);
			at = (at + 1) % frames;
		}
		if (pa_simple_write(out, block, sizeof(block), &error) < 0) {
			say("the sound broke off: error %d", error);
			pa_simple_free(out);
			out = NULL;
			failures++;
		}
	}
	if (out) {
		pa_simple_flush(out, &error);
		pa_simple_free(out);
	}
	if (was >= 0 && was < base) sink_set(sink, was);
	free(loop);
	return NULL;
}

static void sound_stop(void) {
	if (!sound.running) return;
	sound.stop = true;
	pthread_join(sound.thread, NULL);
	sound.running = false;
}

static void sound_start(int tone, int percent, bool soft) {
	sound_stop();
	sound.stop = false;
	sound.tone = tone;
	sound.percent = percent;
	sound.soft = soft;
	sound.running = pthread_create(&sound.thread, NULL, sound_run, NULL) == 0;
}

/* ---- ringing ---- */

static struct alarm *alarm_of(int id) {
	for (int i = 0; i < st.n_alarms; i++) if (st.alarm[i].id == id) return &st.alarm[i];
	return NULL;
}

static struct timer *timer_of(int id) {
	for (int i = 0; i < st.n_timers; i++) if (st.timer[i].id == id) return &st.timer[i];
	return NULL;
}

static void timer_drop(int id) {
	for (int i = 0; i < st.n_timers; i++) {
		if (st.timer[i].id == id) {
			memmove(&st.timer[i], &st.timer[i + 1], sizeof(st.timer[0]) * (size_t)(st.n_timers - i - 1));
			st.n_timers--;
			return;
		}
	}
}

static void ring_begin(char kind, int id) {
	struct alarm *a = kind == 'a' ? alarm_of(id) : NULL;
	sound_stop();
	preview_until = 0;
	st.ring_kind = kind;
	st.ring_id = id;
	ring_since = boot_ms();
	quiet_ring = in_call();
	say("ringing: %s %d%s", a ? "alarm" : "timer", id, quiet_ring ? " (softly: a call is on)" : "");
	/* the motor first: it forks, which a thread making sound must not see
	 * (ZTOS_ALARM_SINK is for trying it unheard, so without the motor) */
	unblocked(true);
	if ((!a || a->vibrate) && !getenv("ZTOS_ALARM_SINK")) vibe_pid = vibe_start("long", NULL, false);
	unblocked(false);
	sound_start(a ? a->tone : 2, quiet_ring ? st.volume * 4 / 10 : st.volume, st.louder && a && !quiet_ring);
	if (quiet_ring) notify(a ? "Alarm" : "Timer", a ? a->label : "The time is up");
	else shell_tell("alarm_screen");
}

static void ring_end(void) {
	if (!st.ring_kind) return;
	st.ring_kind = 0;
	vibe_end();
	sound_stop();
	shell_tell("alarm_screen end");
}

static void missed(const struct alarm *a) {
	char title[32];
	snprintf(title, sizeof(title), "Missed alarm %02d:%02d", a->hour, a->min);
	say("missed: alarm %d", a->id);
	notify(title, a->label);
}

static void answer(bool snooze, int minutes, bool nobody) {
	int64_t now = time(NULL);
	if (st.ring_kind == 'a') {
		struct alarm *a = alarm_of(st.ring_id);
		if (a && nobody && ++a->tries >= GIVES_UP) {
			missed(a);
			snooze = false;
		}
		if (a && snooze) a->snoozed = now + (minutes > 0 ? minutes : a->snooze) * 60;
		else if (a) alarm_done(a, now);
	} else if (st.ring_kind == 't') {
		struct timer *t = timer_of(st.ring_id);
		if (t && snooze) {	/* one minute more */
			t->ends = boot_ms() + 60000 * (minutes > 0 ? minutes : 1);
			t->ends_wall = now * 1000 + 60000 * (minutes > 0 ? minutes : 1);
		} else {
			if (t && nobody) notify("Timer", t->label[0] ? t->label : "The time was up");
			timer_drop(st.ring_id);
		}
	} else return;
	say(snooze ? "snoozed" : nobody ? "nobody answered" : "dismissed");
	ring_end();
	keep();
}

/* What is due now rings, one at a time; what was due long ago is told. */
static void look(void) {
	int64_t now = time(NULL), ms = boot_ms();
	bool changed = false;
	if (st.ring_kind) {
		if (!quiet_ring && in_call()) {		/* a call came: not into it, and again soon */
			say("a call came");
			answer(true, 2, false);
			return;
		}
		int64_t for_ms = st.ring_kind == 't' ? TIMER_RINGS_MS : (int64_t)st.ring_minutes * 60000;
		if (ms - ring_since >= for_ms) answer(st.ring_kind == 'a', 0, true);
	}
	for (int i = 0; i < st.n_alarms && !st.ring_kind; i++) {
		struct alarm *a = &st.alarm[i];
		int64_t due = alarm_due(a);
		if (!due || due > now) continue;
		if (now - due > LATE_S) {
			missed(a);
			alarm_done(a, now);
			changed = true;
		} else ring_begin('a', a->id);
	}
	for (int i = 0; i < st.n_timers && !st.ring_kind; i++) {
		struct timer *t = &st.timer[i];
		if (t->running && t->ends <= ms) {
			if (ms - t->ends > LATE_S * 1000) {
				notify("Timer", t->label[0] ? t->label : "The time was up while the phone was off");
				timer_drop(t->id);
				i--;
				changed = true;
			} else ring_begin('t', t->id);
		}
	}
	if (preview_until && ms >= preview_until) {
		preview_until = 0;
		if (!st.ring_kind) sound_stop();
	}
	if (changed) keep();
}

/* The clock was set or the time zone changed: everything not yet due anew. */
static void plan_again(void) {
	int64_t now = time(NULL);
	for (int i = 0; i < st.n_alarms; i++) {
		struct alarm *a = &st.alarm[i];
		if (!a->on || a->snoozed || (st.ring_kind == 'a' && st.ring_id == a->id)) continue;
		if (a->next && a->next <= now) continue;	/* passed meanwhile: look() has it */
		a->next = alarm_next(a->hour, a->min, a->days, now, a->rung_day);
	}
	keep();
}

/* ---- requests ---- */

static char reply[60000];

static bool parse_alarm(const char *text, struct alarm *a) {
	int days, tone, vibrate, snooze, used = 0;
	if (sscanf(text, "%d:%d%n", &a->hour, &a->min, &used) != 2 || a->hour < 0 || a->hour > 23 || a->min < 0 || a->min > 59) return false;
	text += used;
	if (*text && *text != ' ') return false;
	used = 0;
	if (sscanf(text, "%d %d %d %d%n", &days, &tone, &vibrate, &snooze, &used) == 4 && used) {
		if (days < 0 || days > EVERY_DAY || tone < 0 || tone >= N_TONES || snooze < 1 || snooze > 60) return false;
		a->days = days;
		a->tone = tone;
		a->vibrate = vibrate != 0;
		a->snooze = snooze;
		text += used;
	}
	label_set(a->label, text);
	return true;
}

static const char *request(char *line) {
	int id = 0, n = 0, used = 0;
	int64_t now = time(NULL);
	line[strcspn(line, "\r\n")] = 0;
	if (!strcmp(line, "state")) {
		FILE *f = fmemopen(reply, sizeof(reply), "w");
		if (!f) return "error memory";
		state_write(f, &st);
		fclose(f);
		return reply;
	}
	if (!strncmp(line, "add ", 4)) {
		struct alarm a = { .on = true, .vibrate = true, .snooze = 10 };
		if (!parse_alarm(line + 4, &a)) return "error add HH:MM [DAYS TONE VIBRATE SNOOZE] [LABEL]";
		if (st.n_alarms >= MAX_ALARMS) return "error there are too many alarms";
		a.id = ++st.last_id;
		alarm_plan(&a, now);
		st.alarm[st.n_alarms++] = a;
		snprintf(reply, sizeof(reply), "ok %d %lld", a.id, (long long)a.next);
	} else if (sscanf(line, "set %d %n", &id, &used) == 1 && used) {
		struct alarm *a = alarm_of(id), b;
		if (!a) return "error no such alarm";
		b = *a;
		if (!parse_alarm(line + used, &b)) return "error set ID HH:MM [DAYS TONE VIBRATE SNOOZE] [LABEL]";
		if (st.ring_kind == 'a' && st.ring_id == id) ring_end();
		b.on = true;
		b.rung_day = 0;
		alarm_plan(&b, now);
		*a = b;
		snprintf(reply, sizeof(reply), "ok %d %lld", id, (long long)a->next);
	} else if (sscanf(line, "on %d", &id) == 1 || sscanf(line, "off %d", &id) == 1) {
		struct alarm *a = alarm_of(id);
		if (!a) return "error no such alarm";
		if (st.ring_kind == 'a' && st.ring_id == id) ring_end();
		a->on = line[1] == 'n';
		a->rung_day = 0;
		alarm_plan(a, now);
		snprintf(reply, sizeof(reply), "ok %d %lld", id, (long long)a->next);
	} else if (sscanf(line, "delete %d", &id) == 1) {
		struct alarm *a = alarm_of(id);
		if (!a) return "error no such alarm";
		if (st.ring_kind == 'a' && st.ring_id == id) ring_end();
		memmove(a, a + 1, sizeof(*a) * (size_t)(&st.alarm[st.n_alarms] - a - 1));
		st.n_alarms--;
		snprintf(reply, sizeof(reply), "ok");
	} else if (sscanf(line, "timer add %d%n", &n, &used) == 1 && used) {
		if (n < 1 || n > TIMER_MAX_S) return "error a timer is 1 second to 100 hours";
		if (st.n_timers >= MAX_TIMERS) return "error there are too many timers";
		struct timer t = { .id = ++st.last_id, .total = n, .running = true };
		t.ends = boot_ms() + (int64_t)n * 1000;
		t.ends_wall = now * 1000 + (int64_t)n * 1000;
		label_set(t.label, line + used);
		st.timer[st.n_timers++] = t;
		snprintf(reply, sizeof(reply), "ok %d", t.id);
	} else if (sscanf(line, "timer pause %d", &id) == 1 || sscanf(line, "timer resume %d", &id) == 1 ||
			sscanf(line, "timer restart %d", &id) == 1 || sscanf(line, "timer delete %d", &id) == 1) {
		struct timer *t = timer_of(id);
		char what = line[6] == 'r' && line[8] == 's' && line[9] == 't' ? 's' : line[6];
		if (!t) return "error no such timer";
		if (st.ring_kind == 't' && st.ring_id == id) ring_end();
		int64_t ms = boot_ms();
		if (what == 'p' && t->running) {
			t->left = t->ends > ms ? t->ends - ms : 0;
			t->running = false;
		} else if (what == 's' || (what == 'r' && !t->running)) {
			int64_t left = what == 's' ? (int64_t)t->total * 1000 : t->left;
			t->running = true;
			t->ends = ms + left;
			t->ends_wall = now * 1000 + left;
		} else if (what == 'd') timer_drop(id);
		snprintf(reply, sizeof(reply), "ok");
	} else if (!strcmp(line, "dismiss") || !strncmp(line, "snooze", 6)) {
		if (!st.ring_kind) return "error nothing is ringing";
		sscanf(line, "snooze %d", &n);
		answer(line[0] == 's', clampi(n, 0, 60), false);
		return "ok";
	} else if (sscanf(line, "volume %d", &n) == 1) {
		st.volume = clampi(n, 5, 100);		/* (never silent: an alarm that cannot be heard is none) */
		if (sound.running) sound.percent = st.volume;
		snprintf(reply, sizeof(reply), "ok %d", st.volume);
	} else if (sscanf(line, "ringminutes %d", &n) == 1) {
		st.ring_minutes = clampi(n, 1, 60);
		snprintf(reply, sizeof(reply), "ok %d", st.ring_minutes);
	} else if (sscanf(line, "louder %d", &n) == 1) {
		st.louder = n != 0;
		snprintf(reply, sizeof(reply), "ok");
	} else if (!strcmp(line, "preview stop")) {
		if (preview_until && !st.ring_kind) sound_stop();
		preview_until = 0;
		return "ok";
	} else if (sscanf(line, "preview %d", &n) == 1 && n >= 0 && n < N_TONES) {
		if (st.ring_kind) return "error it is ringing";
		if (!preview_until || sound.tone != n) sound_start(n, st.volume, false);
		preview_until = boot_ms() + 4000;
		return "ok";
	} else return "error what?";
	if (!keep()) return "error it could not be saved";
	return reply;
}

/* ---- the loop ---- */

/* A timer that wakes a sleeping phone, if this program may; else a plain one. */
static int timer_open(clockid_t wakes, clockid_t plain) {
	int fd = timerfd_create(wakes, TFD_NONBLOCK | TFD_CLOEXEC);
	if (fd >= 0) return fd;
	say("timers will not wake a sleeping phone: %s", strerror(errno));
	return timerfd_create(plain, TFD_NONBLOCK | TFD_CLOEXEC);
}

static void timers_set(int wall, int boot) {
	int64_t first = 0, soonest = 0, ms = boot_ms();
	if (!st.ring_kind) {
		for (int i = 0; i < st.n_alarms; i++) {
			int64_t due = alarm_due(&st.alarm[i]);
			if (due && (!first || due < first)) first = due;
		}
		for (int i = 0; i < st.n_timers; i++) {
			if (st.timer[i].running && (!soonest || st.timer[i].ends < soonest)) soonest = st.timer[i].ends;
		}
	} else soonest = ring_since + (st.ring_kind == 't' ? TIMER_RINGS_MS : (int64_t)st.ring_minutes * 60000);
	if (preview_until && (!soonest || preview_until < soonest)) soonest = preview_until;
	if (soonest && soonest <= ms) soonest = ms + 1;
	/* always armed, if only for years ahead: setting the clock is then told */
	struct itimerspec w = { .it_value.tv_sec = (time_t)(first ? first : time(NULL) + 1000000000) };
	struct itimerspec b = { .it_value = { (time_t)(soonest / 1000), (long)(soonest % 1000) * 1000000 } };
	if (timerfd_settime(wall, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &w, NULL) && errno != ECANCELED)
		say("could not set the alarm timer: %s", strerror(errno));
	if (timerfd_settime(boot, TFD_TIMER_ABSTIME, &b, NULL)) say("could not set the timer: %s", strerror(errno));
}

static int serve(void) {
	struct sockaddr_un at = { 0 };
	int listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	char lock[400];
	if (!alarm_address(&at)) {
		say("no XDG_RUNTIME_DIR");
		return 1;
	}
	snprintf(lock, sizeof(lock), "%s.lock", at.sun_path);
	int held = open(lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (held < 0 || flock(held, LOCK_EX | LOCK_NB)) {
		say("already running");
		return 1;
	}
	unlink(at.sun_path);
	umask(077);
	if (bind(listener, (struct sockaddr *)&at, sizeof(at)) || listen(listener, 8)) {
		say("%s: %s", at.sun_path, strerror(errno));
		return 1;
	}
	/* taken only while waiting below; what is started gets them unblocked (unblocked()) */
	struct sigaction act = { .sa_handler = stop_signal };
	sigset_t waiting;
	sigaction(SIGTERM, &act, NULL);
	sigaction(SIGINT, &act, NULL);
	sigprocmask(SIG_SETMASK, NULL, &waiting);
	sigdelset(&waiting, SIGTERM);
	sigdelset(&waiting, SIGINT);
	sigset_t held_back;
	sigemptyset(&held_back);
	sigaddset(&held_back, SIGTERM);
	sigaddset(&held_back, SIGINT);
	sigprocmask(SIG_BLOCK, &held_back, NULL);
	int wall = timer_open(CLOCK_REALTIME_ALARM, CLOCK_REALTIME);
	int boot = timer_open(CLOCK_BOOTTIME_ALARM, CLOCK_BOOTTIME);
	int zone = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
	inotify_add_watch(zone, "/etc", IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE);
	load();
	keep();
	say("%d alarms, %d timers", st.n_alarms, st.n_timers);
	while (!stopping) {
		look();
		timers_set(wall, boot);
		struct pollfd p[] = { { listener, POLLIN, 0 }, { wall, POLLIN, 0 },
			{ boot, POLLIN, 0 }, { zone, POLLIN, 0 } };
		/* (a minute at most: whatever a timer might miss is seen then) */
		struct timespec minute = { .tv_sec = st.ring_kind ? 1 : 60 };
		if (ppoll(p, 4, &minute, &waiting) < 0) {
			if (errno == EINTR) continue;
			return 1;
		}
		uint64_t times;
		if (p[1].revents && read(wall, &times, sizeof(times)) < 0 && errno == ECANCELED) {
			say("the clock was set");
			plan_again();
		}
		if (p[2].revents && read(boot, &times, sizeof(times)) < 0) continue;
		if (p[3].revents) {
			char events[4096] __attribute__((aligned(8)));
			ssize_t n = read(zone, events, sizeof(events));
			bool moved = false;
			for (ssize_t i = 0; i < n;) {
				struct inotify_event *e = (struct inotify_event *)(events + i);
				if (e->len && !strcmp(e->name, "localtime")) moved = true;
				i += (ssize_t)(sizeof(*e) + e->len);
			}
			if (moved) {
				say("the time zone changed");
				tzset();
				plan_again();
			}
		}
		if (p[0].revents) {
			int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
			struct timeval wait = { .tv_usec = 300000 };
			char line[400];
			if (fd < 0) continue;
			setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
			setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof(wait));
			ssize_t n = recv(fd, line, sizeof(line) - 1, 0);
			if (n > 0) {
				line[n] = 0;
				const char *back = request(line);
				if (send(fd, back, strlen(back), MSG_NOSIGNAL) < 0) say("an answer was not taken: %s", strerror(errno));
			}
			close(fd);
		}
	}
	/* going down with something ringing: it is still due, and rings again */
	vibe_end();
	sound_stop();
	unlink(at.sun_path);
	return 0;
}

int main(int argc, char **argv) {
	const char *name = strrchr(argv[0], '/');
	name = name ? name + 1 : argv[0];
	if (strcmp(name, "ztos-alarm") && argc < 2) return serve();
	char line[400] = "", back[60000];
	size_t n = 0;
	for (int i = 1; i < argc && n < sizeof(line); i++) n += (size_t)snprintf(line + n, sizeof(line) - n, "%s%s", i > 1 ? " " : "", argv[i]);
	if (!line[0]) snprintf(line, sizeof(line), "state");
	if (!alarm_ask(line, back, sizeof(back))) {
		fprintf(stderr, "ztos-alarmd is not running\n");
		return 2;
	}
	puts(back);
	return !strncmp(back, "error", 5);
}
