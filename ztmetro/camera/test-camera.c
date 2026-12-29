/* Focused source/capture regressions; run in the phone's private build copy. */
#define main camera_app_main
#include "ztcamera.c"
#undef main
#include <assert.h>

/* The front camera's own steps, on made-up frames. */
static uint32_t quad_rnd = 1;
static int quad_noise(int n) {
	quad_rnd = quad_rnd * 1664525u + 1013904223u;
	return (int)(quad_rnd >> 16) % (2 * n + 1) - n;
}

static void test_quad(void) {
	/* blocks of four pixels, packed in fives: against the plain sum */
	enum { STRIDE = 5824, ROWS = 8 };
	uint8_t *in = malloc(STRIDE * ROWS * 2);
	uint16_t *out = calloc(Q_W * (ROWS + 1), 2);
	for (int i = 0; i < STRIDE * ROWS * 2; i++) in[i] = i % 5 == 4 ? 0xaa : (uint8_t)(128 + quad_noise(127));
	quad_bin_rows(in, STRIDE, out, 0, ROWS);
	for (int y = 0; y < ROWS; y++) {
		for (int x = 0; x < Q_W; x++) {
			int want = 0;
			for (int k = 0; k < 4; k++) {
				int px = x * 2 + (k & 1), py = y * 2 + (k >> 1);
				want += in[py * STRIDE + px / 4 * 5 + px % 4] * 4 + 2;
			}
			assert(out[y * Q_W + x] == want);
		}
	}
	for (int x = 0; x < Q_W; x++) assert(out[ROWS * Q_W + x] == 0);	/* nothing past the end */
	free(in);
	free(out);

	/* merging: a frame moved by a shake adds up, something that moved does not */
	size_t n = (size_t)Q_W * Q_H;
	uint16_t *ref = malloc(n * 2), *f = malloc(n * 2);
	float *sum = malloc(n * 4), *weight = malloc(n * 4);
#define SCENE(x, y) (255 + 300 + 200 * sin((x) / 37.0) * cos((y) / 23.0) + (((x) / 90 + (y) / 70) & 1) * 250)
	for (int y = 0; y < Q_H; y++) {
		for (int x = 0; x < Q_W; x++) {
			size_t i = (size_t)y * Q_W + x;
			ref[i] = (uint16_t)(SCENE(x, y) + quad_noise(15));
			f[i] = (uint16_t)(SCENE(x - 10, y + 6) + quad_noise(15));
			if (x > 1000 && x < 1200 && y > 800 && y < 1000) f[i] = 3000;
			sum[i] = ref[i];
			weight[i] = 1;
		}
	}
	shot.look = quad_look_now();
	quad_white(&shot.red, &shot.blue);
	quad_merge(ref, f, sum, weight, 1);
	double was = 0, now = 0, ghost = 0, m = 0, g = 0;
	for (int y = 100; y < Q_H - 100; y += 3) {
		for (int x = 100; x < Q_W - 100; x += 3) {
			size_t i = (size_t)y * Q_W + x;
			double t = SCENE(x, y), a = ref[i] - t, b = sum[i] / weight[i] - t;
			if (x > 900 && x < 1300 && y > 700 && y < 1100) {
				ghost = fmax(ghost, fabs(b));
				g++;
				continue;
			}
			was += a * a;
			now += b * b;
			m++;
		}
	}
	printf("front camera: noise %.2f to %.2f with a second frame, most ghost %.1f\n", sqrt(was / m), sqrt(now / m), ghost);
	assert(sqrt(now / m) < sqrt(was / m) * 0.8);
	assert(g > 0 && ghost < 60);
	free(ref);
	free(f);
	free(sum);
	free(weight);

	/* a window: too bright in the frames, whole in the dark one, which has moved */
	uint16_t *lit = malloc(n * 2), *dark = malloc(n * 2), *tmp = malloc(n * 2);
	float *mean = malloc(n * sizeof(float));
	assert(lit && dark && tmp && mean);
	for (int pass = 0; pass < 2; pass++) {
		for (int y = 0; y < Q_H; y++) {
			for (int x = 0; x < Q_W; x++) {
				size_t i = (size_t)y * Q_W + x;
				/* light in block sums over black: blotches, and a window */
				#define LIGHT(x, y) ((x) > 900 && (x) < 1500 && (y) > 500 && (y) < 1100 ? 12000. : \
					900 + 500 * sin((x) / 37.) * cos((y) / 29.))
				lit[i] = (uint16_t)fmin(4092, 4 * Q_BLACK + LIGHT(x, y));
				mean[i] = lit[i];
				dark[i] = (uint16_t)(4 * Q_BLACK + LIGHT(x - 6, y + 4) / (pass ? 1 : 8));
				/* someone walks into the window in between */
				if (!pass && x > 1300 && x < 1400 && y > 600 && y < 700) dark[i] = (uint16_t)(4 * Q_BLACK + 20);
			}
		}
		bool ok = quad_bright(mean, lit, dark, tmp, 8);
		assert(ok == !pass);	/* a dark frame that is not dark is not used */
		size_t in = (size_t)800 * Q_W + 1200, out = (size_t)200 * Q_W + 300;
		assert(mean[out] == lit[out]);
		assert(pass ? mean[in] == lit[in] : fabs(mean[in] - 4 * Q_BLACK - 12000) < 20);
		if (!pass) {
			int gx, gy;
			size_t moved = (size_t)650 * Q_W + 1351;	/* a green one */
			assert(mean[moved] >= lit[moved] - 1);
			assert(fabs(quad_peak(mean) - 12000 / 4. / 959) < 0.05);
			assert(mean[(size_t)800 * Q_W + 902] > 11000 && mean[(size_t)800 * Q_W + 1498] > 11000);
			for (size_t i = 0; i < n; i++) dark[i] = (uint16_t)fmin(2556, 4 * Q_BLACK + (dark[i] - 4 * Q_BLACK) * 8);
			for (size_t i = 0; i < n; i++) lit[i] = lit[i] < 2556 ? lit[i] : 2556;
			quad_align(lit, dark, &gx, &gy);
			assert(gx == 6 && gy == -4);
		}
	}
	free(lit);
	free(dark);
	free(tmp);
	free(mean);
	assert(quad_lift(0.172, 0.1) > 2.6 && quad_lift(0.24, 0.1) < 1.01 && quad_lift(0.6, 0.1) == 1);

	/* exposure: bright, dim and dark, and the dials */
	int lines;
	double again, k;
	for (double lum = 1e-9; lum < 1; lum *= 2) {
		for (int c = 0; c < 7 * 10; c++) {
			ui.ctl[2] = c % 7;
			ui.ctl[3] = c / 7;
			quad.lum = lum;
			quad_plan(&lines, &again, &k);
			assert(lines >= 24 && lines <= 65000 && again >= 1 && again <= Q_AGAIN_MAX && k >= 1 && k < 40);
			if (!c) assert(lines <= Q_LINES_DIM);
		}
	}
	ui.ctl[2] = ui.ctl[3] = 0;
	quad.lum = 0.145 / 1.3 / 3000;
	quad_plan(&lines, &again, &k);
	assert(lines % 723 < 4 || lines % 723 > 718);	/* whole periods of a lamp */
	quad.lum = 0;
}

