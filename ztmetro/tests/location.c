#define _GNU_SOURCE
#include "../location.h"
#include <assert.h>

int main(void) {
	char home[] = "/tmp/ztos-location-test.XXXXXX", path[PATH_MAX];
	assert(mkdtemp(home) && !setenv("HOME", home, 1));
	assert(!chdir(home) && !mkdir(".config", 0700) && !mkdir(".config/ztmetro", 0700));
	assert(wifi_location_path(path));
	(void)wifi_location_available();
	assert(!wifi_location_enabled());
	assert(wifi_location_set(true) && wifi_location_enabled());
	assert(!chmod(path, 0644) && !wifi_location_enabled());
	assert(wifi_location_set(false) && !wifi_location_enabled());
	assert(!symlink("config", path) && !wifi_location_set(true));
	assert(!wifi_location_enabled());
	assert(!unlink(path) && !rmdir(".config/ztmetro") && !rmdir(".config"));
	assert(!chdir("/") && !rmdir(home));
	return 0;
}
