/* default-apps.h, on made-up apps in a home of its own: make check-defaults */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "../default-apps.h"

static char *home, *list;

static void app(const char *id, const char *name, const char *types, const char *more) {
	char *path = g_strdup_printf("%s/data/applications/%s.desktop", home, id);
	char *text = g_strdup_printf("[Desktop Entry]\nType=Application\nName=%s\nExec=true %%u\nMimeType=%s\n%s", name, types, more);
	assert(g_file_set_contents(path, text, -1, NULL));
	g_free(text);
	g_free(path);
}
static bool chosen(const char *type, const char *id) {
	GAppInfo *a = def_chosen(type);
	bool same = id ? a && !strcmp(g_app_info_get_id(a), id) : !a;
	if (a) g_object_unref(a);
	return same;
}
static GAppInfo *of(const struct def_kind *kind, const char *id) {
	GList *l = def_apps(kind);
	GAppInfo *a = NULL;
	for (GList *i = l; i; i = i->next) if (!strcmp(g_app_info_get_id(i->data), id)) a = g_object_ref(i->data);
	g_list_free_full(l, g_object_unref);
	assert(a);
	return a;
}

int main(void) {
	home = g_dir_make_tmp("ztdefaults-XXXXXX", NULL);
	assert(home);
	char *data = g_build_filename(home, "data", NULL), *config = g_build_filename(home, "config", NULL);
	char *apps = g_build_filename(data, "applications", NULL);
	list = g_build_filename(config, "mimeapps.list", NULL);
	g_mkdir_with_parents(apps, 0700);
	char *mime = g_build_filename(data, "mime", NULL);	/* the system's names for types, but not its apps */
	assert(symlink("/usr/share/mime", mime) == 0);
	setenv("XDG_DATA_HOME", data, 1);
	setenv("XDG_DATA_DIRS", data, 1);
	setenv("XDG_CONFIG_HOME", config, 1);
	setenv("XDG_CONFIG_DIRS", home, 1);
	app("beta", "Beta", "audio/mpeg;audio/flac;", "");
	app("alpha", "Alpha", "audio/mpeg;", "");
	app("hidden", "Hidden", "audio/mpeg;", "NoDisplay=true\n");
	app("web", "Web", "x-scheme-handler/http;x-scheme-handler/https;", "");
	const struct def_kind *web = &DEF_KINDS[0], *music = &DEF_KINDS[2];
	assert(!strcmp(music->name, "music"));

	/* listed with no index of types, by name, without the hidden one */
	GList *l = def_apps(music);
	assert(g_list_length(l) == 2 && !strcmp(g_app_info_get_id(l->data), "alpha.desktop"));
	g_list_free_full(l, g_object_unref);

	/* no file yet: no choice, and taking one back is no error */
	GError *error = NULL;
	assert(chosen("audio/mpeg", NULL));
	assert(def_choose(music, NULL, &error) && !error);

	/* what else is in the file stays */
	assert(g_file_set_contents(list, "# mine\n[Default Applications]\ntext/plain=other.desktop\n\n[Added Associations]\naudio/mpeg=x.desktop;\n", -1, NULL));
	GAppInfo *beta = of(music, "beta.desktop"), *alpha = of(music, "alpha.desktop"), *w = of(web, "web.desktop");
	assert(def_choose(music, beta, &error) && def_choose(web, w, &error));
	assert(chosen("audio/mpeg", "beta.desktop") && chosen("audio/flac", "beta.desktop"));
	assert(chosen("audio/ogg", NULL));	/* it does not say it opens these */
	assert(chosen("x-scheme-handler/http", "web.desktop") && chosen("x-scheme-handler/https", "web.desktop"));

	/* another that opens less: the rest stays with the one before */
	assert(def_choose(music, alpha, &error));
	assert(chosen("audio/mpeg", "alpha.desktop") && chosen("audio/flac", "beta.desktop"));

	/* handed a file by its address (%u) as well as by its path */
	assert(def_takes_files(beta));

	/* one type, two names (where the system knows them: shared-mime-info) */
	if (g_content_type_equals("audio/x-wav", "audio/vnd.wave")) {
		app("wave", "Wave", "audio/mpeg;audio/x-wav;", "");
		g_usleep(300000);
		GAppInfo *wave = of(music, "wave.desktop");
		assert(def_opens(wave, "audio/vnd.wave"));
		assert(def_choose(music, wave, &error) && chosen("audio/vnd.wave", "wave.desktop"));
		assert(def_choose(music, NULL, &error) && chosen("audio/vnd.wave", NULL));
		assert(def_choose(music, beta, &error) && def_choose(music, alpha, &error));
		assert(g_file_set_contents(list, "[Default Applications]\naudio/x-wav=wave.desktop\nx-scheme-handler/http=web.desktop\n"
			"x-scheme-handler/https=web.desktop\n# mine\ntext/plain=other.desktop\n[Added Associations]\naudio/mpeg=x.desktop;\n", -1, NULL));
		assert(chosen("audio/vnd.wave", "wave.desktop"));
	} else puts("(no type names on this system: that part not tested)");

	/* GIO and xdg-open's own lookup agree */
	GAppInfo *gio = g_app_info_get_default_for_type("x-scheme-handler/https", FALSE);
	assert(gio && !strcmp(g_app_info_get_id(gio), "web.desktop"));
	g_object_unref(gio);

	/* "ask every time" */
	assert(def_choose(music, NULL, &error));
	assert(chosen("audio/mpeg", NULL) && chosen("audio/flac", NULL) && chosen("x-scheme-handler/http", "web.desktop"));
	char *text;
	assert(g_file_get_contents(list, &text, NULL, NULL));
	assert(strstr(text, "# mine") && strstr(text, "text/plain=other.desktop") && strstr(text, "audio/mpeg=x.desktop;"));
	g_free(text);

	/* chosen, then uninstalled: no choice */
	char *gone = g_strdup_printf("%s/web.desktop", apps);
	remove(gone);
	g_usleep(300000);
	assert(chosen("x-scheme-handler/http", NULL));

	/* a file that is not one is left alone */
	assert(g_file_set_contents(list, "not a list\n", -1, NULL));
	assert(!def_choose(music, beta, &error) && error);
	assert(g_file_get_contents(list, &text, NULL, NULL) && !strcmp(text, "not a list\n"));

	char *rm = g_strdup_printf("rm -rf '%s'", home);
	int r = system(rm);
	puts("default apps: ok");
	return r != 0;
}