/* The rear cameras: other sizes, zoom, focus. */
/* Video: whatever the light no exposure is longer than a 30th, gain takes over, and
 * what comes out is as bright as a photo's would be. */
static void test_film_exposure(void) {
	const struct { double zoom, shown, lum, lift; } was = { quad.zoom, quad.shown, quad.lum, quad.lift };
	quad.lift = 1;
	for (int m = 0; m < 5; m++) {
		quad.cam = &quad_cams[m];
		for (double lum = 1e-7; lum < 1e-1; lum *= 1.3) {
			int lines;
			double again, k;
			quad.lum = lum;
			ui.mode = MODE_VIDEO;
			quad_plan(&lines, &again, &k);
			assert(lines * Q_LINE <= 1 / 30. + 1e-6 && lines <= Q_LINES);
			assert(again >= 1 && again <= Q_AGAIN_MAX && k >= 1 && k <= 10);
			double need = 0.145 / lum;
			if (k > 1.01 && k < 9.99) assert(fabs(lines * again * k / need - 1) < 0.01 + 1.0 / lines);
			ui.ctl[3] = 1;		/* a dial at 4 seconds does not slow it down either */
			quad_plan(&lines, &again, &k);
			assert(lines * Q_LINE <= 1 / 30. + 1e-6);
			ui.ctl[3] = 0;
		}
	}
	/* the zoom goes there in small steps, and arrives */
	quad.cam = &quad_cams[QUAD_MAIN];
	quad.zoom = quad.shown = 1;
	quad_window();
	quad.zoom = 4;
	int steps = 0, w = quad.w;
	for (; quad.shown != quad.zoom && steps < 60; steps++) {
		quad_window();
		assert(quad.w <= w);
		w = quad.w;
	}
	assert(steps > 5 && steps < 60);
	ui.mode = MODE_PHOTO;
	quad.zoom = was.zoom;
	quad.shown = was.shown;
	quad.lum = was.lum;
	quad.lift = was.lift;
	quad_window();
}

