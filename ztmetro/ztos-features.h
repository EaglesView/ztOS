// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Feature flags: work that ships switched off until it is wanted.
 *
 * Each is one line of ~/.config/ztmetro/config, "feature_NAME = on"; a line
 * that is missing means off, and off means the shell behaves as it did before
 * the feature was there. Settings > developer tests has a switch for each, and
 * they take effect at once: whoever reads them does so again on SIGHUP.
 *
 * A new one is a line in the enum and a line in the table. When a feature is
 * no longer in question, take both out, with the tests of the flag.
 */
#ifndef ZTOS_FEATURES_H
#define ZTOS_FEATURES_H

#include <stdbool.h>
#include <string.h>

enum feature {
	FEATURE_LOCK_MEDIA,
	FEATURE_POWER_MENU,
	N_FEATURES
};

static const struct { const char *key, *name; } FEATURES[N_FEATURES] = {
	[FEATURE_LOCK_MEDIA] = { "feature_lock_media", "Music on the lock screen" },
	[FEATURE_POWER_MENU] = { "feature_power_menu", "Power menu (hold the key)" },
};

/* One "key = value" of the config file; false when it is not a feature's. */
static inline bool feature_set(bool *on, const char *key, const char *value) {
	for (int i = 0; i < N_FEATURES; i++) {
		if (strcmp(key, FEATURES[i].key) == 0) {
			on[i] = strcmp(value, "on") == 0 || strcmp(value, "1") == 0;
			return true;
		}
	}
	return false;
}

#endif
