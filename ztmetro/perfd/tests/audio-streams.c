/* Which apps count as playing, from what pactl says. Run on the host:
 * cc -O2 -Wno-unused-parameter -o /tmp/audio-streams-test
 * ztmetro/perfd/tests/audio-streams.c && /tmp/audio-streams-test
 * No pactl runs and nothing is paused: its answers are written here, in the
 * shapes the phone's PipeWire gives, for three processes that only wait. */
#define _GNU_SOURCE
#include <glob.h>
#include <grp.h>
#include <unistd.h>
static int fake_glob(const char *, int, int (*)(const char *, int), glob_t *);
static void fake_globfree(glob_t *g) { }
static int fake_execv(const char *, char *const argv[]);
#define glob(...) fake_glob(__VA_ARGS__)
#define globfree fake_globfree
#define execv fake_execv
#define setgroups(n, list) 0
#define setgid(id) ((void)(id), 0)
#define setuid(id) 0
#include "../tickle.c"
#undef glob
#undef execv
#include <assert.h>

static char sinks[4096], sources[4096], clients[8192];

/* the session's sound server is there; no shell is there to be told of calls */
static int fake_glob(const char *pattern, int flags, int (*err)(const char *, int), glob_t *g) {
	static char *there[] = { "/", NULL };
	bool sound = strstr(pattern, "/pulse/native") != NULL;
	g->gl_pathc = sound;
	g->gl_pathv = there;
	return sound ? 0 : GLOB_NOMATCH;
}

static int fake_execv(const char *path, char *const argv[]) {
	assert(!strcmp(path, "/usr/bin/pactl") && !strcmp(argv[1], "-f") && !strcmp(argv[3], "list"));
	const char *say = !strcmp(argv[4], "sink-inputs") ? sinks :
		!strcmp(argv[4], "source-outputs") ? sources : clients;
	_exit(write(1, say, strlen(say)) < 0);
}

static pid_t waiting_process(void) {
	pid_t pid = fork();
	if (pid == 0) {
		alarm(30);
		pause();
		_exit(0);
	}
	assert(pid > 0);
	return pid;
}

static bool playing(int app) {
	for (int i = 0; i < n_apps; i++) {
		apps[i].audio = false;
	}
	waydroid.audio = false;
	audio_scan();
	return apps[app].audio;
}

#define STREAM(client, corked, props) "{\"index\":303,\"driver\":\"PipeWire\",\"client\":\"" client \
	"\",\"sink\":58,\"corked\":" corked ",\"properties\":{\"media.name\":\"a song\"" props "}}"

int main(void) {
	pid_t pid[3];
	n_apps = 3;
	for (int i = 0; i < 3; i++) {
		apps[i].pid = pid[i] = waiting_process();
	}
	snprintf(sources, sizeof(sources), "[]");
	/* client 32 is pipewire-pulse's, for the first app: PipeWire saw the sound
	 * server connect (this process stands for it), not the app; 302 speaks
	 * PipeWire itself; 303 is in a sandbox, with a process number of its own */
	snprintf(clients, sizeof(clients), "[{\"index\":32,\"driver\":\"PipeWire\",\"owner_module\":\"n/a\",\"properties\":"
		"{\"pipewire.sec.pid\":\"%d\",\"application.process.id\":\"%d\"}},"
		"{\"index\":302,\"properties\":{\"pipewire.sec.pid\":\"%d\",\"application.name\":\"mpv\",\"application.process.id\":\"%d\"}},"
		"{\"index\":303,\"properties\":{\"pipewire.sec.pid\":\"%d\",\"application.process.id\":\"999999999\"}},"
		"{\"index\":3,\"properties\":{}}]", getpid(), pid[0], pid[1], pid[1], pid[2]);

	/* the stream names its process, as through pipewire-pulse */
	snprintf(sinks, sizeof(sinks), "[" STREAM("32", "false", ",\"application.process.id\":\"%d\"") "]", pid[0]);
	assert(playing(0) && !apps[1].audio && !apps[2].audio);

	/* it does not: by its client, and only that client's app */
	snprintf(sinks, sizeof(sinks), "[" STREAM("302", "false", "") "]");
	assert(playing(1) && !apps[0].audio && !apps[2].audio);
	snprintf(sinks, sizeof(sinks), "[" STREAM("303", "false", "") "]");
	assert(playing(2) && !apps[0].audio && !apps[1].audio);

	/* both kinds at once, the unnamed one first */
	snprintf(sinks, sizeof(sinks), "[" STREAM("302", "false", "") ","
		STREAM("32", "false", ",\"application.process.id\":\"%d\"") "]", pid[0]);
	assert(playing(0) && apps[1].audio && !apps[2].audio);

	/* recording counts as playing does */
	snprintf(sinks, sizeof(sinks), "[]");
	snprintf(sources, sizeof(sources), "[" STREAM("302", "false", "") "]");
	assert(playing(1));
	snprintf(sources, sizeof(sources), "[]");

	/* a paused one does not, and holds its app for a while longer */
	snprintf(sinks, sizeof(sinks), "[" STREAM("302", "true", "") "]");
	apps[1].audio_until = 0;
	assert(!playing(1));
	apps[1].audio = true;
	audio_scan();
	assert(!apps[1].audio && apps[1].audio_until > now_ms() + AUDIO_HOLD_MS - 2000);

	/* a client that is gone, says nothing, or is not named: nobody plays */
	static const char *const odd[] = { "[" STREAM("999", "false", "") "]", "[" STREAM("3", "false", "") "]",
		"[" STREAM("n/a", "false", "") "]", "[]", "" };
	for (size_t i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) {
		snprintf(sinks, sizeof(sinks), "%s", odd[i]);
		assert(!playing(0) && !apps[1].audio && !apps[2].audio);
	}

	/* Android's stream stays known by its name */
	snprintf(sinks, sizeof(sinks), "[" STREAM("40", "false", ",\"application.name\":\"Waydroid\",\"application.process.id\":\"1037\"") "]");
	assert(!playing(0) && waydroid.audio);

	for (int i = 0; i < 3; i++) {
		kill(pid[i], SIGKILL);
		waitpid(pid[i], NULL, 0);
	}
	puts("Playing apps are found by their streams and their streams' clients");
	return 0;
}