/* Held sideways: what was up in the room is up in the photo and the video. */
static void test_turn(void) {
	/* a 40 x 70 picture, its right edge marked: the right edge was up */
	for (int turn = 0; turn < 360; turn += 90) {
		cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 40, 70);
		int st = cairo_image_surface_get_stride(s) / 4;
		uint32_t *d = (uint32_t *)cairo_image_surface_get_data(s);
		for (int i = 0; i < 70 * st; i++) d[i] = 0xff000000u | (uint32_t)i;
		cairo_surface_mark_dirty(s);
		s = surface_turned(s, turn);
		int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
		assert(w == (turn % 180 ? 70 : 40) && h == (turn % 180 ? 40 : 70));
		d = (uint32_t *)cairo_image_surface_get_data(s);
		int to = cairo_image_surface_get_stride(s) / 4;
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				/* the video's way of turning says the same */
				float a, b, c, e;
				quad_turned(turn, (x + .5f) / w, (y + .5f) / h, &a, &b);
				assert((d[y * to + x] & 0xffffff) == (uint32_t)((int)(b * 70) * st + (int)(a * 40)));
				quad_turned((360 - turn) % 360, a, b, &c, &e);	/* and back, for the screen */
				assert(fabsf(c - (x + .5f) / w) < 1e-5f && fabsf(e - (y + .5f) / h) < 1e-5f);
			}
		}
		if (turn == 90) assert((d[0] & 0xffffff) == 39);	/* the top left was the top right */
		cairo_surface_destroy(s);
	}
	int kind = src.kind;
	src.kind = SRC_QUAD;
	ui.held = 90;
	ui.front = false;
	assert(picture_turn() == 90);
	ui.front = true;
	assert(picture_turn() == 270);
	src.kind = SRC_SCENE;
	assert(picture_turn() == 0);
	src.kind = kind;
	ui.front = false;
	ui.held = 0;
}

#if HAVE_X264
/* a second and a half of made-up frames, one of them missing: a whole file, its times kept */
static void test_recorder(const char *dir) {
	char path[400];
	snprintf(path, sizeof(path), "%s/test.mp4", dir);
	assert(rec_begin(path, 1920, 1080));
	assert(!rec_begin(path, 1920, 1080));
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	int64_t now = t.tv_sec * 1000000000LL + t.tv_nsec;
	unsigned made = 0;
	for (int i = 0; i < 45; i++) {
		uint8_t *to = i == 20 ? NULL : rec_room();
		if (to) {
			memset(to, 40 + i, (size_t)rec.w * rec.h);
			memset(to + rec.w * rec.h, 128, (size_t)rec.w * rec.h / 2);
			rec_filled(now + i * 33333333LL);
			made++;
		}
		usleep(33333);
	}
	rec_end();
	assert(rec_over(true) && !rec.failed && !rec_over(true));
	assert(rec.w == 1920 && rec.h == 1080);
	assert(made == 44 && rec.lost == 0);
	assert(rec.last > 1300000 && rec.last < 1700000);
	int fd = open(path, O_RDONLY);
	uint8_t head[12];
	assert(fd >= 0 && read(fd, head, 12) == 12 && !memcmp(head + 4, "ftyp", 4));
	assert(lseek(fd, 0, SEEK_END) > 2000);
	close(fd);
	unlink(path);
}
#endif

