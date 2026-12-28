// SPDX-License-Identifier: GPL-2.0-or-later
/* Settings > applications > default apps: which app opens web links, music,
 * photos... (../default-apps.h keeps the choice). Included by ztsettings.c. */
#include "../default-apps.h"

#define DEF_MAX 24
static struct {
	GAppInfo *apps[DEF_MAX];
	const char *names[DEF_MAX + 1];	/* what the picker lists: "ask every time" or "not chosen yet" may be first */
	int n, first, selected;		/* first: where the apps start in names */
} def_rows[N_DEF_KINDS];
static char def_error[200];

static void def_load(void) {
	for (int k = 0; k < N_DEF_KINDS; k++) {
		const struct def_kind *kind = &DEF_KINDS[k];
		for (int i = 0; i < def_rows[k].n; i++) g_object_unref(def_rows[k].apps[i]);
		memset(&def_rows[k], 0, sizeof(def_rows[k]));
		if (kind->ask) def_rows[k].names[def_rows[k].first++] = "ask every time";
		GAppInfo *now = def_chosen(kind->types[0]);
		if (!now && !kind->ask) now = g_app_info_get_default_for_type(kind->types[0], FALSE);
		GList *apps = def_apps(kind);
		/* (one app and nothing chosen: it is the one that opens these) */
		if (!now && !kind->ask && apps && apps->next) def_rows[k].names[def_rows[k].first++] = "not chosen yet";
		for (GList *it = apps; it && def_rows[k].n < DEF_MAX; it = it->next) {
			int at = def_rows[k].n++;
			def_rows[k].apps[at] = g_object_ref(it->data);
			def_rows[k].names[def_rows[k].first + at] = g_app_info_get_display_name(it->data);
			const char *id = g_app_info_get_id(it->data), *is = now ? g_app_info_get_id(now) : NULL;
			if (id && is && !strcmp(id, is)) def_rows[k].selected = def_rows[k].first + at;
		}
		g_list_free_full(apps, g_object_unref);
		if (now) g_object_unref(now);
	}
}

static void def_pick(int k, int option) {
	if (k < 0 || k >= N_DEF_KINDS || option < 0 || option >= def_rows[k].first + def_rows[k].n) return;
	GError *error = NULL;
	def_error[0] = 0;
	if (!def_choose(&DEF_KINDS[k], option < def_rows[k].first ? NULL : def_rows[k].apps[option - def_rows[k].first], &error))
		snprintf(def_error, sizeof(def_error), "Could not save the choice: %s", error ? error->message : "unknown error");
	g_clear_error(&error);
	def_load();
}

static double draw_defaults(cairo_t *cr) {
	double y = zmc_header(cr, "default apps");
	cairo_set_source_rgb(cr, .6, .6, .6);
	y += zmc_text(cr, "Choose what opens links and files. In Files, hold a file to open it with another app.",
		FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	if (def_error[0]) y += zmc_text(cr, def_error, FONT_REGULAR, 14, MARGIN, y, zmc.width - 2 * MARGIN) + 20;
	for (int k = 0; k < N_DEF_KINDS; k++) {
		if (!def_rows[k].n) {
			y = zmc_field(cr, y, DEF_KINDS[k].name, "no app for this yet");
			continue;
		}
		y = picker(cr, y, DEF_KINDS[k].name, def_rows[k].names, def_rows[k].first + def_rows[k].n,
			def_rows[k].selected, ACT_DEFAULT_APP + k);
	}
	return y + 20;
}
