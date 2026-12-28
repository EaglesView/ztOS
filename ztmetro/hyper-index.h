/* What apps give Hyperscan to find: artists, albums and songs.
 *
 * An app writes ~/.local/share/ztos/search/APP_ID (whole, then renamed into
 * place), one thing on a line, its fields separated by tabs:
 *
 *	artist|album|song  ARG  TITLE  UNDER_IT  WORDS  PATH
 *
 * ARG is what the app is started with when it is tapped (letters, digits, ':',
 * '_', '-'): "--open ARG" for an artist or an album, "--play ARG" for a song,
 * which must start playing without a window. WORDS is more to find it by, in
 * lower case and without accents. PATH, if it is a file, keeps it from being
 * listed a second time among the files. Included by ztmetro.c, and tested by
 * tests/hyper-index.c. */
#pragma once
#include <ctype.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum hx_kind { HX_ARTIST, HX_ALBUM, HX_SONG };
#define HX_MAX	20000

struct hx_row {
	enum hx_kind kind;
	char app[72], arg[48], title[96], sub[160], words[200];
	char *path;
};
struct hx {
	struct hx_row *rows;
	int n, cap;
	char **paths;		/* sorted */
	int n_paths;
};

/* dst cut to size, never in the middle of a letter */
static void hx_copy(char *dst, size_t size, const char *src) {
	size_t n = strlen(src);
	if (n >= size) {
		n = size - 1;
		while (n > 0 && ((unsigned char)src[n] & 0xc0) == 0x80) {
			n--;
		}
	}
	memcpy(dst, src, n);
	dst[n] = 0;
}

/* It ends up in a command line. */
static bool hx_plain(const char *s, const char *also) {
	if (!*s) {
		return false;
	}
	for (; *s; s++) {
		if (!isalnum((unsigned char)*s) && !strchr(also, *s)) {
			return false;
		}
	}
	return true;
}

static int hx_order(const void *a, const void *b) {
	return strcmp(*(char *const *)a, *(char *const *)b);
}

static void hx_free(struct hx *x) {
	for (int i = 0; i < x->n; i++) {
		free(x->rows[i].path);
	}
	free(x->rows);
	free(x->paths);
	memset(x, 0, sizeof(*x));
}

static void hx_line(struct hx *x, const char *app, char *line) {
	char *f[6] = { NULL };
	int n = 0;
	line[strcspn(line, "\r\n")] = 0;
	while (line && n < 6) {
		f[n++] = strsep(&line, "\t");
	}
	int kind = !strcmp(f[0], "artist") ? HX_ARTIST : !strcmp(f[0], "album") ? HX_ALBUM :
		!strcmp(f[0], "song") ? HX_SONG : -1;
	if (kind < 0 || n < 5 || !f[2][0] || strlen(f[1]) >= sizeof(x->rows->arg) || !hx_plain(f[1], ":_-") || x->n >= HX_MAX) {
		return;
	}
	if (x->n == x->cap) {
		int cap = x->cap ? x->cap * 2 : 512;
		struct hx_row *more = realloc(x->rows, (size_t)cap * sizeof(*more));
		if (!more) {
			return;
		}
		x->rows = more;
		x->cap = cap;
	}
	struct hx_row *r = &x->rows[x->n++];
	r->kind = (enum hx_kind)kind;
	hx_copy(r->app, sizeof(r->app), app);
	hx_copy(r->arg, sizeof(r->arg), f[1]);
	hx_copy(r->title, sizeof(r->title), f[2]);
	hx_copy(r->sub, sizeof(r->sub), f[3]);
	hx_copy(r->words, sizeof(r->words), f[4]);
	r->path = n > 5 && f[5][0] ? strdup(f[5]) : NULL;
}

/* Everything the apps in dir have said. */
static void hx_read(struct hx *x, const char *dir) {
	hx_free(x);
	DIR *d = opendir(dir);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		char path[1024];
		size_t len = strlen(e->d_name);
		if (e->d_name[0] == '.' || !hx_plain(e->d_name, "._-") || len >= sizeof(x->rows->app) ||
				(len > 4 && !strcmp(e->d_name + len - 4, ".new")) ||
				snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path)) {
			continue;
		}
		FILE *f = fopen(path, "r");
		char *line = NULL;
		size_t size = 0;
		while (f && getline(&line, &size, f) > 0) {
			hx_line(x, e->d_name, line);
		}
		free(line);
		if (f) {
			fclose(f);
		}
	}
	if (d) {
		closedir(d);
	}
	x->paths = malloc((size_t)(x->n + 1) * sizeof(char *));
	for (int i = 0; x->paths && i < x->n; i++) {
		if (x->rows[i].path) {
			x->paths[x->n_paths++] = x->rows[i].path;
		}
	}
	if (x->n_paths) {
		qsort(x->paths, (size_t)x->n_paths, sizeof(char *), hx_order);
	}
}

static bool hx_has(const struct hx *x, const char *path) {
	return x->n_paths && bsearch(&path, x->paths, (size_t)x->n_paths, sizeof(char *), hx_order);
}

/* How well a row answers q (lower case), on hyper_score's scale: `name` is that
 * for its title. Else every word of q somewhere in what it is known by: an
 * artist's songs for the artist, and "band song" for one of them. */
static int hx_score(const struct hx_row *r, const char *q, int name) {
	if (strncmp(r->words, q, strlen(q)) == 0) {
		name = name > 300 ? name : 300;		/* without its accents */
	}
	if (name) {
		return name;
	}
	const char *w = q;
	bool any = false;
	while (*w) {
		size_t n = strcspn(w, " ");
		char word[64];
		if (n) {
			if (n >= sizeof(word)) {
				return 0;
			}
			memcpy(word, w, n);
			word[n] = 0;
			if (!strstr(r->words, word)) {
				return 0;
			}
			any = true;
		}
		w += n;
		w += strspn(w, " ");
	}
	return any ? 60 : 0;
}