static void test_rear(void) {
	/* a plain frame, ten bits packed in fives, from the window on */
	quad.cam = &quad_cams[QUAD_MAIN_CLOSE];
	quad.w = 64;
	quad.h = 8;
	quad.wx = 12;
	quad.wy = 4;
	enum { STRIDE = 4800 };
	uint8_t *in = malloc(STRIDE * 16);
	uint16_t out[64 * 9] = { 0 };
	for (int i = 0; i < STRIDE * 16; i++) in[i] = (uint8_t)(128 + quad_noise(127));
	quad_plain_rows(in, STRIDE, out, 0, 8);
	for (int y = 0; y < 8; y++) {
		for (int x = 0; x < 64; x++) {
			const uint8_t *p = in + (y + 4) * STRIDE + (x + 12) / 4 * 5;
			assert(out[y * 64 + x] == ((p[x % 4] << 2) | (p[4] >> (x % 4 * 2) & 3)) * 4);
		}
	}
	for (int x = 0; x < 64; x++) assert(out[8 * 64 + x] == 0);
	quad.cam = &quad_cams[QUAD_SECOND];	/* its focus pixels are filled in, nothing else changes */
	uint16_t two[64 * 8];
	quad_plain_rows(in, STRIDE, two, 0, 8);
	for (int i = 0; i < 64 * 8; i++) {
		if (i / 64 % 4 != 1 || i % 4 != 1) assert(two[i] == out[i]);
		else if (i % 64 > 1) assert(two[i] == (out[i - 2] + out[i + 2]) / 2);
	}
	free(in);

	/* any zoom: inside the frame, in steps that keep the colours, and of one shape */
	for (int m = 0; m < 5; m++) {
		quad.cam = &quad_cams[m];
		for (double z = 1; z <= Q_ZOOM_MAX; z += 0.013) {
			quad.zoom = z;
			quad_window();
			assert(quad.w > 300 && quad.h > 200 && quad.w % 8 == 0 && quad.h % 4 == 0);
			assert(quad.wx >= 0 && quad.wy >= 0 && quad.wx % 4 == 0 && quad.wy % 4 == 0);
			assert(quad.wx + quad.w <= quad.cam->mw && quad.wy + quad.h <= quad.cam->mh);
			assert(fabs((double)quad.w / quad.h / quad.cam->fw * quad.cam->fh - 1) < 0.02);
			if (m == QUAD_MAIN_CLOSE && z >= Q_WIDER) {	/* no jump where the readings change */
				assert(fabs(quad.w * z / quad.cam->fw - 1) < 0.03);
			}
		}
	}

	/* focus, on a made-up lens that is sharp at 505 */
	quad.cam = &quad_cams[QUAD_MAIN];
	quad.zoom = 1;
	quad_window();
	uint16_t *f = malloc((size_t)quad.w * quad.h * 2);
	ui.ctl[1] = 0;
	quad.again = 1;
	quad.settle = 0;
	quad.calm = 5;
	quad_focus_start(0.5, 0.5);
	int frames = 0;
	for (; frames < 200 && quad.af.state != AF_HOLD; frames++) {
		double blur = 1 / (1 + pow((quad.af.pos - 505) / 40., 2));
		for (int y = quad.h / 3; y < quad.h * 2 / 3; y++) {
			for (int x = quad.w / 4; x < quad.w * 3 / 4; x++) {
				f[(size_t)y * quad.w + x] = (uint16_t)(1200 + 600 * blur * sin(x / 3.) + quad_noise(8));
			}
		}
		quad_focus(f);
	}
	printf("rear camera: focus at %d of 505 after %d frames\n", quad.af.pos, frames);
	assert(abs(quad.af.pos - 505) <= AF_CLOSE && frames < 60 && !quad.af.weak);
	/* and with nothing to see it gives up, at a middling distance */
	quad_focus_start(0.5, 0.5);
	for (size_t i = 0, n = (size_t)quad.w * quad.h; i < n; i++) f[i] = (uint16_t)(1200 + quad_noise(8));
	for (int i = 0; i < 200 && quad.af.state != AF_HOLD; i++) quad_focus(f);
	assert(quad.af.state == AF_HOLD && quad.af.weak && quad.af.pos == 540);
	free(f);

	/* a tap lands where the picture shows it */
	double x, y;
	zmc.width = 360;
	zmc.height = 720;
	assert(quad_place(180, 360, &x, &y) && fabs(x - 0.5) < 0.01 && fabs(y - 0.5) < 0.01);
	assert(!quad_place(180, 20, &x, &y));
	assert(quad_place(5, 130, &x, &y) && x < 0.05 && y > 0.95);	/* the top left is the rows' start, the last one */

	/* two fingers: closer, never past the ends, and no tap out of it */
	src.kind = SRC_QUAD;
	touch(0, 1, 160, 300, 0);
	touch(0, 2, 200, 300, 0);
	touch(1, 2, 260, 300, 0);
	assert(fabs(quad.zoom - 2.5) < 0.01);
	touch(1, 2, 2000, 300, 0);
	assert(quad.zoom == Q_ZOOM_MAX);
	touch(2, 2, 0, 0, 0);
	touch(2, 1, 0, 0, 0);
	assert(!ui.focusing);
	src.kind = SRC_SCENE;
	quad.zoom = 1;
	quad.cam = &quad_cams[QUAD_FRONT];
	quad_window();
}

