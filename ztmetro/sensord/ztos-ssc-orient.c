// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Which edge of the phone is up, on phones whose sensors sit behind Qualcomm's sensor
 * core (the OnePlus 6). It takes the place of zrn-iio-orient, which ztmetro-session
 * starts with the session, so the sensors are awake from then on:
 *
 *   $XDG_RUNTIME_DIR/ztos-orientation	0 top, 90 right, 180 bottom, 270 left edge up,
 *					for apps (ztcamera, the gallery)
 *   ztmetro.ctl			"orientation N", for the shell, which follows it
 *					only with its `rotation` switch on
 *
 * The readings come from libssc's ssccli. With the screen off nobody asks and nothing
 * runs. --selftest reads "ms x y z" lines, in m/s2 as ssccli gives them, and prints
 * each decision.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define SSC		"/usr/local/lib/ztos-ssc"
#define TAU_MS		150.	/* the low-pass */
#define SETTLE_MS	350	/* a new edge must stay up this long */
#define REACH		33.	/* degrees from an edge's middle that still are that edge */
#define FLAT		0.94	/* more of gravity than this through the screen: lying down */

struct orient {
	double x, y, z, t;
	bool any;
	int now, next;		/* the edge up, and the one it may be going to */
	double since;
};

/* One reading; true when the edge changed. */
static bool orient_step(struct orient *o, double t, double x, double y, double z) {
	/* the sensor core's numbers are what gravity pulls, the other way round from
	 * Android's: upright reads y = -9.8 */
	x = -x;
	y = -y;
	z = -z;
	double k = o->any ? 1 - exp(-fmin(1000, fmax(1, t - o->t)) / TAU_MS) : 1;
	o->x += (x - o->x) * k;
	o->y += (y - o->y) * k;
	o->z += (z - o->z) * k;
	o->t = t;
	double g = sqrt(o->x * o->x + o->y * o->y + o->z * o->z);
	if (g < 6 || g > 14 || fabs(o->z) > FLAT * g) {
		o->next = -1;		/* thrown about, or flat: as it was */
		return false;
	}
	double angle = atan2(o->x, o->y) * 180 / M_PI;	/* 0 top, 90 right */
	int edge = ((int)lrint(angle / 90) + 4) % 4 * 90;
	double off = fabs(remainder(angle - edge, 360));
	if (off > REACH || (o->any && edge == o->now)) {
		o->next = -1;
		return false;
	}
	if (!o->any) {
		o->any = true;
		o->now = edge;
		o->next = -1;
		return true;
	}
	if (edge != o->next) {
		o->next = edge;
		o->since = t;
	}
	if (t - o->since < SETTLE_MS) {
		return false;
	}
	o->now = edge;
	o->next = -1;
	return true;
}

