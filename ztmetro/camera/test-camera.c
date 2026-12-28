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

int main(void) {
	test_quad();
	assert(ui.ctl[4] == 6); /* startup must be zero EV, not -3 EV */
	char temp[] = "/tmp/ztcamera-check-XXXXXX";
	assert(mkdtemp(temp));
	snprintf(roll_dir, sizeof(roll_dir), "%s", temp);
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