static void test_shapes(void) {
	/* a photo: 1740 x 2320, each pixel its place */
	const struct { enum shape shape; int most, w, h; } want[] = {
		{ SHAPE_43, 0, 1740, 2320 }, { SHAPE_11, 0, 1740, 1740 }, { SHAPE_169, 0, 1306, 2320 },
		{ SHAPE_SCREEN, 0, 1098, 2320 }, { SHAPE_43, 1080, 1080, 1440 }, { SHAPE_11, 720, 720, 720 },
		{ SHAPE_169, 1080, 1080, 1920 }, { SHAPE_169, 720, 720, 1280 } };
	zmc.width = 360;
	zmc.height = 760;
	ui.mode = MODE_PHOTO;
	for (size_t i = 0; i < sizeof(want) / sizeof(want[0]); i++) {
		cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1740, 2320);
		int st = cairo_image_surface_get_stride(s) / 4;
		uint32_t *d = (uint32_t *)cairo_image_surface_get_data(s);
		for (int y = 0; y < 2320; y++) for (int x = 0; x < 1740; x++) d[y * st + x] = 0xff000000u | (uint32_t)(x * 255 / 1739) << 16 | (uint32_t)(y * 255 / 2319) << 8;
		cairo_surface_mark_dirty(s);
		ui.shape[MODE_PHOTO] = want[i].shape;
		s = surface_shaped(s, shape_tall(), want[i].most);
		int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
		assert(abs(w - want[i].w) <= 2 && abs(h - want[i].h) <= 2);
		/* its middle is the middle, its edges are as far from it on both sides */
		d = (uint32_t *)cairo_image_surface_get_data(s);
		st = cairo_image_surface_get_stride(s) / 4;
		uint32_t m = d[h / 2 * st + w / 2], l = d[h / 2 * st], r = d[h / 2 * st + w - 1], u = d[w / 2], o = d[(h - 1) * st + w / 2];
		assert(abs((int)(m >> 16 & 255) - 127) <= 1 && abs((int)(m >> 8 & 255) - 127) <= 1);
		assert(abs((int)(l >> 16 & 255) + (int)(r >> 16 & 255) - 255) <= 2 && abs((int)(u >> 8 & 255) + (int)(o >> 8 & 255) - 255) <= 2);
		assert(m >> 24 == 255 && l >> 24 == 255 && o >> 24 == 255);
		cairo_surface_destroy(s);
	}
	/* a tap at the picture's edge is the cut's edge, not the frame's */
	quad.cam = &quad_cams[QUAD_MAIN];
	quad.zoom = 1;
	quad_window();
	double x, y, ex, ey;
	ui.shape[MODE_PHOTO] = SHAPE_11;
	quad_extent(&ex, &ey);
	assert(fabs(ex - 1) < 1e-9 && fabs(ey - 360 / 760.) < 0.01);
	assert(quad_place(180, 380 - 175, &x, &y) && fabs(x - (0.5 - quad_length() / 2)) < 0.02 && !quad_place(180, 190, &x, &y));
	ui.shape[MODE_PHOTO] = SHAPE_SCREEN;
	quad_extent(&ex, &ey);
	assert(ex > 0.99 && ey > 0.99);
	ui.shape[MODE_PHOTO] = SHAPE_43;
	/* videos: what the encoder can take, whichever way it is held */
	ui.mode = MODE_VIDEO;
	for (int shape = 0; shape < SHAPE_N; shape++) {
		for (int size = 0; size < 4; size++) {
			int w, h;
			ui.shape[MODE_VIDEO] = (enum shape)shape;
			ui.size[MODE_VIDEO] = size / 2;
			film_size(size % 2, &w, &h);
			assert(w % 4 == 0 && h % 4 == 0 && (size_t)w * h <= 1920 * 1080 && fmax(w, h) <= 1920);
			assert(fabs((size % 2 ? (double)w / h : (double)h / w) / shape_tall() - 1) < 0.01);
			if (shape == SHAPE_169) assert(fmin(w, h) == (size / 2 ? 720 : 1080));
		}
	}
	ui.shape[MODE_VIDEO] = SHAPE_169;
	ui.size[MODE_VIDEO] = 0;
	ui.mode = MODE_PHOTO;
}