static double now_ms(void) {
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static bool screen_on(void) {
	glob_t g;
	bool on = true;
	if (glob("/sys/class/backlight/*/bl_power", 0, NULL, &g) == 0 && g.gl_pathc) {
		FILE *f = fopen(g.gl_pathv[0], "re");
		int v = 0;
		if (f) {
			on = fscanf(f, "%d", &v) != 1 || v == 0;
			fclose(f);
		}
	}
	globfree(&g);
	return on;
}

static bool tell_file(const char *dir, int edge) {
	char path[200], new[208];
	snprintf(path, sizeof(path), "%s/ztos-orientation", dir);
	snprintf(new, sizeof(new), "%s.new", path);
	FILE *f = fopen(new, "we");
	if (!f) {
		return false;
	}
	fprintf(f, "%d\n", edge);
	return fclose(f) == 0 && rename(new, path) == 0;
}

/* false while the shell is not listening yet */
static bool tell_shell(const char *dir, int edge) {
	char path[200], line[32];
	snprintf(path, sizeof(path), "%s/ztmetro.ctl", dir);
	int fd = open(path, O_WRONLY | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	int n = snprintf(line, sizeof(line), "orientation %d\n", edge);
	bool ok = write(fd, line, (size_t)n) == n;
	close(fd);
	return ok;
}

static pid_t child = -1;
static volatile sig_atomic_t ending;

static void end(int sig) {
	(void)sig;
	ending = 1;
}

static int reader_start(void) {
	int p[2];
	if (pipe2(p, O_CLOEXEC) != 0) {
		return -1;
	}
	child = fork();
	if (child == 0) {
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		dup2(p[1], 1);
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 2);
		setenv("LD_LIBRARY_PATH", SSC, 1);
		/* (line by line: into a pipe it writes in blocks otherwise) */
		execlp("stdbuf", "stdbuf", "-oL", SSC "/ssccli", "--sensor", "accelerometer",
			"--timeout", "1000000", (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	if (child < 0) {
		close(p[0]);
		return -1;
	}
	return p[0];
}

static void reader_stop(int *fd) {
	if (*fd >= 0) {
		close(*fd);
		*fd = -1;
	}
	if (child > 0) {
		kill(child, SIGTERM);
		for (int i = 0; waitpid(child, NULL, WNOHANG) == 0; i++) {
			if (i == 20) {
				kill(child, SIGKILL);
			}
			usleep(50000);
		}
		child = -1;
	}
}

int main(int argc, char **argv) {
	struct orient o = { .next = -1 };
	if (argc > 1 && !strcmp(argv[1], "--selftest")) {
		double t, x, y, z;
		while (scanf("%lf %lf %lf %lf", &t, &x, &y, &z) == 4) {
			if (orient_step(&o, t, x, y, z)) {
				printf("%.0f %d\n", t, o.now);
			}
		}
		return 0;
	}
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char run[64];
	if (!dir) {
		snprintf(run, sizeof(run), "/run/user/%u", (unsigned)getuid());
		dir = run;
	}
	struct sigaction a = { .sa_handler = end };
	sigaction(SIGTERM, &a, NULL);
	sigaction(SIGINT, &a, NULL);
	signal(SIGPIPE, SIG_IGN);

	int fd = -1;
	char line[512];
	size_t have = 0;
	double heard = 0, looked = -1e9, again = 0;
	bool on = false, untold = false;
	while (!ending) {
		double t = now_ms();
		if (t - looked > 900) {
			looked = t;
			on = screen_on();
			if (untold) {
				untold = !tell_shell(dir, o.now);
			}
		}
		/* quiet for long: it ended, or the sensor core was not ready yet */
		if (fd >= 0 && (!on || t - heard > 6000)) {
			reader_stop(&fd);
			again = now_ms() + (on ? 2000 : 0);
		}
		if (fd < 0 && on && t >= again) {
			fd = reader_start();
			heard = t;
			have = 0;
		}
		struct pollfd p = { .fd = fd, .events = POLLIN };
		if (poll(&p, 1, 1000) <= 0) {
			continue;
		}
		ssize_t n = read(fd, line + have, sizeof(line) - 1 - have);
		if (n <= 0) {
			reader_stop(&fd);
			again = now_ms() + 2000;
			continue;
		}
		have += (size_t)n;
		line[have] = 0;
		char *from = line, *nl;
		while ((nl = strchr(from, '\n'))) {
			*nl = 0;
			double x, y, z;
			const char *at = strstr(from, "X=");
			if (at && sscanf(at, "X=%lf Y=%lf Z=%lf", &x, &y, &z) == 3) {
				heard = now_ms();
				if (orient_step(&o, heard, x, y, z)) {
					tell_file(dir, o.now);
					untold = !tell_shell(dir, o.now);
				}
			}
			from = nl + 1;
		}
		have = strlen(from);
		memmove(line, from, have + 1);
		if (have > sizeof(line) - 64) {
			have = 0;
		}
	}
	reader_stop(&fd);
	return 0;
}
