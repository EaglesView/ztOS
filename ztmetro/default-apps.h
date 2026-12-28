// SPDX-License-Identifier: GPL-2.0-or-later
/* The app chosen for a kind of link or file, kept where every other program
 * looks for it: [Default Applications] in ~/.config/mimeapps.list. Settings
 * changes it, Files follows it. */
#ifndef ZT_DEFAULT_APPS_H
#define ZT_DEFAULT_APPS_H

#include <gio/gio.h>
#include <string.h>

#define DEF_GROUP "Default Applications"

/* A kind of app. The first type is what makes an app one of the kind; it is
 * then given all of the others that it says it opens. */
struct def_kind {
	const char *name;
	bool ask;	/* with no choice made, Files asks each time */
	const char *types[20];
};

static const struct def_kind DEF_KINDS[] = {
	{ "web browser", false, { "x-scheme-handler/https", "x-scheme-handler/http", "text/html", "application/xhtml+xml" } },
	{ "email", false, { "x-scheme-handler/mailto" } },
	{ "music", true, { "audio/mpeg", "audio/flac", "audio/x-flac", "audio/mp4", "audio/x-m4a", "audio/aac", "audio/ogg",
		"audio/x-vorbis+ogg", "audio/x-opus+ogg", "audio/opus", "audio/wav", "audio/x-wav", "audio/vnd.wave",
		"audio/x-ms-wma", "audio/webm" } },
	{ "video", true, { "video/mp4", "video/matroska", "video/x-matroska", "video/webm", "video/quicktime", "video/x-msvideo",
		"video/vnd.avi", "video/mpeg", "video/3gpp", "video/ogg", "video/x-ms-wmv", "video/x-flv" } },
	{ "photos", true, { "image/jpeg", "image/png", "image/gif", "image/webp", "image/bmp", "image/tiff",
		"image/heif", "image/avif", "image/svg+xml" } },
	{ "files", false, { "inode/directory" } },
};
#define N_DEF_KINDS ((int)(sizeof(DEF_KINDS) / sizeof(DEF_KINDS[0])))

/* (types go by several names: audio/x-wav is audio/vnd.wave) */
static inline bool def_opens(GAppInfo *app, const char *type) {
	const char **types = g_app_info_get_supported_types(app);
	for (; types && *types; types++) if (g_content_type_equals(*types, type)) return true;
	return false;
}

/* The apps of a kind, by name. (From what each app says of itself: the lookup by
 * type needs mimeinfo.cache, which nothing makes for apps put in by hand.) */
static inline int def_by_name(gconstpointer a, gconstpointer b) {
	return g_utf8_collate(g_app_info_get_display_name((GAppInfo *)a), g_app_info_get_display_name((GAppInfo *)b));
}
static inline GList *def_apps(const struct def_kind *kind) {
	GList *all = g_app_info_get_all(), *out = NULL;
	for (GList *it = all; it; it = it->next) {
		if (g_app_info_should_show(it->data) && def_opens(it->data, kind->types[0]))
			out = g_list_prepend(out, g_object_ref(it->data));
	}
	g_list_free_full(all, g_object_unref);
	return g_list_sort(out, def_by_name);
}

/* It can be handed a file: by its path, or by its address (mpv, Firefox). */
static inline bool def_takes_files(GAppInfo *app) {
	return g_app_info_supports_files(app) || g_app_info_supports_uris(app);
}

static inline char *def_path(void) {
	return g_build_filename(g_get_user_config_dir(), "mimeapps.list", NULL);
}

/* What the user chose for a type, if it is still installed; NULL for no choice. */
static inline GAppInfo *def_chosen(const char *type) {
	GKeyFile *file = g_key_file_new();
	char *path = def_path();
	GAppInfo *found = NULL;
	if (g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
		char **ids = g_key_file_get_string_list(file, DEF_GROUP, type, NULL, NULL);
		char **keys = ids ? NULL : g_key_file_get_keys(file, DEF_GROUP, NULL, NULL);
		for (char **key = keys; key && *key && !ids; key++)	/* under another of its names? */
			if (g_content_type_equals(*key, type)) ids = g_key_file_get_string_list(file, DEF_GROUP, *key, NULL, NULL);
		g_strfreev(keys);
		GList *all = ids && ids[0] ? g_app_info_get_all() : NULL;
		for (char **id = ids; id && *id && !found; id++) {
			for (GList *it = all; it && !found; it = it->next) {
				const char *have = g_app_info_get_id(it->data);
				if (have && !strcmp(have, *id)) found = g_object_ref(it->data);
			}
		}
		g_list_free_full(all, g_object_unref);
		g_strfreev(ids);
	}
	g_free(path);
	g_key_file_free(file);
	return found;
}

/* `app` for the whole kind; NULL takes the choice back. What else is in the
 * file stays as it is, and a file that cannot be read is not written over. */
static inline bool def_choose(const struct def_kind *kind, GAppInfo *app, GError **error) {
	GKeyFile *file = g_key_file_new();
	char *path = def_path(), *dir = g_path_get_dirname(path);
	GError *why = NULL;
	bool ok = g_key_file_load_from_file(file, path, G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS, &why) ||
		g_error_matches(why, G_FILE_ERROR, G_FILE_ERROR_NOENT);
	if (ok) {
		g_clear_error(&why);
		for (int i = 0; i < (int)G_N_ELEMENTS(kind->types) && kind->types[i]; i++) {
			if (!app) g_key_file_remove_key(file, DEF_GROUP, kind->types[i], NULL);
			else if (def_opens(app, kind->types[i]))
				g_key_file_set_string(file, DEF_GROUP, kind->types[i], g_app_info_get_id(app));
		}
		g_mkdir_with_parents(dir, 0700);
		ok = g_key_file_save_to_file(file, path, &why);
	}
	if (why) g_propagate_error(error, why);
	g_free(dir);
	g_free(path);
	g_key_file_free(file);
	return ok;
}

#endif