/* a tap measures the light there, and a finger then sliding up makes it brighter */
static void test_spot(void) {
	quad.cam = &quad_cams[QUAD_MAIN];
	quad.zoom = 1;
	quad_window();
	uint16_t *f = malloc((size_t)quad.w * quad.h * 2);
	for (int y = 0; y < quad.h; y++) for (int x = 0; x < quad.w; x++)	/* a bright place in a dark room */
		f[(size_t)y * quad.w + x] = (uint16_t)(4 * 64.5 + (hypot(x - quad.w * .75, y - quad.h * .5) < 300 ? 2000 : 60));
	double lum[2];
	for (int spot = 0; spot < 2; spot++) {
		quad.spot.on = spot;
		quad.spot.x = 0.75;
		quad.spot.y = 0.5;
		quad.spot.lum = 0;
		quad.lum = 0;
		quad.lines = 1000;
		quad.again = 1;
		for (int i = 0; i < 40; i++) {
			quad.settle = 0;
			quad.lines = 1000;
			quad.again = 1;
			quad.af.state = AF_SWEEP;	/* (no sensor to tell) */
			quad_stats(f);
		}
		lum[spot] = quad.lum;
	}
	assert(quad.spot.on && lum[1] > 4 * lum[0]);
	for (size_t i = 0, n = (size_t)quad.w * quad.h; i < n; i++) f[i] = 3900;	/* somewhere else */
	for (int i = 0; i < 40; i++) {
		quad.settle = 0;
		quad.lines = 1000;
		quad_stats(f);
	}
	assert(!quad.spot.on);
	free(f);

	src.kind = SRC_QUAD;
	quad.af.state = AF_HOLD;
	quad.seq = 1;
	const double up[4][2] = { { 0, -1 }, { 1, 0 }, { 0, 1 }, { -1, 0 } };
	for (int held = 0; held < 4; held++) {
		ui.held = held * 90;
		touch(0, 1, 180, 380, 0);
		touch(2, 1, 0, 0, 0);
		assert(quad.spot.on && ev_shows() && ui.ev == 0);
		touch(0, 1, 180, 380, 0);
		for (int i = 1; i <= 90; i++) touch(1, 1, 180 + up[held][0] * i, 380 + up[held][1] * i, 0);
		assert(ui.ev_drag && ui.ev > 1.4 && ui.ev < 2.1);
		touch(2, 1, 0, 0, 0);
		assert(!ui.ev_drag && ui.ev > 1.4 && fabs(ev_wanted() - ui.ev) < 1e-9);
		touch(0, 1, 180, 380, 0);
		for (int i = 1; i <= 300; i += 5) touch(1, 1, 180 - up[held][0] * i, 380 - up[held][1] * i, 0);
		touch(2, 1, 0, 0, 0);
		assert(ui.ev == -EV_MOST);
		touch(0, 1, 170, 400, 0);	/* a tap elsewhere begins anew */
		touch(2, 1, 0, 0, 0);
		assert(ui.ev == 0);
	}
	spot_clear();
	ui.focusing = ui.focused = false;
	ui.focus_x = 0;
	ui.held = 0;
	quad.seq = 0;
	src.kind = SRC_SCENE;
}

