/* Superscan's handover of a link to the one that is open: browser/handover.h */
#include <assert.h>
#include "../browser/handover.h"

int main(void) {
	char dir[] = "/tmp/ztos-handover-XXXXXX", url[HANDOVER_URL], sock[128];
	assert(mkdtemp(dir));
	setenv("XDG_RUNTIME_DIR", dir, 1);
	snprintf(sock, sizeof(sock), "%s/superscan.sock", dir);

	assert(!handover_send("https://a.example/"));	/* none open */
	int fd = handover_listen();
	assert(fd >= 0);
	assert(handover_listen() < 0);			/* one takes them */
	assert(access(sock, F_OK) == 0);		/* and the other left its socket alone */

	/* two while it is paused: both are there, in order, when it goes on */
	assert(handover_send("https://duckduckgo.com/?q=caf%C3%A9+%27x%27"));
	assert(handover_send("https://b.example/"));
	assert(handover_next(fd, url) && !strcmp(url, "https://duckduckgo.com/?q=caf%C3%A9+%27x%27"));
	assert(handover_next(fd, url) && !strcmp(url, "https://b.example/"));
	assert(!handover_next(fd, url));

	close(fd);					/* a crash: the socket stays */
	assert(access(sock, F_OK) == 0);
	assert(!handover_send("https://a.example/"));
	fd = handover_listen();
	assert(fd >= 0 && handover_send("https://c.example/") && handover_next(fd, url));
	handover_end(fd);
	assert(access(sock, F_OK) != 0);

	unsetenv("XDG_RUNTIME_DIR");
	assert(!handover_send("https://a.example/") && handover_listen() < 0);
	rmdir(dir);
	puts("PASS: a link reaches the open Superscan, waits while it is paused, and a crash leaves nothing in the way");
	return 0;
}