static void test_icons_turn(void) {
	const int to[] = { 90, 0, 270, 180, 90, 270, 0 };
	for (size_t i = 0; i < sizeof(to) / sizeof(to[0]); i++) {
		double from = ui.angle;
		ui.held = to[i];
		ui.turn_from = ui.angle;
		ui.turn_to = ui.angle + remainder(ui.held * M_PI / 180 - ui.angle, 2 * M_PI);
		ui.turn_at = zmc_now_ms();
		ui.turning = true;
		assert(fabs(ui.turn_to - from) <= M_PI + 1e-6);	/* never the long way round */
		int steps = 0;
		while (ui.turning) {
			turn_step();
			assert(!ui.turning || fabs(ui.angle - from) <= fabs(ui.turn_to - from) * 1.15 + 1e-6);
			steps++;
			usleep(5000);
		}
		assert(steps > 10 && fabs(remainder(ui.angle - to[i] * M_PI / 180, 2 * M_PI)) < 1e-6);
	}
	ui.held = 0;
	ui.angle = 0;
}

/* frames of one scene, noisy and shifted, laid together off the main thread */
static void test_merge(void) {
	quad.cam = &quad_cams[QUAD_MAIN];
	quad.zoom = 1;
	quad_window();
	quad.lines = 2000;
	quad.again = 4;
	shot_begin();
	assert(shot.state == SHOT_TAKE && shot.want >= 3 && shot.want <= Q_MERGE);
	size_t n = (size_t)S_W * S_H;
	float *true_one = malloc(n * sizeof(float));
	for (int y = 0; y < S_H; y++) for (int x = 0; x < S_W; x++)
		true_one[(size_t)y * S_W + x] = (float)(4 * 64.5 + 700 + 500 * sin(x / 23.) * cos(y / 31.));
	for (shot.n = 0; shot.n < 4; shot.n++) {
		shot.frame[shot.n] = shot_room();
		for (int y = 0; y < S_H; y++) for (int x = 0; x < S_W; x++) {
			int sx = x + 2 * shot.n, sy = y - 2 * shot.n;
			sx = sx < 0 ? 0 : sx >= S_W ? S_W - 1 : sx;
			sy = sy < 0 ? 0 : sy >= S_H ? S_H - 1 : sy;
			shot.frame[shot.n][(size_t)y * S_W + x] = (uint16_t)(true_one[(size_t)sy * S_W + sx] + quad_noise(20));
		}
	}
	uint32_t from = zmc_now_ms();
	shot.done = false;
	shot_merge(NULL);
	printf("a photo: 4 frames of %dx%d laid together in %u ms\n", S_W, S_H, zmc_now_ms() - from);
	double off = 0;
	for (int y = 40; y < S_H - 40; y++) for (int x = 40; x < S_W - 40; x++) {
		double d = shot.frame[0][(size_t)y * S_W + x] / shot.scale * 4 - true_one[(size_t)y * S_W + x];
		off += d * d;
	}
	off = sqrt(off / ((S_W - 80.) * (S_H - 80)));
	assert(shot.done && off < 0.8 * 20 / sqrt(3));	/* less noise than any one of them */
	free(true_one);
	shot_free();
	shot.state = SHOT_NONE;
}

int main(void) {
	test_quad();
	test_shapes();
	test_spot();
	test_icons_turn();
	test_merge();
	test_rear();
	test_film_exposure();
	test_turn();
	assert(is_film("/a/VID_1.mp4") && !is_film("a.jpg") && !is_film(".mp4"));
	assert(ui.ctl[4] == 6); /* startup must be zero EV, not -3 EV */
	char temp[] = "/tmp/ztcamera-check-XXXXXX";
	assert(mkdtemp(temp));
	snprintf(roll_dir, sizeof(roll_dir), "%s", temp);
#if HAVE_X264
	test_recorder(temp);
#endif
	char replay[320];
	snprintf(replay, sizeof(replay), "%s/fixture.yuyv", temp);
	int fd = open(replay, O_WRONLY | O_CREAT | O_EXCL, 0600);
	assert(fd >= 0);
	uint8_t packed[16 * 16 * 2];
	memset(packed, 128, sizeof(packed));
	assert(write(fd, packed, sizeof(packed)) == sizeof(packed));
	close(fd);
	assert(!replay_open(replay, 17, 16, 15));
	assert(!replay_open(replay, 8192, 16, 15));
	assert(!replay_open(replay, 32, 32, 15)); /* truncated source */
	assert(replay_open(replay, 16, 16, 15));
	assert(src.frame_bytes == sizeof(packed));
	source_stop();

	frame_alloc(16, 16);
	src.stride = 40; /* eight padding bytes must not become pixels */
	uint8_t padded[16 * 40];
	memset(padded, 255, sizeof(padded));
	for (int y = 0; y < 16; y++) {
		for (int x = 0; x < 16; x += 2) {
			uint8_t *p = padded + y * 40 + x * 2;
			p[0] = p[2] = y % 2 ? 235 : 0;
			p[1] = p[3] = 128;
		}
	}
	yuyv_frame(padded);
	uint8_t *data = cairo_image_surface_get_data(src.frame);
	int stride = cairo_image_surface_get_stride(src.frame);
	for (int y = 0; y < 16; y++) {
		uint32_t *row = (uint32_t *)(data + y * stride);
		for (int x = 0; x < 16; x++) {
			assert((row[x] >> 24) == 255);
			assert((row[x] & 0xffffff) == (y % 2 ? 0xfefefe : 0));
		}
	}
	for (int i = 0; i < 4; i++) {
		capture_photo();
		while (save.busy) {
			save_finish();
			usleep(1000);
		}
	}
	roll_scan();
	assert(roll_count == 4); /* repeated shots must never replace earlier ones */

	ui.recording = true;
	ui.rec_fd = -1;
	ui.rec_last_write = zmc_now_ms() - 1000;
	frame_arrived();
	assert(!ui.recording); /* write failure must end recording */

	DIR *d = opendir(temp);
	assert(d);
	struct dirent *entry;
	while ((entry = readdir(d))) {
		if (entry->d_name[0] == '.') continue;
		char path[640];
		snprintf(path, sizeof(path), "%s/%s", temp, entry->d_name);
		assert(unlink(path) == 0);
	}
	closedir(d);
	assert(rmdir(temp) == 0);
	/* Core forwards release with (0, 0); taps must still activate controls. */
	ui.mode = MODE_PHOTO;
	touch(0, 7, shutter_cx(), video_cy(), 1000);
	touch(2, 7, 0, 0, 1030);
	assert(ui.mode == MODE_VIDEO);
	touch(0, 7, shutter_cx(), video_cy(), 1100);
	touch(1, 7, shutter_cx() - 80, video_cy(), 1120);
	touch(2, 7, 0, 0, 1150);
	assert(ui.mode == MODE_VIDEO); /* dragging off must not activate */
	puts("camera: release coordinates and drag cancellation passed");
	puts("camera: replay validation, padded YUYV, capture names, write failure passed");
	return 0;
}
