// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ztCamera: the camera, in the Lumia Camera look (Nokia Pro Cam, as the 1020
 * shipped it: the five manual controls along the top, each one popping out as
 * a dial you drag round; the shutter cluster on the right; the camera roll at
 * the bottom left — and see camera/CAMERA-DRIVERS.md for why there is no
 * sensor behind any of it yet).
 *
 * There is no /dev/video on this phone, so the viewfinder runs against a
 * source it can always have, and the manual controls drive it for real:
 *   - the test scene the app draws itself: a landscape (rear) or a test card
 *     (front) that exposure, white balance, ISO, shutter speed and focus
 *     genuinely change, so the dials are not painted on;
 *   - a raw YUYV file replayed in a loop (--replay FILE [--size WxH] [--rate]);
 *   - any /dev/videoN that exists (--device), through the ordinary V4L2 mmap
 *     streaming path, waiting for the day a sensor driver lands.
 * Photos go to ~/Pictures/ztCamera as JPEGs, and the OnePlus 6's videos as MP4 with
 * sound (recorder.h). From any other source video is still the frames the viewfinder
 * shows, raw (bgra, s=<w>x<h>); ffmpeg -f rawvideo turns them into anything else.
 *
 * Nothing here draws a window or handles a finger: ZrnMetroCore does. The
 * viewfinder is a texture quad drawn over the black page every frame, the
 * controls are one cairo surface redrawn only when they change, and the open
 * dial another, redrawn only while it moves.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <linux/videodev2.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#if HAVE_GSTREAMER
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
static void gst_cam_close(void);
#endif

#include "zrnmetrocore.h"
#include "zrnmetrogpu.h"

#define FRAME_W		640
#define FRAME_H		480
#define DIAL_SIZE	360	/* points: the dial's square */
#define DIAL_SCALE	2
#define DIAL_R		105	/* the arc's radius, inside it */
#define FPS_MS		33	/* the scene is made at up to 30 fps */
#define REC_FPS		15	/* what "video" writes, of the frames it is given */
#define REC_MAX_BYTES	(48u << 20)	/* raw video stops itself at this size */
#define N_CONTROLS	5
#define ROLL_DIR	"ztCamera"	/* ~/Pictures/ztCamera, where captures go */

enum source_kind { SRC_SCENE, SRC_REPLAY, SRC_V4L2, SRC_RAW, SRC_CAM, SRC_QUAD };
enum mode { MODE_PHOTO, MODE_VIDEO };
enum flash { FLASH_OFF, FLASH_AUTO, FLASH_ON, FLASH_LAMP, FLASH_N };	/* lamp: lit all the time */
enum hit { HIT_NONE, HIT_BACK, HIT_MORE, HIT_CONTROL, HIT_SHUTTER, HIT_VIDEO,
	HIT_FACING, HIT_LENSES, HIT_FLASH, HIT_ZOOM, HIT_THUMB, HIT_DIAL, HIT_MENU, HIT_VIEW };

/* The Lumia's five, in the order they sit in: white balance, focus, ISO,
 * shutter speed, exposure. Index 0 is "auto" where there is one. The widest
 * list is exposure's 13 stops. */
static const char *const ctl_opts[N_CONTROLS][13] = {
	{ "auto", "cloudy", "daylight", "fluorescent", "incandescent" },
	{ "auto", "macro", "normal", "infinity" },
	{ "auto", "100", "200", "400", "800", "1600", "3200" },
	{ "auto", "4 s", "1 s", "1/4", "1/15", "1/30", "1/125", "1/500", "1/2000", "1/8000" },
	{ "-3.0", "-2.5", "-2.0", "-1.5", "-1.0", "-0.5", "0.0",
		"+0.5", "+1.0", "+1.5", "+2.0", "+2.5", "+3.0" },
};
static const int ctl_n[N_CONTROLS] = { 5, 4, 7, 10, 13 };
static const char *const ctl_name[N_CONTROLS] =
	{ "white balance", "focus", "iso", "shutter speed", "exposure" };

static struct {
	enum source_kind kind;
	char name[80];		/* what the status line says */
	int w, h;
	size_t stride;		/* YUYV bytes per row, including device padding */
	cairo_surface_t *frame;	/* what the viewfinder and the captures show */
	unsigned rev;

	/* replay: the file mapped, stepped through frame by frame */
	void *map;
	size_t size, frame_bytes;
	double rate;

	/* a camera, if the kernel ever gives us one */
	int fd;
	struct { void *start; size_t len; } buf[4];
	int nbuf;
} src = { .kind = SRC_SCENE, .w = FRAME_W, .h = FRAME_H, .rate = 15, .fd = -1 };

static struct {
	enum mode mode;
	int held;		/* the edge of the phone that is up: 0 the top, 90 the right one, 180, 270 */
	bool front, grid, recording, reviewing, about, menu;
	int timer_setting;	/* the self-timer: 0 off, or 3 / 10 seconds */
	int timer_left;		/* counting down, -1 when not */
	int ctl[N_CONTROLS];
	int dial;		/* the control whose dial is open, -1 none */
	int closing_ctl;	/* the one it was, while it closes */
	double dial_anim;	/* 0 closed .. 1 open */
	bool dial_closing;
	bool focusing, focused;
	uint32_t focus_at, shutter_at, flash_at;
	double dial_angle;	/* where the finger is round the arc, degrees */
	bool dial_drag;
	uint32_t rec_start, rec_last_write;
	size_t rec_bytes;
	int rec_fd;
	char rec_path[384];
	uint32_t frames, fps_clock;
	int fps;
	enum flash flash;
	bool second;		/* the rear camera beside the main one */
	double focus_x, focus_y;	/* where the brackets are, points */
	enum shape { SHAPE_43, SHAPE_11, SHAPE_169, SHAPE_SCREEN, SHAPE_N } shape[2];	/* a photo's, a video's */
	int size[2];		/* of size_says */
	double ev;		/* what the slider beside the focus adds to the dial's, in stops */
	bool ev_drag;
	uint32_t ev_until;	/* and that slider goes */
	double angle, turn_from, turn_to;	/* the icons' on their way to held, radians */
	uint32_t turn_at;
	bool turning;
	bool shooting, lit;	/* a photo waiting for light and focus; with flash */
	uint32_t shoot_at;
	char note[130];		/* the last thing worth a line at the bottom */
	uint32_t note_until;
} ui = { .mode = MODE_PHOTO, .shape = { SHAPE_43, SHAPE_169 }, .dial = -1, .timer_left = -1, .ctl = { 0, 0, 0, 0, 6 }, .flash = FLASH_AUTO };

static cairo_surface_t *chrome, *dial_sf, *scratch, *prev, *white;
static unsigned chrome_rev, dial_rev;
static bool chrome_stale;
static cairo_surface_t *last_shot, *review_shot;
static char last_path[384], roll_dir[256];
static int roll_count;
static const char *replay_path;
static int replay_w = FRAME_W, replay_h = FRAME_H;
static double replay_rate = 15;
static const char *device_path;

/* ---- the picture's shape and size, and its light ---- */

static const char *const shape_says[SHAPE_N] = { "4:3", "1:1", "16:9", "full screen" };
static const char *const size_says[2][4] = { { "standard", "16 MP", "1080p", "720p" }, { "1080p", "720p" } };
static const int size_n[2] = { 4, 2 };
#define SIZE_16MP	1

/* the long side over the short one; 0: as the sensor has it */
static double shape_tall(void) {
	switch (ui.shape[ui.mode]) {
	case SHAPE_11: return 1;
	case SHAPE_169: return 16 / 9.;
	case SHAPE_SCREEN: return zmc.width > 0 ? (double)zmc.height / zmc.width : 2;
	default: return ui.mode == MODE_VIDEO ? 4 / 3. : 0;
	}
}

/* how long a photo's short side is to be; 0: as it comes */
static int photo_short(void) {
	return ui.size[MODE_PHOTO] == 2 ? 1080 : ui.size[MODE_PHOTO] == 3 ? 720 : 0;
}

static void film_size(bool wide, int *w, int *h) {
	double tall = shape_tall(), across = ui.size[MODE_VIDEO] ? 720 : 1080, along = across * tall;
	double most = ui.size[MODE_VIDEO] ? 1280 : 1920;
	if (along > most) {		/* the encoder has no time for more */
		across = most / tall;
		along = most;
	}
	int a = (int)lrint(across / 4) * 4, b = (int)lrint(along / 4) * 4;
	*w = wide ? b : a;
	*h = wide ? a : b;
}

/* how much brighter or darker than the meter says, in stops */
static double ev_wanted(void) { return (ui.ctl[4] - 6) * 0.5 + ui.ev; }
static void spot_clear(void);
static void shot_over(void);

static void note(const char *fmt, ...);
#include "raw-source.h"
#include "quad-source.h"
#if HAVE_X264
#include "recorder.h"
#endif

/* ---- the flash LEDs, which a udev rule gives to group video ---- */

static int light_fd[2] = { -1, -1 };
static int light_now;

/* 0 to 255, of what the driver allows for as long as one likes */
static bool light(int level) {
	static const char *const led[2] = { "white", "yellow" };
	char text[8];
	int len = snprintf(text, sizeof(text), "%d\n", level);
	bool ok = false;
	for (int i = 0; i < 2; i++) {
		if (light_fd[i] < 0) {
			char path[64];
			snprintf(path, sizeof(path), "/sys/class/leds/%s:flash/brightness", led[i]);
			light_fd[i] = open(path, O_WRONLY | O_CLOEXEC);
		}
		ok |= light_fd[i] >= 0 && pwrite(light_fd[i], text, (size_t)len, 0) == len;
	}
	if (ok) {
		light_now = level;
	}
	return ok;
}

/* Never leave it burning, however the app ends. */
static void light_killed(int sig) {
	for (int i = 0; i < 2; i++) {
		if (light_fd[i] >= 0 && pwrite(light_fd[i], "0\n", 2, 0) != 2) {
			continue;
		}
	}
	signal(sig, SIG_DFL);
	raise(sig);
}

#define LIGHT_PHOTO	255
#define LIGHT_LAMP	80

/* The lamp follows its button, and only a rear camera has one. */
static void light_rest(void) {
	int want = ui.flash == FLASH_LAMP && src.kind == SRC_QUAD && !ui.front ? LIGHT_LAMP : 0;
	if (want != light_now) {
		light(want);
	}
}

/* ---- where things sit, in points ----------------------------------------- */

static double ctl_cx(int i) { return zmc.width / 2 + (i - (N_CONTROLS - 1) / 2.0) * 40; }
static double shutter_cy(void) { return zmc.height - 56; }
static double shutter_cx(void) { return zmc.width - 56; }
static double video_cy(void) { return shutter_cy() - 94; }
static double facing_cy(void) { return video_cy() - 52; }
static double dial_cx(void) { return DIAL_SIZE / 2 - 6; }
static double dial_cy(void) { return zmc.height / 2; }
static double thumb_y(void) { return zmc.height - 92; }
static double flash_cx(void) { return 194; }
static double zoom_cy(void) { return zmc.height - 148; }
static const double zoom_stop[] = { 1, 2, 4 };
#define N_ZOOM 3
static double zoom_cx(int i) { return zmc.width / 2 + (i - 1) * 42; }
#define THUMB_W	88
#define THUMB_H	66
#define MENU_ITEMS	8
enum { MENU_FACING, MENU_SHAPE, MENU_SIZE, MENU_GRID, MENU_TIMER, MENU_SOURCE, MENU_ROLL, MENU_ABOUT };

static void chrome_redraw_mark(void) { chrome_stale = true; }

/* light is measured as usual again, over the whole picture */
static void spot_clear(void) {
	if (quad.spot.on || ui.ev != 0) {
		chrome_redraw_mark();
	}
	quad.spot.on = ui.ev_drag = false;
	ui.ev = 0;
}

/* ---- what is kept between two starts ---- */

static char kept_path[300];

static void kept_load(void) {
	FILE *f = fopen(kept_path, "re");
	char line[80];
	while (f && fgets(line, sizeof(line), f)) {
		int a, b;
		if (sscanf(line, "shape %d %d", &a, &b) == 2 && a >= 0 && a < SHAPE_N && b >= 0 && b < SHAPE_N) {
			ui.shape[0] = (enum shape)a;
			ui.shape[1] = (enum shape)b;
		} else if (sscanf(line, "size %d %d", &a, &b) == 2 && a >= 0 && a < size_n[0] && b >= 0 && b < size_n[1]) {
			ui.size[0] = a;
			ui.size[1] = b;
		} else if (sscanf(line, "grid %d", &a) == 1) {
			ui.grid = a != 0;
		}
	}
	if (f) {
		fclose(f);
	}
}

static void kept_save(void) {
	FILE *f = kept_path[0] ? fopen(kept_path, "we") : NULL;
	if (f) {
		fprintf(f, "shape %d %d\nsize %d %d\ngrid %d\n", ui.shape[0], ui.shape[1], ui.size[0], ui.size[1], ui.grid);
		fclose(f);
	}
}

/* a line at the bottom of the screen for a few seconds: the Lumia's toast */
static void note(const char *fmt, ...) {
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(ui.note, sizeof(ui.note), fmt, ap);
	va_end(ap);
	ui.note_until = zmc_now_ms() + 3400;
	chrome_redraw_mark();
}

/* ---- small helpers -------------------------------------------------------- */

static bool in_circle(double x, double y, double cx, double cy, double r) {
	double dx = x - cx, dy = y - cy;
	return dx * dx + dy * dy <= r * r;
}

static void ring(cairo_t *cr, double cx, double cy, double r, double w) {
	cairo_save(cr);
	cairo_set_line_width(cr, w);
	cairo_new_sub_path(cr);
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	cairo_stroke(cr);
	cairo_restore(cr);
}

/* a small white square, for washing the screen at capture time */
static void white_make(void) {
	white = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 2, 2);
	uint32_t *p = (uint32_t *)cairo_image_surface_get_data(white);
	p[0] = p[1] = p[2] = p[3] = 0xffffffffu;
	cairo_surface_mark_dirty(white);
}

/* ---- the camera roll ------------------------------------------------------ */

/* A full-size PNG took 14 seconds to write, a JPEG one or two. */
static bool photo_save(cairo_surface_t *s, const char *path) {
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	int from = cairo_image_surface_get_stride(s);
	const uint8_t *in = cairo_image_surface_get_data(s);
	GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, w, h);
	if (!p || !in) {
		return false;
	}
	uint8_t *out = gdk_pixbuf_get_pixels(p);
	int to = gdk_pixbuf_get_rowstride(p);
	for (int y = 0; y < h; y++) {
		const uint32_t *a = (const uint32_t *)(in + (size_t)y * from);
		uint8_t *b = out + (size_t)y * to;
		for (int x = 0; x < w; x++, b += 3) {
			b[0] = (uint8_t)(a[x] >> 16);
			b[1] = (uint8_t)(a[x] >> 8);
			b[2] = (uint8_t)a[x];
		}
	}
	/* under another name until it is whole: the gallery looks in here too */
	char part[400];
	snprintf(part, sizeof(part), "%s.part", path);
	bool ok = gdk_pixbuf_save(p, part, "jpeg", NULL, "quality", "95", NULL) && rename(part, path) == 0;
	if (!ok) {
		unlink(part);
	}
	g_object_unref(p);
	return ok;
}

/* no larger than size either way */
static cairo_surface_t *photo_load(const char *path, int size) {
	GdkPixbuf *p = gdk_pixbuf_new_from_file_at_scale(path, size, size, TRUE, NULL);
	if (!p) {
		return NULL;
	}
	int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), n = gdk_pixbuf_get_n_channels(p);
	cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_RGB24, w, h);
	uint8_t *out = cairo_image_surface_get_data(s);
	const uint8_t *in = gdk_pixbuf_read_pixels(p);
	for (int y = 0; out && y < h; y++) {
		const uint8_t *a = in + (size_t)y * gdk_pixbuf_get_rowstride(p);
		uint32_t *b = (uint32_t *)(out + (size_t)y * cairo_image_surface_get_stride(s));
		for (int x = 0; x < w; x++, a += n) {
			b[x] = 0xff000000u | (uint32_t)a[0] << 16 | (uint32_t)a[1] << 8 | a[2];
		}
	}
	cairo_surface_mark_dirty(s);
	g_object_unref(p);
	return s;
}

static bool is_film(const char *path) {
	size_t n = strlen(path);
	return n > 4 && !strcmp(path + n - 4, ".mp4");
}

static void roll_scan(void) {
	roll_count = 0;
	last_path[0] = 0;
	DIR *d = opendir(roll_dir);
	if (!d) {
		return;
	}
	time_t newest = 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		size_t n = strlen(e->d_name);
		if (n < 5 || (strcmp(e->d_name + n - 4, ".png") != 0 && strcmp(e->d_name + n - 4, ".jpg") != 0 &&
				!is_film(e->d_name))) {
			continue;
		}
		roll_count++;
		char path[320];
		snprintf(path, sizeof(path), "%s/%s", roll_dir, e->d_name);
		struct stat st;
		if (stat(path, &st) == 0 && st.st_mtime >= newest) {
			newest = st.st_mtime;
			snprintf(last_path, sizeof(last_path), "%s", path);
		}
	}
	closedir(d);
}

/* A photo can be 12 megapixels: the thumbnail is drawn on every chrome redraw, so keep it small. */
static cairo_surface_t *thumb_of(cairo_surface_t *s) {
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	double k = fmin(1, 200.0 / (w > h ? w : h));
	cairo_surface_t *t = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(w * k), (int)(h * k));
	cairo_t *cr = cairo_create(t);
	cairo_scale(cr, k, k);
	cairo_set_source_surface(cr, s, 0, 0);
	cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
	cairo_paint(cr);
	cairo_destroy(cr);
	return t;
}

/* A video's thumbnail is its first picture, which ffmpeg takes out, in software. The
 * thread hands over a surface; tick() puts it up if the video is still the last. */
static struct {
	pthread_mutex_t lock;
	char path[384];
	cairo_surface_t *got;
	bool busy, done;
} still = { .lock = PTHREAD_MUTEX_INITIALIZER };

static void *still_thread(void *unused) {
	(void)unused;
	const char *dir = getenv("XDG_RUNTIME_DIR");
	char out[256];
	snprintf(out, sizeof(out), "%s/ztcamera-still-%d.jpg", dir ? dir : "/tmp", (int)getpid());
	pid_t pid = fork();
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);
		dup2(null, 0);
		dup2(null, 1);
		dup2(null, 2);
		execlp("ffmpeg", "ffmpeg", "-v", "error", "-y", "-c:v", "h264", "-i", still.path, "-frames:v", "1",
			"-vf", "scale=400:400:force_original_aspect_ratio=decrease", out, (char *)NULL);
		_exit(127);
	}
	int status = -1;
	cairo_surface_t *s = NULL;
	if (pid > 0 && waitpid(pid, &status, 0) == pid && status == 0) {
		s = photo_load(out, 200);
	}
	unlink(out);
	pthread_mutex_lock(&still.lock);
	still.got = s;
	still.done = true;
	pthread_mutex_unlock(&still.lock);
	return NULL;
}

static void thumb_load(void);
static void still_look(void) {
	pthread_mutex_lock(&still.lock);
	bool done = still.done;
	still.done = false;
	pthread_mutex_unlock(&still.lock);
	if (!done) {
		return;
	}
	still.busy = false;
	if (strcmp(still.path, last_path)) {	/* there is a newer one by now */
		cairo_surface_destroy(still.got);
		thumb_load();
	} else {
		cairo_surface_destroy(last_shot);
		last_shot = still.got;
	}
	still.got = NULL;
	chrome_redraw_mark();
}

static void thumb_load(void) {
	if (is_film(last_path)) {
		pthread_t t;
		if (still.busy) {
			return;
		}
		still.busy = true;
		snprintf(still.path, sizeof(still.path), "%s", last_path);
		if (pthread_create(&t, NULL, still_thread, NULL) == 0) {
			pthread_detach(t);
		} else {
			still.busy = false;
		}
		return;
	}
	cairo_surface_destroy(last_shot);
	last_shot = NULL;
	if (!last_path[0]) {
		return;
	}
	last_shot = photo_load(last_path, 200);
	chrome_redraw_mark();
}

/* ---- the sources ---------------------------------------------------------- */

static void frame_alloc(int w, int h) {
	cairo_surface_destroy(src.frame);
	cairo_surface_destroy(scratch);
	cairo_surface_destroy(prev);
	src.frame = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	scratch = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	prev = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	src.w = w;
	src.h = h;
	src.rev++;
}

static void source_stop(void) {
	ui.shooting = ui.lit = false;
	if (light_now) {
		light(0);
	}
#if HAVE_GSTREAMER
	gst_cam_close();
#endif
	raw_close();
	quad_close();
	if (src.fd >= 0) {
		zmc_watch_fd(src.fd, NULL, NULL);
		if (src.nbuf) {
			enum v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
			ioctl(src.fd, VIDIOC_STREAMOFF, &type);
		}
		for (int i = 0; i < src.nbuf; i++) {
			munmap(src.buf[i].start, src.buf[i].len);
		}
		close(src.fd);
		src.fd = -1;
		src.nbuf = 0;
	}
	if (src.map) {
		munmap(src.map, src.size);
		src.map = NULL;
	}
	src.frame_bytes = 0;
}

/* The V4L2 path, written the ordinary way: the one part of the app this phone
 * cannot exercise, so it stays dull and standard. */
static bool v4l2_open(const char *dev) {
	int fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	struct v4l2_capability cap;
	if (ioctl(fd, VIDIOC_QUERYCAP, &cap) != 0 ||
			!((cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities) & V4L2_CAP_VIDEO_CAPTURE)) {
		close(fd);
		return false;
	}
	struct v4l2_format fmt;
	memset(&fmt, 0, sizeof(fmt));
	fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	fmt.fmt.pix.width = FRAME_W;
	fmt.fmt.pix.height = FRAME_H;
	fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_YUYV;
	fmt.fmt.pix.field = V4L2_FIELD_NONE;
	if (ioctl(fd, VIDIOC_S_FMT, &fmt) != 0 ||
			fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_YUYV ||
			fmt.fmt.pix.width < 16 || fmt.fmt.pix.width > 4096 ||
			fmt.fmt.pix.height < 16 || fmt.fmt.pix.height > 4096 ||
			(fmt.fmt.pix.width & 1) ||
			fmt.fmt.pix.bytesperline < fmt.fmt.pix.width * 2) {
		close(fd);
		return false;
	}
	struct v4l2_requestbuffers req;
	memset(&req, 0, sizeof(req));
	req.count = 4;
	req.type = fmt.type;
	req.memory = V4L2_MEMORY_MMAP;
	if (ioctl(fd, VIDIOC_REQBUFS, &req) != 0 || req.count < 2 || req.count > 4) {
		close(fd);
		return false;
	}
	src.fd = fd;
	src.stride = fmt.fmt.pix.bytesperline;
	for (unsigned i = 0; i < req.count; i++) {
		struct v4l2_buffer b = { .type = fmt.type,
			.memory = V4L2_MEMORY_MMAP, .index = i };
		if (ioctl(fd, VIDIOC_QUERYBUF, &b) != 0 ||
				b.length < src.stride * fmt.fmt.pix.height) {
			source_stop();
			return false;
		}
		src.buf[i].len = b.length;
		src.buf[i].start = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, fd, b.m.offset);
		if (src.buf[i].start == MAP_FAILED) {
			source_stop();
			return false;
		}
		src.nbuf++;
		if (ioctl(fd, VIDIOC_QBUF, &b) != 0) {
			source_stop();
			return false;
		}
	}
	enum v4l2_buf_type type = fmt.type;
	if (ioctl(fd, VIDIOC_STREAMON, &type) != 0) {
		source_stop();	/* what was mapped, if anything */
		return false;
	}
	frame_alloc(fmt.fmt.pix.width, fmt.fmt.pix.height);
	snprintf(src.name, sizeof(src.name), "%s %dx%d", dev,
		fmt.fmt.pix.width, fmt.fmt.pix.height);
	return true;
}

static bool replay_open(const char *path, int w, int h, double rate) {
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || w < 16 || h < 16 || w > 4096 || h > 4096 || (w & 1)) {
		if (fd >= 0) close(fd);
		return false;
	}
	struct stat st;
	if (fstat(fd, &st) != 0 || st.st_size < (off_t)((size_t)w * h * 2)) {
		close(fd);
		return false;
	}
	src.map = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (src.map == MAP_FAILED) {
		src.map = NULL;
		return false;
	}
	src.size = st.st_size;
	src.stride = (size_t)w * 2;
	src.frame_bytes = src.stride * h;
	src.rate = rate > 0 ? rate : 15;
	frame_alloc(w, h);
	snprintf(src.name, sizeof(src.name), "replay %dx%d", w, h);
	return true;
}

static void v4l2_ready(int fd, void *data);

#if HAVE_GSTREAMER
static GstElement *gst_pipeline;
static GstElement *gst_sink;

static void gst_cam_close(void) {
	if (gst_pipeline) {
		gst_element_set_state(gst_pipeline, GST_STATE_NULL);
		if (gst_sink) {
			gst_object_unref(gst_sink);
			gst_sink = NULL;
		}
		gst_object_unref(gst_pipeline);
		gst_pipeline = NULL;
	}
}

static bool gst_cam_open(bool front) {
	gst_cam_close();
	static bool inited = false;
	if (!inited) {
		gst_init(NULL, NULL);
		inited = true;
	}
	char pipe[512];
	if (front) {
		snprintf(pipe, sizeof(pipe),
			"libcamerasrc camera-name=\"/base/soc@0/cci@ac4a000/i2c-bus@0/camera@10\" ! "
			"video/x-raw,width=%d,height=%d ! "
			"videoflip video-direction=ul-lr ! videoconvert ! "
			"video/x-raw,format=BGRx ! "
			"appsink name=sink emit-signals=false max-buffers=1 drop=true",
			FRAME_W, FRAME_H);
	} else {
		snprintf(pipe, sizeof(pipe),
			"libcamerasrc camera-name=\"/base/soc@0/cci@ac4a000/i2c-bus@0/camera@1a\" ! "
			"video/x-raw,width=%d,height=%d ! "
			"videoflip video-direction=90r ! videoconvert ! "
			"video/x-raw,format=BGRx ! "
			"appsink name=sink emit-signals=false max-buffers=1 drop=true",
			FRAME_W, FRAME_H);
	}
	GError *err = NULL;
	gst_pipeline = gst_parse_launch(pipe, &err);
	if (!gst_pipeline || err) {
		if (err) {
			g_error_free(err);
			err = NULL;
		}
		gst_pipeline = gst_parse_launch(
			"libcamerasrc ! video/x-raw,width=640,height=480 ! "
			"videoflip video-direction=90r ! videoconvert ! video/x-raw,format=BGRx ! "
			"appsink name=sink emit-signals=false max-buffers=1 drop=true",
			&err);
		if (!gst_pipeline || err) {
			if (err) g_error_free(err);
			return false;
		}
	}
	gst_sink = gst_bin_get_by_name(GST_BIN(gst_pipeline), "sink");
	if (!gst_sink) {
		gst_cam_close();
		return false;
	}
	if (gst_element_set_state(gst_pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
		gst_cam_close();
		return false;
	}
	frame_alloc(FRAME_H, FRAME_W);
	snprintf(src.name, sizeof(src.name), "%s camera (%s)",
		front ? "front" : "rear",
		front ? "IMX371" : "IMX519");
	return true;
}
#endif

static void source_start(enum source_kind want) {
	shot_drop();
	if (ui.lit) {
		shot_over();
	}
	ui.shooting = false;
	spot_clear();
	source_stop();
	switch (want) {
	case SRC_QUAD:
#if HAVE_GSTREAMER
	case SRC_CAM:
		quad.zoom = 1;
		if (quad_open(ui.front ? QUAD_FRONT : ui.second ? QUAD_SECOND : QUAD_MAIN, false)) {
			frame_alloc(FRAME_H, FRAME_W);
			snprintf(src.name, sizeof(src.name), "%s", quad.cam->name);
			src.kind = SRC_QUAD;
			light_rest();
			break;
		}
		if (gst_cam_open(ui.front)) {
			src.kind = SRC_CAM;
			break;
		}
		note("camera failed to start");
		/* fall through */
#endif
	case SRC_RAW:
		if (raw_open(raw.cam)) {
			src.kind = SRC_RAW;
			frame_alloc(raw.info.h, raw.info.w);	/* the review's size: the viewfinder is on the GPU */
			snprintf(src.name, sizeof(src.name), "%s raw, no ISP",
				raw.cam == RAW_FRONT ? "front" : "rear");
			break;
		}
		note("%s", raw.cam == RAW_IR ? "IR camera: the sensor does not answer yet"
			: "no camera driver (" RAW_DEV ")");
		/* fall through */
	case SRC_V4L2:
		if (device_path && v4l2_open(device_path)) {
			src.kind = SRC_V4L2;
			zmc_watch_fd(src.fd, v4l2_ready, NULL);
			break;
		}
		note("no camera device (%s)", device_path ? device_path : "none given");
#if HAVE_GSTREAMER
		if (gst_cam_open(ui.front)) {
			src.kind = SRC_CAM;
			break;
		}
#endif
		/* fall through: a camera app without a picture is a dead end */
	case SRC_SCENE:
		src.kind = SRC_SCENE;
		snprintf(src.name, sizeof(src.name), "test scene 640x480");
		frame_alloc(FRAME_W, FRAME_H);
		break;
	case SRC_REPLAY:
		if (replay_path && replay_open(replay_path, replay_w, replay_h, replay_rate)) {
			src.kind = SRC_REPLAY;
			break;
		}
		note("no replay file");
		src.kind = SRC_SCENE;
		snprintf(src.name, sizeof(src.name), "test scene 640x480");
		frame_alloc(FRAME_W, FRAME_H);
		break;
	}
	chrome_redraw_mark();
}

/* ---- the test scene, which the manual controls really drive --------------- */

/* ISO grain: two grey noise tiles, tiled over the frame */
static cairo_surface_t *grain[2];
static void grain_make(void) {
	unsigned seed = 12345;
	for (int k = 0; k < 2; k++) {
		grain[k] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 96, 96);
		uint32_t *p = (uint32_t *)cairo_image_surface_get_data(grain[k]);
		for (int i = 0; i < 96 * 96; i++) {
			seed = seed * 1103515245u + 12345u;
			int v = 96 + (int)((seed >> 16) & 63);
			p[i] = 0xff000000u | (uint32_t)v << 16 | (uint32_t)v << 8 | (uint32_t)v;
		}
		cairo_surface_mark_dirty(grain[k]);
	}
}

/* the rear scene: a landscape, for white balance and exposure to work on */
static void scene_rear(cairo_t *cr, double t) {
	int w = src.w, h = src.h;
	cairo_pattern_t *sky = cairo_pattern_create_linear(0, 0, 0, h);
	cairo_pattern_add_color_stop_rgb(sky, 0, 0.45, 0.72, 0.96);
	cairo_pattern_add_color_stop_rgb(sky, 1, 0.88, 0.94, 0.99);
	cairo_set_source(cr, sky);
	cairo_paint(cr);
	cairo_pattern_destroy(sky);
	cairo_set_source_rgb(cr, 1.0, 0.95, 0.78);
	cairo_arc(cr, w * 0.72, h * 0.20, h * 0.09, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
	for (int i = 0; i < 3; i++) {	/* clouds, drifting at their own speeds */
		double v = 14 + 9 * i;
		double x = fmod(t * v + i * 260, w + 260) - 130;
		double y = h * (0.16 + 0.09 * i), s = h * (0.075 - 0.012 * i);
		cairo_save(cr);
		cairo_translate(cr, x, y);
		for (int b = 0; b < 3; b++) {
			cairo_arc(cr, (b - 1) * s * 0.9, b == 1 ? -s * 0.3 : 0,
				s * (b == 1 ? 0.95 : 0.7), 0, 2 * M_PI);
		}
		cairo_fill(cr);
		cairo_restore(cr);
	}
	static const double cols[3][3] = { { 0.62, 0.80, 0.55 }, { 0.47, 0.71, 0.44 }, { 0.33, 0.60, 0.38 } };
	for (int i = 0; i < 3; i++) {	/* hills, nearer and darker */
		double base = h * (0.58 + 0.13 * i);
		cairo_set_source_rgb(cr, cols[i][0], cols[i][1], cols[i][2]);
		cairo_move_to(cr, 0, h);
		cairo_line_to(cr, 0, base);
		for (int x = 0; x <= w; x += 16) {
			double k = x / (double)w;
			double y = base - h * (0.07 - 0.02 * i) * sin(k * (2.2 + 0.9 * i) + i * 2.0 + t * 0.02);
			cairo_line_to(cr, x, y);
		}
		cairo_line_to(cr, w, h);
		cairo_close_path(cr);
		cairo_fill(cr);
	}
	/* a bird crossing, for the slow shutter speeds to smear */
	double bx = fmod(t * 90 + 100, w + 200) - 100, by = h * (0.30 + 0.04 * sin(t * 0.7));
	cairo_set_source_rgb(cr, 0.15, 0.15, 0.2);
	cairo_set_line_width(cr, 3);
	cairo_move_to(cr, bx - 14, by);
	cairo_curve_to(cr, bx - 7, by - 9, bx - 3, by - 6, bx, by);
	cairo_curve_to(cr, bx + 3, by - 6, bx + 7, by - 9, bx + 14, by);
	cairo_stroke(cr);
}

/* the front "camera": a test card, so focus and shutter have something to
 * lose — the resolution star is the first thing to go soft */
static void scene_front(cairo_t *cr, double t) {
	int w = src.w, h = src.h;
	cairo_set_source_rgb(cr, 0.12, 0.12, 0.13);
	cairo_paint(cr);
	double cx = w * 0.5, cy = h * 0.44, r = h * 0.30;
	for (int i = 0; i < 24; i++) {
		double a0 = 2 * M_PI * i / 24 + t * 0.05, a1 = a0 + M_PI / 24;
		double g = i % 2 ? 0.06 : 0.95;
		cairo_set_source_rgb(cr, g, g, g + (i % 2 ? 0.01 : 0));
		cairo_move_to(cr, cx, cy);
		cairo_arc(cr, cx, cy, r, a0, a1);
		cairo_close_path(cr);
		cairo_fill(cr);
	}
	cairo_set_source_rgb(cr, 0.12, 0.12, 0.13);
	cairo_arc(cr, cx, cy, r * 0.12, 0, 2 * M_PI);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 0.8, 0.8, 0.82);
	cairo_set_line_width(cr, 2);
	for (int i = 1; i <= 4; i++) {
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx, cy, r * (0.2 + 0.19 * i), 0, 2 * M_PI);
	}
	cairo_stroke(cr);
	double x = fmod(t * 90, w);	/* the sweep, a moving edge to watch */
	cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
	cairo_rectangle(cr, x, 0, 26, h);
	cairo_fill(cr);
}

/* what a test pattern wears: bars, brackets, a clock */
static void scene_marks(cairo_t *cr, double t) {
	int w = src.w, h = src.h;
	static const uint32_t bars[8] = { 0xffffff, 0xffff00, 0x00ffff, 0x00ff00,
		0xff00ff, 0xff0000, 0x0000ff, 0x404040 };
	for (int i = 0; i < 8; i++) {
		zmc_set_rgb(cr, bars[i]);
		cairo_rectangle(cr, w * i / 8.0, h - 36, w / 8.0 + 1, 36);
		cairo_fill(cr);
	}
	cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
	cairo_set_line_width(cr, 2);
	for (int i = 0; i < 4; i++) {	/* corner brackets */
		double x = i % 2 ? w - 22 : 20, yy = i < 2 ? 16 : h - 44 - 20;
		cairo_move_to(cr, x + (i % 2 ? -14 : 14), yy);
		cairo_line_to(cr, x, yy);
		cairo_line_to(cr, x, yy + (i < 2 ? 14 : -14));
		cairo_stroke(cr);
	}
	char tc[32];
	snprintf(tc, sizeof(tc), "%02d:%02d:%02d:%02d", (int)(t / 3600) % 24,
		(int)(t / 60) % 60, (int)t % 60, (int)fmod(t * 30, 30));
	cairo_set_source_rgba(cr, 0.1, 0.1, 0.1, 0.7);
	int wide = zmc_text_width(tc, FONT_MONO, 17);
	cairo_rectangle(cr, 18, 46, wide + 14, 26);
	cairo_fill(cr);
	cairo_set_source_rgb(cr, 1, 1, 1);
	zmc_text(cr, tc, FONT_MONO, 17, 25, 49, 0);
}

/* the picture the dials make: exposure gain, a colour cast, grain, and the
 * dimness of a fast shutter */
static void scene_effects(cairo_t *cr) {
	double ev = ev_wanted();
	if (ev > 0) {
		cairo_set_source_rgba(cr, 1, 1, 1, fmin(0.62, ev * 0.2));
		cairo_paint(cr);
	} else if (ev < 0) {
		cairo_set_source_rgba(cr, 0, 0, 0, fmin(0.72, -ev * 0.24));
		cairo_paint(cr);
	}
	if (ui.ctl[3] == 9) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
		cairo_paint(cr);
	} else if (ui.ctl[3] == 8) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.28);
		cairo_paint(cr);
	}
	/* a colour cast, as a soft light over everything */
	static const double wb[5][3] = { { 1, 1, 1 }, { 1.12, 1.0, 0.82 },
		{ 0.98, 1.0, 1.08 }, { 0.86, 1.08, 1.0 }, { 1.2, 1.02, 0.72 } };
	int c = ui.ctl[0];
	if (c) {
		cairo_set_source_rgb(cr, 0.5 + (wb[c][0] - 1) * 0.8,
			0.5 + (wb[c][1] - 1) * 0.8, 0.5 + (wb[c][2] - 1) * 0.8);
		cairo_set_operator(cr, CAIRO_OPERATOR_SOFT_LIGHT);
		cairo_paint(cr);
		cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	}
	if (ui.ctl[2] > 0) {	/* grain, in with the sensitivity */
		double a = fmin(0.5, 0.05 * (1 << (ui.ctl[2] - 1)));
		cairo_pattern_t *p = cairo_pattern_create_for_surface(grain[ui.ctl[2] / 4]);
		cairo_pattern_set_extend(p, CAIRO_EXTEND_REPEAT);
		cairo_save(cr);
		cairo_set_source(cr, p);
		cairo_paint_with_alpha(cr, a);
		cairo_restore(cr);
		cairo_pattern_destroy(p);
	}
}

static void scene_frame(double t) {
	/* the slow shutter speeds leave the moving things smeared behind them */
	double keep = 0;
	switch (ui.ctl[3]) {
	case 1: keep = 0.86; break;
	case 2: keep = 0.78; break;
	case 3: keep = 0.60; break;
	default: break;
	}
	int blur = ui.ctl[1] == 0 ? 0 : ui.ctl[1] == 1 ? 8 : ui.ctl[1] == 2 ? 3 : 5;
	cairo_t *cr = cairo_create(src.frame);
	if (keep > 0) {
		cairo_set_source_surface(cr, prev, 0, 0);
		cairo_paint_with_alpha(cr, keep);
	} else {
		cairo_set_source_rgb(cr, 0, 0, 0);
		cairo_paint(cr);
	}
	/* Draw into scratch before compositing, so an opaque sky does not erase
	 * the previous frame used for a slow shutter. */
	cairo_t *sc = cairo_create(scratch);
	cairo_set_operator(sc, CAIRO_OPERATOR_SOURCE);
	cairo_set_source_rgba(sc, 0, 0, 0, 0);
	cairo_paint(sc);
	cairo_set_operator(sc, CAIRO_OPERATOR_OVER);
	if (blur) {
		/* soft focus: the scene drawn small, then back up again */
		cairo_scale(sc, 1.0 / blur, 1.0 / blur);
	}
	if (ui.front) scene_front(sc, t); else scene_rear(sc, t);
	cairo_destroy(sc);
	cairo_save(cr);
	if (blur) cairo_scale(cr, blur, blur);
	cairo_set_source_surface(cr, scratch, 0, 0);
	cairo_paint_with_alpha(cr, 1 - keep);
	cairo_restore(cr);
	scene_effects(cr);
	scene_marks(cr, t);
	cairo_destroy(cr);
	cairo_t *pc = cairo_create(prev);
	cairo_set_source_surface(pc, src.frame, 0, 0);
	cairo_paint(pc);
	cairo_destroy(pc);
	src.rev++;
}

/* YUYV to the frame, with what the dials set: gains only — a real camera's
 * picture is not redrawn, only lit. */
static void yuyv_frame(const uint8_t *in) {
	double ev = pow(2.0, ev_wanted());
	static const double wb[5][3] = { { 1, 1, 1 }, { 1.10, 1.0, 0.86 },
		{ 1.0, 1.0, 1.05 }, { 0.9, 1.06, 1.0 }, { 1.15, 1.02, 0.80 } };
	const double *k = wb[ui.ctl[0]];
	int rg[256], gg[256], bg[256];
	for (int i = 0; i < 256; i++) {
		rg[i] = (int)(i * ev * k[0] * 1.164);
		gg[i] = (int)(i * ev * k[1] * 1.164);
		bg[i] = (int)(i * ev * k[2] * 1.164);
	}
	uint8_t *out = (uint8_t *)cairo_image_surface_get_data(src.frame);
	int stride = cairo_image_surface_get_stride(src.frame);
	for (int y = 0; y < src.h; y++) {
		const uint8_t *row = in + (size_t)y * src.stride;
		uint32_t *px = (uint32_t *)(out + (size_t)y * stride);
		for (int x = 0; x < src.w; x += 2) {
			int u = row[x * 2 + 1] - 128, v = row[x * 2 + 3] - 128;
			int yy = row[x * 2] > 16 ? row[x * 2] - 16 : 0;
			int r = rg[yy & 255] + 1.596 * v, g = gg[yy & 255] - 0.813 * v - 0.391 * u,
				b = bg[yy & 255] + 2.018 * u;
			px[x] = 0xff000000u | (uint32_t)(r < 0 ? 0 : r > 255 ? 255 : r) << 16 |
				(uint32_t)(g < 0 ? 0 : g > 255 ? 255 : g) << 8 |
				(uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b);
			yy = row[x * 2 + 2] > 16 ? row[x * 2 + 2] - 16 : 0;
			r = rg[yy & 255] + 1.596 * v;
			g = gg[yy & 255] - 0.813 * v - 0.391 * u;
			b = bg[yy & 255] + 2.018 * u;
			px[x + 1] = 0xff000000u | (uint32_t)(r < 0 ? 0 : r > 255 ? 255 : r) << 16 |
				(uint32_t)(g < 0 ? 0 : g > 255 ? 255 : g) << 8 |
				(uint32_t)(b < 0 ? 0 : b > 255 ? 255 : b);
		}
	}
	cairo_surface_mark_dirty(src.frame);
	src.rev++;
}

/* ---- captures ------------------------------------------------------------- */

static struct {
	cairo_surface_t *shot;
	char path[320];
	cairo_status_t status;
	int turn;
	bool busy, done;
	double tall;
	int most;
} save;

/* Which way up the phone is held, as the session's orientation service says it
 * (sensord/ztos-ssc-orient.c): 0, or the edge that is up instead, 90 the right one, 180,
 * 270. Without the service, always 0. */
static void held_look(void) {
	static uint32_t last;
	uint32_t now = zmc_now_ms();
	const char *dir = getenv("XDG_RUNTIME_DIR");
	if (!dir || (last && now - last < 200)) {
		return;
	}
	last = now | 1;
	char path[200], said[8] = "";
	snprintf(path, sizeof(path), "%s/ztos-orientation", dir);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	ssize_t n = read(fd, said, sizeof(said) - 1);
	close(fd);
	int held = n > 0 ? atoi(said) : 0;
	if (held != ui.held && held % 90 == 0 && held >= 0 && held < 360) {
		ui.held = held;
		ui.turn_from = ui.angle;	/* the shorter way round, wherever they are now */
		ui.turn_to = ui.angle + remainder(held * M_PI / 180 - ui.angle, 2 * M_PI);
		ui.turn_at = now;
		ui.turning = true;
		chrome_redraw_mark();
	}
}

#define TURN_MS	340
/* The icons on their way: quick at first, a little too far, and back. */
static void turn_step(void) {
	if (!ui.turning) {
		return;
	}
	double t = (zmc_now_ms() - ui.turn_at) / (double)TURN_MS, u = t - 1;
	if (t >= 1) {
		ui.turning = false;
		ui.angle = ui.held * M_PI / 180;
	} else {
		ui.angle = ui.turn_from + (ui.turn_to - ui.turn_from) * (1 + 2.3 * u * u * u + 1.3 * u * u);
	}
	chrome_redraw_mark();
}

/* How far to turn a picture against the clock so that what was up is up in it. The
 * front camera looks the other way, and turns the other way. */
static int picture_turn(void) {
	return src.kind != SRC_QUAD ? 0 : ui.front ? (360 - ui.held) % 360 : ui.held;
}

/* s turned; s is given up */
static cairo_surface_t *surface_turned(cairo_surface_t *s, int turn) {
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	int ow = turn % 180 ? h : w, oh = turn % 180 ? w : h;
	if (turn == 0) {
		return s;
	}
	cairo_surface_t *to = cairo_image_surface_create(cairo_image_surface_get_format(s), ow, oh);
	if (cairo_surface_status(to) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(to);
		return s;		/* on its side is better than lost */
	}
	cairo_surface_flush(s);
	const uint32_t *in = (const uint32_t *)cairo_image_surface_get_data(s);
	uint32_t *out = (uint32_t *)cairo_image_surface_get_data(to);
	const size_t is = (size_t)cairo_image_surface_get_stride(s) / 4, os = (size_t)cairo_image_surface_get_stride(to) / 4;
	for (int by = 0; by < oh; by += 32) {	/* in blocks, as each row crosses all of the other's */
		for (int bx = 0; bx < ow; bx += 32) {
			for (int y = by; y < oh && y < by + 32; y++) {
				for (int x = bx; x < ow && x < bx + 32; x++) {
					int sx = turn == 90 ? w - 1 - y : turn == 180 ? w - 1 - x : y;
					int sy = turn == 90 ? x : turn == 180 ? h - 1 - y : h - 1 - x;
					out[(size_t)y * os + x] = in[(size_t)sy * is + sx];
				}
			}
		}
	}
	cairo_surface_mark_dirty(to);
	cairo_surface_destroy(s);
	return to;
}

/* An upright picture's middle in another shape (tall: its height over its width, 0: as it
 * is), no more than most pixels across (0: as many as there are). */
static cairo_surface_t *surface_shaped(cairo_surface_t *s, double tall, int most) {
	int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s);
	double cw = w, ch = h;
	if (tall > 0) {
		cw = fmin(w, h / tall);
		ch = fmin(h, w * tall);
	}
	double k = most > 0 && most < cw ? most / cw : 1;
	int ow = (int)lrint(cw * k / 2) * 2, oh = (int)lrint(ch * k / 2) * 2;
	if (ow >= w - 1 && oh >= h - 1) {
		return s;
	}
	cairo_surface_t *to = cairo_image_surface_create(cairo_image_surface_get_format(s), ow, oh);
	cairo_t *cr = cairo_create(to);
	cairo_scale(cr, k, k);
	/* whole pixels, or cutting alone would blur */
	cairo_set_source_surface(cr, s, -floor((w - cw) / 2), -floor((h - ch) / 2));
	cairo_pattern_set_filter(cairo_get_source(cr), k < 1 ? CAIRO_FILTER_GOOD : CAIRO_FILTER_NEAREST);
	cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
	cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
	cairo_paint(cr);
	bool ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
	cairo_destroy(cr);
	if (!ok) {
		cairo_surface_destroy(to);
		return s;
	}
	cairo_surface_destroy(s);
	return to;
}

static void *save_thread(void *unused) {
	(void)unused;
	save.shot = surface_shaped(save.shot, save.tall, save.most);
	save.shot = surface_turned(save.shot, save.turn);
	save.status = photo_save(save.shot, save.path) ? CAIRO_STATUS_SUCCESS : CAIRO_STATUS_WRITE_ERROR;
	__atomic_store_n(&save.done, true, __ATOMIC_RELEASE);
	return NULL;
}

/* A rear photo first gets its light, and focus. True once there is no more to wait
 * for; until then tick() asks again. */
static bool shot_ready(void) {
	uint32_t now = zmc_now_ms();
	if (!ui.shooting) {
		bool dark = quad.lum > 0 && quad.lines * quad.cam->line * quad.again * quad.k > quad.cam->dim;
		ui.shooting = true;
		ui.shoot_at = now;
		ui.lit = ui.flash == FLASH_ON || (ui.flash == FLASH_AUTO && dark);
		if (ui.lit) {
			ui.lit = light(LIGHT_PHOTO);
			quad.warm_set = false;	/* the light has another colour now */
			quad.calm = 0;
			quad.settle = 3;
			if (!ui.ctl[1] && (quad.af.state != AF_HOLD || quad.af.weak)) {
				quad_focus_start(quad.af.x, quad.af.y);
			}
		}
	}
	return now - ui.shoot_at > 5000 || (quad.calm >= 3 && !quad_focus_busy());
}

static void shot_over(void) {
	ui.shooting = false;
	if (ui.lit) {
		ui.lit = false;
		light(0);
		light_rest();
		quad.warm_set = false;
	}
}

static void photo_keep(cairo_surface_t *shot);

/* how the photo being taken is to look: the settings and the phone may move on */
static struct { double tall; int most, turn; } wish;

static void capture_photo(void) {
	cairo_surface_t *pic = NULL;
	if (cairo_surface_status(src.frame) != CAIRO_STATUS_SUCCESS) {
		return;
	}
	if (src.kind == SRC_RAW) {
		if (!raw.seq) {
			note("no frame yet");
			return;
		}
		note("taking a photo");
		pic = raw_capture();
		if (!pic) {
			note("could not take a photo");
			return;
		}
	} else if (src.kind == SRC_QUAD) {
		if (shot.state) {
			note("one moment, still taking the last photo");
			return;
		}
		if (quad.seq && !ui.front && !shot_ready()) {
			return;
		}
		ui.shooting = false;
		if (!shot_start(ui.size[MODE_PHOTO] == SIZE_16MP)) {
			shot_over();
			note("could not take a photo");
			return;
		}
		wish.tall = shape_tall();
		wish.most = photo_short();
		wish.turn = picture_turn();
		ui.flash_at = zmc_now_ms();
		zmc_haptic("click");
		return;			/* shot_look() has it when it is there */
	} else {
		pic = cairo_surface_reference(src.frame);
	}
	wish.tall = 0;
	wish.most = 0;
	wish.turn = picture_turn();
	ui.flash_at = zmc_now_ms();
	zmc_haptic("click");
	photo_keep(pic);
}

/* to the camera roll with it */
static void photo_keep(cairo_surface_t *pic) {
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
	char path[320];
	unsigned n = 0;
	do {
		snprintf(path, sizeof(path), "%s/IMG_%02d%02d%02d_%02d%02d%02d_%u.jpg",
			roll_dir, tm.tm_year % 100, tm.tm_mon + 1, tm.tm_mday,
			tm.tm_hour, tm.tm_min, tm.tm_sec, n);
		n++;
	} while (access(path, F_OK) == 0 && n < 10000);
	if (access(path, F_OK) == 0) {
		note("too many captures this second");
		cairo_surface_destroy(pic);
		return;
	}
	/* writing a full-size photo takes a while: on a thread, so the viewfinder keeps going */
	if (save.busy) {
		note("still saving the last photo");
		cairo_surface_destroy(pic);
		return;
	}
	save.shot = pic;
	save.turn = wish.turn;
	save.tall = wish.tall;
	save.most = wish.most;
	snprintf(save.path, sizeof(save.path), "%s", path);
	save.status = CAIRO_STATUS_SUCCESS;
	save.done = false;
	save.busy = true;
	pthread_t t;
	if (pthread_create(&t, NULL, save_thread, NULL) != 0) {
		save_thread(NULL);
	} else {
		pthread_detach(t);
	}
	note("saving");
}

/* A photo on its way: out with the light once its frames are taken, and saved when it is made. */
static void shot_look(void) {
	if (ui.lit && shot.state && !shot_taking()) {
		shot_over();
	}
	if (!shot.state || save.busy) {
		return;
	}
	cairo_surface_t *s = shot_picture();
	if (s) {
		photo_keep(s);
	} else if (!shot.state) {
		shot_over();
		note("could not take a photo");
	}
}

static void save_finish(void) {
	if (!save.busy || !__atomic_load_n(&save.done, __ATOMIC_ACQUIRE)) {
		return;
	}
	save.busy = false;
	if (save.status != CAIRO_STATUS_SUCCESS) {
		note("could not save (%s)", cairo_status_to_string(save.status));
		cairo_surface_destroy(save.shot);
		return;
	}
	cairo_surface_destroy(last_shot);
	last_shot = thumb_of(save.shot);
	cairo_surface_destroy(save.shot);
	cairo_surface_destroy(review_shot);
	review_shot = NULL;
	snprintf(last_path, sizeof(last_path), "%s", save.path);
	roll_scan();
	chrome_redraw_mark();
	note("saved %s", strrchr(save.path, '/') + 1);
}

#if HAVE_X264
/* the file is whole, or never will be */
static void film_finish(bool wait) {
	if (!rec_over(wait)) {
		return;
	}
	struct stat st;
	bool ok = !rec.failed && stat(rec.path, &st) == 0;
	fprintf(stderr, "ztcamera: video: %u frames, %u the encoder missed, %u the app missed, sound %s, %s\n",
		rec.in, rec.lost, quad.skipped, rec.sound ? "on" : "off", ok ? "whole" : "failed");
	if (ok) {
		roll_scan();
		thumb_load();
		note("saved %s, %.1f MB%s", strrchr(rec.path, '/') + 1, st.st_size / 1048576.0, rec.sound ? "" : ", no sound");
	} else {
		note("the video could not be finished");
	}
	chrome_redraw_mark();
}
#endif

static void record_start(void) {
	time_t now = time(NULL);
	struct tm tm;
	localtime_r(&now, &tm);
#if HAVE_X264
	if (src.kind == SRC_QUAD) {
		if (rec.on) {
			note("still finishing the last video");
			return;
		}
		snprintf(ui.rec_path, sizeof(ui.rec_path), "%s/VID_%02d%02d%02d_%02d%02d%02d.mp4",
			roll_dir, tm.tm_year % 100, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
		quad.turn = picture_turn();	/* and so it stays: a video has one shape */
		int w, h;
		film_size(quad.turn % 180 != 0, &w, &h);
		if (!rec_begin(ui.rec_path, w, h)) {
			note("cannot record video");
			return;
		}
		quad.skipped = 0;
		quad.behind = false;
		ui.recording = true;
		ui.rec_start = zmc_now_ms();
		zmc_haptic("heavy");
		chrome_redraw_mark();
		return;
	}
#endif
	snprintf(ui.rec_path, sizeof(ui.rec_path), "%s/VID_%02d%02d%02d_%02d%02d%02d.bgra",
		roll_dir, tm.tm_year % 100, tm.tm_mon + 1, tm.tm_mday,
		tm.tm_hour, tm.tm_min, tm.tm_sec);
	ui.rec_fd = open(ui.rec_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
	if (ui.rec_fd < 0) {
		note("cannot record: %s", strerror(errno));
		return;
	}
	ui.recording = true;
	ui.rec_start = ui.rec_last_write = zmc_now_ms();
	ui.rec_bytes = 0;
	zmc_haptic("heavy");
	chrome_redraw_mark();
}

static void record_stop(const char *why) {
	if (!ui.recording) {
		return;
	}
	ui.recording = false;
#if HAVE_X264
	if (rec.on) {
		rec_end();
		zmc_haptic("click");
		note("saving");
		chrome_redraw_mark();
		return;
	}
#endif
	if (ui.rec_fd >= 0) {
		close(ui.rec_fd);
		ui.rec_fd = -1;
	}
	roll_scan();
	note("%s %.1f MB — ffmpeg -f rawvideo -pix_fmt bgra -s %dx%d %s",
		why ? why : "recorded", ui.rec_bytes / 1048576.0, src.w, src.h, ui.rec_path);
	chrome_redraw_mark();
}

/* every new frame passes here: counted, and written out while recording */
static void frame_arrived(void) {
	ui.frames++;
	uint32_t now = zmc_now_ms();
	if (now - ui.fps_clock >= 1000) {
		ui.fps = (int)(ui.frames * 1000 / (now - ui.fps_clock));
		ui.frames = 0;
		ui.fps_clock = now;
		chrome_redraw_mark();
	}
#if HAVE_X264
	if (ui.recording && rec.on) {
		if (rec.failed) {
			record_stop(NULL);
			return;
		}
		int64_t when;
		uint8_t *to = rec_room();
		if (quad_film(to, rec.w, rec.h, &when)) {
			rec_filled(when);
		}
		return;
	}
#endif
	if (ui.recording && now - ui.rec_last_write >= 1000 / REC_FPS) {
		const uint8_t *data = cairo_image_surface_get_data(src.frame);
		size_t left = (size_t)cairo_image_surface_get_stride(src.frame) * src.h;
		while (left) {
			ssize_t got = write(ui.rec_fd, data, left);
			if (got < 0 && errno == EINTR) continue;
			if (got <= 0) {
				record_stop("recording failed");
				return;
			}
			ui.rec_bytes += got;
			data += got;
			left -= got;
		}
		ui.rec_last_write = now;
		if (ui.rec_bytes >= REC_MAX_BYTES) {
			record_stop("cap reached");
		}
	}
}

/* ---- the controls' glyphs: line drawings, as the shell draws its own ------ */

static void glyph(cairo_t *cr, const char *name) {
	/* drawn in a box 20 points across, about (0, 0), upright for who holds the phone */
	cairo_rotate(cr, ui.angle);
	cairo_set_line_width(cr, 1.8);
	cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
	cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
	if (!strcmp(name, "back")) {
		cairo_move_to(cr, 8, 0);
		cairo_line_to(cr, -7, 0);
		cairo_move_to(cr, -2, -5);
		cairo_line_to(cr, -7, 0);
		cairo_line_to(cr, -2, 5);
		cairo_stroke(cr);
	} else if (!strcmp(name, "more")) {
		for (int i = -1; i <= 1; i++) {
			cairo_arc(cr, i * 5.5, 0, 1.4, 0, 2 * M_PI);
			cairo_fill(cr);
		}
	} else if (!strcmp(name, "wb")) {	/* a sun */
		cairo_arc(cr, 0, 0, 4.2, 0, 2 * M_PI);
		cairo_stroke(cr);
		for (int i = 0; i < 8; i++) {
			double a = i * M_PI / 4;
			cairo_move_to(cr, 6.6 * cos(a), 6.6 * sin(a));
			cairo_line_to(cr, 9 * cos(a), 9 * sin(a));
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "focus")) {	/* a crosshair */
		cairo_arc(cr, 0, 0, 6, 0, 2 * M_PI);
		cairo_stroke(cr);
		for (int i = 0; i < 4; i++) {
			double a = i * M_PI / 2;
			cairo_move_to(cr, 6 * cos(a), 6 * sin(a));
			cairo_line_to(cr, 9.5 * cos(a), 9.5 * sin(a));
		}
		cairo_fill(cr);
		cairo_arc(cr, 0, 0, 1.2, 0, 2 * M_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "dial")) {	/* shutter speed: a little dial */
		cairo_set_line_width(cr, 1.8);
		cairo_arc(cr, 0, 1, 7.5, M_PI, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, -7.5, 1);
		cairo_line_to(cr, 7.5, 1);
		cairo_stroke(cr);
		for (int i = 0; i <= 3; i++) {
			double a = M_PI + M_PI * i / 3.0;
			cairo_move_to(cr, 6 * cos(a), 1 + 6 * sin(a));
			cairo_line_to(cr, 8.5 * cos(a), 1 + 8.5 * sin(a));
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "ev")) {	/* plus minus */
		cairo_move_to(cr, -3, -6.5);
		cairo_line_to(cr, 3, -6.5);
		cairo_move_to(cr, 0, -9.5);
		cairo_line_to(cr, 0, -3.5);
		cairo_move_to(cr, -3, 4.5);
		cairo_line_to(cr, 3, 4.5);
		cairo_stroke(cr);
	} else if (!strcmp(name, "video")) {	/* a camcorder */
		cairo_rectangle(cr, -9, -5.5, 13, 11);
		cairo_stroke(cr);
		cairo_move_to(cr, 4, -1.5);
		cairo_line_to(cr, 9, -5);
		cairo_line_to(cr, 9, 5);
		cairo_line_to(cr, 4, 1.5);
		cairo_close_path(cr);
		cairo_fill(cr);
	} else if (!strcmp(name, "camera")) {	/* the body and the lens */
		cairo_move_to(cr, -8, -5);
		cairo_line_to(cr, -3, -5);
		cairo_line_to(cr, -1.5, -7.5);
		cairo_line_to(cr, 3.5, -7.5);
		cairo_line_to(cr, 5, -5);
		cairo_line_to(cr, 8, -5);
		cairo_curve_to(cr, 9, -5, 9, -4, 9, -3);
		cairo_line_to(cr, 9, 5);
		cairo_curve_to(cr, 9, 6.5, 8, 7.5, 6.5, 7.5);
		cairo_line_to(cr, -6.5, 7.5);
		cairo_curve_to(cr, -8, 7.5, -9, 6.5, -9, 5);
		cairo_line_to(cr, -9, -3);
		cairo_curve_to(cr, -9, -4, -8.5, -5, -8, -5);
		cairo_close_path(cr);
		cairo_stroke(cr);
		cairo_arc(cr, 0, 0.5, 3.2, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_arc(cr, 6, -2.5, 0.8, 0, 2 * M_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "swap")) {	/* front and back, turned round */
		cairo_arc(cr, 0, 0, 7.5, -M_PI * 0.85, M_PI * 0.25);
		cairo_stroke(cr);
		double a = M_PI * 0.25;
		cairo_move_to(cr, 7.5 * cos(a) - 3, 7.5 * sin(a) - 1);
		cairo_line_to(cr, 7.5 * cos(a), 7.5 * sin(a));
		cairo_line_to(cr, 7.5 * cos(a) + 3, 7.5 * sin(a) - 2);
		cairo_stroke(cr);
		cairo_arc(cr, 0, 0, 3, 0, 2 * M_PI);
		cairo_fill(cr);
	} else if (!strcmp(name, "lenses")) {	/* an aperture */
		cairo_arc(cr, 0, 0, 8.5, 0, 2 * M_PI);
		cairo_stroke(cr);
		for (int i = 0; i < 6; i++) {
			double a = i * M_PI / 3 + 0.4;
			cairo_move_to(cr, 7.5 * cos(a - 0.5), 7.5 * sin(a - 0.5));
			cairo_line_to(cr, 2.6 * cos(a), 2.6 * sin(a));
			cairo_line_to(cr, 7.5 * cos(a + 0.5), 7.5 * sin(a + 0.5));
			cairo_stroke(cr);
		}
	} else if (!strcmp(name, "grid")) {
		for (int i = -1; i <= 1; i += 2) {
			cairo_move_to(cr, i * 6, -8);
			cairo_line_to(cr, i * 6, 8);
			cairo_move_to(cr, -8, i * 6);
			cairo_line_to(cr, 8, i * 6);
		}
		cairo_stroke(cr);
	} else if (!strcmp(name, "timer")) {
		cairo_arc(cr, 0, 0.5, 7.5, 0, 2 * M_PI);
		cairo_stroke(cr);
		cairo_move_to(cr, 0, 0.5);
		cairo_line_to(cr, 0, -4);
		cairo_move_to(cr, 0, 0.5);
		cairo_line_to(cr, 3.5, 2);
		cairo_stroke(cr);
	}
}

/* ---- the chrome: everything that is not the picture ------------------------ */

/* The controls at the screen's own pixels; while the icons turn at half of them, as each
 * step is all of it drawn and sent to the GPU anew, and a video has no time to lose. */
static cairo_surface_t *chrome_low;
static double chrome_scale;

static cairo_surface_t *chrome_alloc(void) {
	static bool low;
	cairo_surface_t **to = ui.turning ? &chrome_low : &chrome;
	if (low != ui.turning) {
		low = ui.turning;
		chrome_stale = true;
	}
	chrome_scale = (zmc.scale > 0 ? zmc.scale : 2) * (low ? 0.5 : 1);
	int w = (int)(zmc.width * chrome_scale), h = (int)(zmc.height * chrome_scale);
	if (*to && cairo_image_surface_get_width(*to) == w && cairo_image_surface_get_height(*to) == h) {
		return *to;
	}
	cairo_surface_destroy(*to);
	*to = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
	chrome_stale = true;
	return *to;
}

/* the thumbnail: the last shot, cropped square-ish like a roll frame */
static void chrome_thumb(cairo_t *cr) {
	double x = 16, y = thumb_y(), w = THUMB_W, h = THUMB_H;
	cairo_save(cr);
	cairo_new_sub_path(cr);
	cairo_move_to(cr, x + 8, y);
	cairo_arc(cr, x + w - 8, y + 8, 8, -M_PI / 2, 0);
	cairo_arc(cr, x + w - 8, y + h - 8, 8, 0, M_PI / 2);
	cairo_arc(cr, x + 8, y + h - 8, 8, M_PI / 2, M_PI);
	cairo_arc(cr, x + 8, y + 8, 8, M_PI, 3 * M_PI / 2);
	cairo_close_path(cr);
	if (last_shot && cairo_surface_status(last_shot) == CAIRO_STATUS_SUCCESS) {
		cairo_clip(cr);
		int sw = cairo_image_surface_get_width(last_shot), sh = cairo_image_surface_get_height(last_shot);
		double s = fmax(w / sw, h / sh);
		cairo_scale(cr, s, s);
		cairo_set_source_surface(cr, last_shot, x / s + (w / s - sw) / 2, y / s + (h / s - sh) / 2);
		cairo_paint(cr);
	} else {
		cairo_clip(cr);
		cairo_set_source_rgb(cr, 0.16, 0.16, 0.16);
		cairo_paint(cr);
		zmc_text_centred(cr, "no photos yet", FONT_REGULAR, 10, x + w / 2, y + h / 2 - 6);
	}
	cairo_restore(cr);
	if (is_film(last_path)) {	/* it plays */
		double cx = x + w / 2, cy = y + h / 2;
		cairo_new_sub_path(cr);
		cairo_arc(cr, cx, cy, 13, 0, 2 * M_PI);
		cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
		cairo_fill(cr);
		cairo_save(cr);
		cairo_translate(cr, cx, cy);
		cairo_rotate(cr, ui.angle);
		cairo_move_to(cr, -4, -6.5);
		cairo_line_to(cr, 7, 0);
		cairo_line_to(cr, -4, 6.5);
		cairo_close_path(cr);
		cairo_restore(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_fill(cr);
	}
	cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
	cairo_set_line_width(cr, 1.4);
	cairo_new_sub_path(cr);
	cairo_rectangle(cr, x, y, w, h);
	cairo_stroke(cr);
	if (roll_count > 1) {
		char n[16];
		snprintf(n, sizeof(n), "%d", roll_count);
		cairo_set_source_rgb(cr, 0, 0, 0);
		int bw = zmc_text_width(n, FONT_SEMIBOLD, 9.5) + 10;
		cairo_rectangle(cr, x + w - bw, y, bw, 15);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, n, FONT_SEMIBOLD, 9.5, x + w - bw + 5, y + 2, 0);
	}
}

static void chrome_button(cairo_t *cr, double cx, double cy, double r, bool on) {
	cairo_set_source_rgba(cr, 1, 1, 1, on ? 0.34 : 0.14);
	cairo_new_sub_path(cr);
	cairo_arc(cr, cx, cy, r, 0, 2 * M_PI);
	cairo_fill(cr);
	if (on) {
		zmc_accent(cr);
		ring(cr, cx, cy, r, 2.2);
	} else {
		cairo_set_source_rgba(cr, 1, 1, 1, 0.55);
		ring(cr, cx, cy, r, 1.2);
	}
}

/* what follows, up to upright_over(), turns about (x, y) with the phone */
static void upright(cairo_t *cr, double x, double y) {
	cairo_save(cr);
	cairo_translate(cr, x, y);
	cairo_rotate(cr, ui.angle);
	cairo_translate(cr, -x, -y);
}
static void upright_over(cairo_t *cr) {
	cairo_restore(cr);
}

static bool ev_shows(void);
static void ev_draw(cairo_t *cr, double cx, double cy, double s);

static void chrome_draw(cairo_t *cr) {
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_set_source_rgb(cr, 1, 1, 1);
	if (ui.reviewing) {
		/* the last shot, looked at: only the way back is drawn over it */
		cairo_set_source_rgba(cr, 0, 0, 0, 0.45);
		cairo_paint(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_save(cr);
		cairo_translate(cr, 34, 32);
		glyph(cr, "back");
		cairo_restore(cr);
		zmc_text(cr, "camera roll", FONT_SEMILIGHT, 20, 62, 22, 0);
		if (last_path[0]) {
			cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
			zmc_text_centred(cr, strrchr(last_path, '/') + 1, FONT_REGULAR, 10.5,
				zmc.width / 2, zmc.height - 30);
		}
		return;
	}

	/* the framing grid, over the picture and under the buttons */
	if (ui.grid) {
		cairo_set_source_rgba(cr, 1, 1, 1, 0.35);
		cairo_set_line_width(cr, 0.8);
		for (int i = 1; i < 3; i++) {
			cairo_move_to(cr, zmc.width * i / 3.0, 0);
			cairo_line_to(cr, zmc.width * i / 3.0, zmc.height);
			cairo_move_to(cr, 0, zmc.height * i / 3.0);
			cairo_line_to(cr, zmc.width, zmc.height * i / 3.0);
		}
		cairo_stroke(cr);
	}

	/* focus: the brackets come in while the shutter is held, and take the
	 * accent when they lock */
	if (ui.focusing || ui.focused) {
		double cx = ui.focus_x > 0 ? ui.focus_x : zmc.width / 2;
		double cy = ui.focus_x > 0 ? ui.focus_y : zmc.height / 2, s = ui.focused ? 46 : 58;
		zmc_set_rgb(cr, ui.focused ? zmc.accent : 0xffffff);
		cairo_set_line_width(cr, 2.4);
		for (int i = 0; i < 4; i++) {
			double x = i % 2 ? cx + s : cx - s, y = i < 2 ? cy - s : cy + s;
			cairo_move_to(cr, x + (i % 2 ? -14 : 14), y);
			cairo_line_to(cr, x, y);
			cairo_line_to(cr, x, y + (i < 2 ? 14 : -14));
		}
		cairo_stroke(cr);
		if (ui.focused && !(src.kind == SRC_QUAD && (!quad.cam->lens || ui.ctl[1]))) {
			upright(cr, cx, cy);
			zmc_text_centred(cr, src.kind == SRC_QUAD && quad.af.weak ? "nothing to focus on" : "locked",
				FONT_SEMIBOLD, 10, cx, cy + s + 10);
			upright_over(cr);
		}
		if (ev_shows()) {
			ev_draw(cr, cx, cy, 46);
		}
	}

	/* the self-timer, counting down over the viewfinder */
	if (ui.timer_left > 0) {
		char n[16];
		snprintf(n, sizeof(n), "%d", ui.timer_left);
		zmc_text_centred(cr, n, FONT_LIGHT, 96, zmc.width / 2, zmc.height / 2 - 60);
	}

	/* recording: the red dot and the clock, as the top of the screen */
	if (ui.recording) {
		uint32_t s = (zmc_now_ms() - ui.rec_start) / 1000;
		char clock[24];
		snprintf(clock, sizeof(clock), "%02u:%02u", s / 60, s % 60);
		/* held sideways it is beside the picture's edge, on that side */
		double side = sin(ui.angle), cy = 66 + (zmc.height * 0.4 - 66) * fabs(side);
		double cx = zmc.width / 2 + (zmc.width / 2 - 24) * side;
		int w = zmc_text_width(clock, FONT_SEMILIGHT, 17);
		upright(cr, cx, cy);
		cairo_translate(cr, 0, cy - 66);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, clock, FONT_SEMILIGHT, 17, cx - w / 2, 58, 0);
		cairo_set_source_rgb(cr, 0.92, 0.11, 0.16);
		if ((zmc_now_ms() / 600) % 2 == 0) {
			cairo_arc(cr, cx - w / 2 - 16, 66, 5, 0, 2 * M_PI);
			cairo_fill(cr);
		}
		upright_over(cr);
	}

	/* top left: back; top right: the menu */
	cairo_set_source_rgb(cr, 1, 1, 1);
	chrome_button(cr, 34, 32, 19, false);
	cairo_save(cr);
	cairo_translate(cr, 34, 32);
	glyph(cr, "back");
	cairo_restore(cr);
	chrome_button(cr, zmc.width - 34, 32, 19, ui.menu);
	cairo_save(cr);
	cairo_translate(cr, zmc.width - 34, 32);
	glyph(cr, "more");
	cairo_restore(cr);

	/* the five manual controls along the top */
	for (int i = 0; i < N_CONTROLS; i++) {
		bool on = ui.dial == i, set = ui.ctl[i] != 0 && i != 4;
		chrome_button(cr, ctl_cx(i), 32, 16.5, on);
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_save(cr);
		cairo_translate(cr, ctl_cx(i), 32);
		cairo_scale(cr, 0.82, 0.82);
		switch (i) {
		case 0: glyph(cr, "wb"); break;
		case 1: glyph(cr, "focus"); break;
		case 2:
			cairo_rotate(cr, ui.angle);
			zmc_text_centred(cr, "ISO", FONT_SEMIBOLD, 9, 0, -5);
			break;
		case 3: glyph(cr, "dial"); break;
		case 4: glyph(cr, "ev"); break;
		}
		cairo_restore(cr);
		if (set && !on) {	/* a set control keeps a mark on it */
			zmc_accent(cr);
			cairo_arc(cr, ctl_cx(i) + 12, 20, 2.2, 0, 2 * M_PI);
			cairo_fill(cr);
		}
	}

	/* the right side: the shutter cluster */
	chrome_button(cr, shutter_cx(), facing_cy(), 22, false);
	cairo_save(cr);
	cairo_translate(cr, shutter_cx(), facing_cy());
	cairo_scale(cr, 0.9, 0.9);
	glyph(cr, "swap");
	cairo_restore(cr);
	chrome_button(cr, shutter_cx(), video_cy(), 22, ui.mode == MODE_VIDEO);
	cairo_save(cr);
	cairo_translate(cr, shutter_cx(), video_cy());
	cairo_scale(cr, 0.9, 0.9);
	glyph(cr, "video");
	cairo_restore(cr);

	bool pressed = ui.shutter_at && zmc_now_ms() - ui.shutter_at < 1200;
	if (ui.mode == MODE_VIDEO) {
		cairo_set_source_rgba(cr, 1, 1, 1, pressed ? 0.34 : 0.14);
		cairo_new_sub_path(cr);
		cairo_arc(cr, shutter_cx(), shutter_cy(), 35, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 0.92, 0.11, 0.16);
		ring(cr, shutter_cx(), shutter_cy(), 34, 3);
		if (ui.recording) {	/* stop: a square in the ring */
			cairo_rectangle(cr, shutter_cx() - 11, shutter_cy() - 11, 22, 22);
		} else {
			cairo_arc(cr, shutter_cx(), shutter_cy(), 15, 0, 2 * M_PI);
		}
		cairo_fill(cr);
	} else {
		cairo_set_source_rgba(cr, 1, 1, 1, pressed ? 0.34 : 0.14);
		cairo_new_sub_path(cr);
		cairo_arc(cr, shutter_cx(), shutter_cy(), 35, 0, 2 * M_PI);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		ring(cr, shutter_cx(), shutter_cy(), 34, 3.2);
		const char *camera_glyph = "\xee\x84\x94"; /* Segoe UI Symbol U+E114 */
		double glyph_w = zmc_text_width(camera_glyph, "Segoe UI Symbol", 26);
		upright(cr, shutter_cx(), shutter_cy());
		zmc_text(cr, camera_glyph, "Segoe UI Symbol", 26,
			shutter_cx() - glyph_w / 2, shutter_cy() - 18, 0);
		upright_over(cr);
		/* the self-timer's countdown runs round the ring */
		if (ui.timer_setting > 0) {
			double p = ui.timer_left > 0 ? 1.0 - (double)ui.timer_left / ui.timer_setting : 0;
			cairo_set_line_width(cr, 3.2);
			cairo_new_sub_path(cr);
			cairo_arc(cr, shutter_cx(), shutter_cy(), 34, -M_PI / 2, -M_PI / 2 + 2 * M_PI * p);
			zmc_accent(cr);
			cairo_stroke(cr);
		}
		if (ui.timer_setting > 0 && !ui.timer_left) {
			cairo_save(cr);
			cairo_translate(cr, shutter_cx(), shutter_cy());
			glyph(cr, "timer");
			cairo_restore(cr);
		}
	}

	/* the bottom left: the roll and the lenses */
	chrome_thumb(cr);
	chrome_button(cr, 146, zmc.height - 59, 20, false);
	cairo_save(cr);
	cairo_translate(cr, 146, zmc.height - 59);
	glyph(cr, "lenses");
	cairo_restore(cr);

	/* the flash, and how close */
	if (src.kind == SRC_QUAD && !ui.front) {
		static const char *const says[FLASH_N] = { "off", "auto", "on", "lamp" };
		double cx = flash_cx(), cy = zmc.height - 59;
		chrome_button(cr, cx, cy, 20, ui.flash >= FLASH_ON);
		cairo_set_source_rgba(cr, 1, 1, 1, ui.flash == FLASH_OFF ? 0.5 : 1);
		upright(cr, cx, cy);
		static const double bolt[6][2] = { { 2, -13 }, { -6, -1 }, { -1, -1 }, { -3, 7 }, { 6, -5 }, { 1, -5 } };
		for (int i = 0; i < 6; i++) {
			cairo_line_to(cr, cx + bolt[i][0], cy + bolt[i][1]);
		}
		cairo_close_path(cr);
		cairo_fill(cr);
		zmc_text_centred(cr, says[ui.flash], FONT_SEMIBOLD, 7.5, cx, cy + 7);
		upright_over(cr);
	}
	if (src.kind == SRC_QUAD) {
		int at = 0;
		for (int i = 0; i < N_ZOOM; i++) {
			at = quad.zoom >= zoom_stop[i] - 0.05 ? i : at;
		}
		for (int i = 0; i < N_ZOOM; i++) {
			char n[16];
			snprintf(n, sizeof(n), i == at ? "%.3g\xc3\x97" : "%.3g",
				i == at ? round(quad.zoom * 10) / 10 : zoom_stop[i]);
			cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
			cairo_new_sub_path(cr);
			cairo_arc(cr, zoom_cx(i), zoom_cy(), 16, 0, 2 * M_PI);
			cairo_fill(cr);
			chrome_button(cr, zoom_cx(i), zoom_cy(), 16, i == at);
			cairo_set_source_rgb(cr, 1, 1, 1);
			upright(cr, zoom_cx(i), zoom_cy());
			zmc_text_centred(cr, n, FONT_SEMIBOLD, 10, zoom_cx(i), zoom_cy() - 7);
			upright_over(cr);
		}
	}

	/* the status line, and anything that just happened */
	cairo_set_source_rgba(cr, 1, 1, 1, 0.62);
	char line[160];
	const char *what = src.kind == SRC_SCENE ? "test scene" :
		src.kind == SRC_REPLAY ? "file replay" : "camera";
	snprintf(line, sizeof(line), "%s%s · %s · %d fps", ui.front ? "front " : "",
		what, src.name, ui.fps);
	zmc_text(cr, line, FONT_REGULAR, 9.5, 16, thumb_y() - 18, zmc.width - 32);
	if (ui.note_until > zmc_now_ms()) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.72);
		int w = zmc_text_width(ui.note, FONT_REGULAR, 10.5) + 24;
		double y = zmc.height - 118;
		cairo_rectangle(cr, 16, y, w, 26);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, ui.note, FONT_REGULAR, 10.5, 28, y + 6, 0);
	}

	/* the "..." menu, as Windows Phone opens one */
	if (ui.menu) {
		static const char *labels[MENU_ITEMS];
		char buf[MENU_ITEMS][40];
		snprintf(buf[MENU_FACING], 40, "%s camera", ui.front ? "rear" : "front");
		const char *of = ui.mode == MODE_VIDEO ? "video" : "photo";
		snprintf(buf[MENU_SHAPE], 40, "%s shape: %s", of, shape_says[ui.shape[ui.mode]]);
		snprintf(buf[MENU_SIZE], 40, "%s size: %s", of, size_says[ui.mode][ui.size[ui.mode]]);
		snprintf(buf[MENU_GRID], 40, "framing grid: %s", ui.grid ? "on" : "off");
		snprintf(buf[MENU_TIMER], 40, "self-timer: %s", ui.timer_setting == 0 ? "off" :
			ui.timer_setting == 3 ? "3 s" : "10 s");
		const char *src_label = src.kind == SRC_SCENE ? "test scene" :
			src.kind == SRC_REPLAY ? "file replay" : "camera";
		if (src.kind == SRC_SCENE && replay_path) {
			src_label = "file replay";
		} else if (src.kind == SRC_SCENE && device_path) {
			src_label = "camera";
		}
		snprintf(buf[MENU_SOURCE], 40, "source: %s", src_label);
		snprintf(buf[MENU_ROLL], 40, "camera roll (%d)", roll_count);
		snprintf(buf[MENU_ABOUT], 40, "about");
		for (int i = 0; i < MENU_ITEMS; i++) {
			labels[i] = buf[i];
		}
		double y = 58, w = 214, x = zmc.width - w - 8, row = 44;
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_rectangle(cr, x, y, w, MENU_ITEMS * row + 12);
		cairo_fill(cr);
		cairo_set_source_rgb(cr, 0, 0, 0);
		for (int i = 0; i < MENU_ITEMS; i++) {
			zmc_text(cr, labels[i], FONT_SEMILIGHT, 15, x + 14, y + 12 + i * row + 7, w - 20);
		}
	}

	/* about: the honest card */
	if (ui.about) {
		cairo_set_source_rgba(cr, 0, 0, 0, 0.82);
		cairo_paint(cr);
		cairo_set_source_rgb(cr, 1, 1, 1);
		double y = zmc.height / 2 - 120;
		zmc_text_centred(cr, "ztCamera", FONT_SEMILIGHT, 34, zmc.width / 2, y);
		y += 56;
		cairo_set_source_rgba(cr, 1, 1, 1, 0.8);
		const char *lines[] = {
			"Lumia Camera's controls, over a phone with no",
			"camera driver yet — see camera/CAMERA-DRIVERS.md.",
			"",
			"the dials drive the test scene; a real camera,",
			"when one arrives, is driven through V4L2.",
			"",
			"photos: ~/Pictures/ztCamera (JPEG)",
			"video: the same place (MP4)",
		};
		for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
			zmc_text_centred(cr, lines[i], FONT_REGULAR, 12, zmc.width / 2, y);
			y += 22;
		}
	}
}

/* ---- the dial: the control, popped out ------------------------------------- */

static void dial_alloc(void) {
	if (!dial_sf) {
		dial_sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
			DIAL_SIZE * DIAL_SCALE, DIAL_SIZE * DIAL_SCALE);
	}
}

/* the arc: from the bottom (90°) round the left to the top (270°) */
static double dial_tick_angle(int c, int i) {
	return M_PI / 2 + M_PI * i / (double)(ctl_n[c] - 1);
}

static int dial_index_at(int c, double x, double y) {
	double a = atan2(-(y - dial_cy()), x - dial_cx()) * 180 / M_PI;
	if (a < 0) {
		a += 360;
	}
	if (a < 90 || a > 270) {	/* the flat side: whichever end is nearer */
		a = y < dial_cy() ? 270 : 90;
	}
	double i = (a - 90) / 180 * (ctl_n[c] - 1);
	int n = (int)lround(i);
	return n < 0 ? 0 : n >= ctl_n[c] ? ctl_n[c] - 1 : n;
}

static void dial_draw(void) {
	dial_alloc();
	cairo_t *cr = cairo_create(dial_sf);
	cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
	cairo_paint(cr);
	cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
	cairo_scale(cr, DIAL_SCALE, DIAL_SCALE);
	int c = ui.dial < 0 ? 0 : ui.dial;
	double cx = dial_cx(), cy = DIAL_SIZE / 2;
	if (ui.dial < 0) {
		c = ui.closing_ctl;
	}
	double anim = ui.dial_anim;
	/* the lens itself: a dark ring the ticks sit on */
	cairo_set_source_rgba(cr, 0, 0, 0, 0.55 * anim);
	cairo_set_line_width(cr, 26);
	cairo_new_sub_path(cr);
	cairo_arc(cr, cx, cy, DIAL_R, M_PI / 2, M_PI / 2 + M_PI * anim);
	cairo_stroke(cr);
	cairo_set_source_rgba(cr, 1, 1, 1, 0.22 * anim);
	cairo_set_line_width(cr, 1);
	cairo_new_sub_path(cr);
	cairo_arc(cr, cx, cy, DIAL_R + 13.5, M_PI / 2, M_PI / 2 + M_PI * anim);
	cairo_stroke(cr);
	cairo_new_sub_path(cr);
	cairo_arc(cr, cx, cy, DIAL_R - 13.5, M_PI / 2, M_PI / 2 + M_PI * anim);
	cairo_stroke(cr);
	int upto = (int)floor(anim * (ctl_n[c] - 1) + 0.5);
	for (int i = 0; i <= upto && i < ctl_n[c]; i++) {
		double a = dial_tick_angle(c, i);
		bool sel = i == ui.ctl[c], near = false;
		if (ui.dial_drag) {
			double d = fabs((a * 180 / M_PI) - ui.dial_angle);
			near = d < 12 || d > 348;
		}
		cairo_set_source_rgb(cr, 1, 1, 1);
		cairo_set_line_width(cr, sel || near ? 3 : 1.8);
		if (sel) {
			zmc_accent(cr);
			cairo_set_line_width(cr, 4);
		}
		double r0 = DIAL_R - (sel ? 20 : 12), r1 = DIAL_R + (sel ? 16 : 12);
		cairo_move_to(cr, cx + r0 * cos(a), cy + r0 * sin(a));
		cairo_line_to(cr, cx + r1 * cos(a), cy + r1 * sin(a));
		cairo_stroke(cr);
		if (ctl_n[c] <= 7) {	/* few enough to name each stop */
			char lb[24];
			snprintf(lb, sizeof(lb), "%s", ctl_opts[c][i]);
			cairo_set_source_rgba(cr, 1, 1, 1, sel ? 1.0 : 0.55);
			double lr = DIAL_R + 20;
			double lx = cx + lr * cos(a), ly = cy + lr * sin(a);
			double w = zmc_text_width(lb, FONT_REGULAR, 10.5);
			bool left = cos(a) < 0;
			zmc_text(cr, lb, FONT_REGULAR, 10.5, lx + (left ? -w - 4 : 4), ly - 5, 0);
		}
	}
	/* the value, in the middle of it */
	if (ui.dial >= 0) {
		double vx = cx + 34;
		cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
		zmc_text(cr, ctl_name[c], FONT_REGULAR, 11.5, vx, cy - 58, 0);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text(cr, ctl_opts[c][ui.ctl[c]], FONT_LIGHT, 40, vx, cy - 40, 0);
		cairo_set_source_rgba(cr, 1, 1, 1, 0.5);
		zmc_text(cr, "drag round the arc", FONT_REGULAR, 10, vx, cy + 4, 0);
	}
	cairo_destroy(cr);
	dial_rev++;
}

/* ---- what shows on the screen, every frame --------------------------------- */

static void overlay(int page) {
	(void)page;
	if (!zmg_ready()) {
		return;
	}
	turn_step();
	cairo_surface_t *controls = chrome_alloc();
	if (chrome_stale || !chrome_rev) {
		cairo_t *cr = cairo_create(controls);
		cairo_scale(cr, chrome_scale, chrome_scale);
		chrome_draw(cr);
		cairo_destroy(cr);
		chrome_stale = false;
		chrome_rev++;
	}
	/* the viewfinder: the frame's middle, filling the screen */
	if (src.kind == SRC_RAW) {
		raw_draw();
	} else if (src.kind == SRC_QUAD) {
		quad_draw();
	} else if (src.frame) {
		int fw = cairo_image_surface_get_width(src.frame), fh = cairo_image_surface_get_height(src.frame);
		double k = fmax((double)zmc.width / fw, (double)zmc.height / fh);
		double cw = zmc.width / k, chh = zmc.height / k;
		zmg_surface(src.frame, src.rev, (fw - cw) / 2, (fh - chh) / 2,
			(fw + cw) / 2, (fh + chh) / 2,
			(const struct zmg_vertex[4]){ { 0, 0, 0 }, { zmc.width, 0, 0 },
				{ 0, zmc.height, 0 }, { zmc.width, zmc.height, 0 } }, 1);
	}
	if (ui.reviewing && review_shot) {
		double r = fmin((double)zmc.width / cairo_image_surface_get_width(review_shot),
			(double)zmc.height / cairo_image_surface_get_height(review_shot));
		double w = cairo_image_surface_get_width(review_shot) * r,
			h = cairo_image_surface_get_height(review_shot) * r;
		double c[4][3] = { { (zmc.width - w) / 2, (zmc.height - h) / 2, 0 },
			{ (zmc.width + w) / 2, (zmc.height - h) / 2, 0 },
			{ (zmc.width - w) / 2, (zmc.height + h) / 2, 0 },
			{ (zmc.width + w) / 2, (zmc.height + h) / 2, 0 } };
		zmc_gpu_quad(review_shot, 0, c, 1);
	}
	zmc_gpu_quad(controls, chrome_rev,
		(double[4][3]){ { 0, 0, 0 }, { zmc.width, 0, 0 }, { 0, zmc.height, 0 },
			{ zmc.width, zmc.height, 0 } }, 1);
	if (ui.dial_anim > 0) {
		dial_draw();
		double y = dial_cy() - DIAL_SIZE / 2;
		zmc_gpu_quad(dial_sf, dial_rev,
			(double[4][3]){ { 0, y, 0 }, { DIAL_SIZE, y, 0 },
				{ 0, y + DIAL_SIZE, 0 }, { DIAL_SIZE, y + DIAL_SIZE, 0 } }, 1);
	}
	if (ui.flash_at) {
		uint32_t since = zmc_now_ms() - ui.flash_at;
		if (since < 240) {
			double a = since < 60 ? 1 : 1 - (since - 60) / 180.0;
			zmc_gpu_quad(white, 0, (double[4][3]){ { 0, 0, 0 }, { zmc.width, 0, 0 },
				{ 0, zmc.height, 0 }, { zmc.width, zmc.height, 0 } }, a);
		} else {
			ui.flash_at = 0;
		}
	}
}

/* ---- what a finger does ----------------------------------------------------- */

static void capture_or_start(void);
static void timer_fire(void);

static enum hit hit_at(double x, double y) {
	if (ui.about) {
		return HIT_VIEW;
	}
	if (ui.reviewing) {
		return in_circle(x, y, 34, 32, 24) ? HIT_BACK : HIT_VIEW;
	}
	if (ui.menu) {
		double w = 214, mx = zmc.width - w - 8;
		if (x >= mx && x <= mx + w && y >= 58 && y <= 58 + MENU_ITEMS * 44 + 12) {
			return HIT_MENU;
		}
		return HIT_VIEW;
	}
	if (ui.dial >= 0 && !ui.dial_closing) {
		double d = hypot(x - dial_cx(), y - dial_cy());
		if (d > DIAL_R - 58 && d < DIAL_R + 46) {
			return HIT_DIAL;
		}
	}
	if (in_circle(x, y, 34, 32, 22)) {
		return HIT_BACK;
	}
	if (in_circle(x, y, zmc.width - 34, 32, 22)) {
		return HIT_MORE;
	}
	for (int i = 0; i < N_CONTROLS; i++) {
		if (in_circle(x, y, ctl_cx(i), 32, 20)) {
			return HIT_CONTROL;
		}
	}
	if (in_circle(x, y, shutter_cx(), facing_cy(), 26)) {
		return HIT_FACING;
	}
	if (in_circle(x, y, shutter_cx(), video_cy(), 26)) {
		return HIT_VIDEO;
	}
	if (in_circle(x, y, shutter_cx(), shutter_cy(), 40)) {
		return HIT_SHUTTER;
	}
	if (in_circle(x, y, 146, zmc.height - 59, 24)) {
		return HIT_LENSES;
	}
	if (src.kind == SRC_QUAD) {
		if (!ui.front && in_circle(x, y, flash_cx(), zmc.height - 59, 24)) {
			return HIT_FLASH;
		}
		for (int i = 0; i < N_ZOOM; i++) {
			if (in_circle(x, y, zoom_cx(i), zoom_cy(), 21)) {
				return HIT_ZOOM;
			}
		}
	}
	if (x >= 12 && x <= 12 + THUMB_W && y >= thumb_y() - 4 && y <= thumb_y() + THUMB_H + 4) {
		return HIT_THUMB;
	}
	return HIT_VIEW;
}

static void source_cycle(void) {
	if (ui.recording) {
		note("stop recording before changing source");
		return;
	}
	if (src.kind == SRC_SCENE && !replay_path && !device_path && access(RAW_DEV, F_OK) == 0) {
		raw.cam = RAW_REAR;
		source_start(SRC_RAW);
#if HAVE_GSTREAMER
	} else if (src.kind == SRC_SCENE && !replay_path && !device_path) {
		source_start(SRC_CAM);
	} else if (src.kind == SRC_CAM || src.kind == SRC_QUAD) {
		source_start(SRC_SCENE);
#endif
	} else if (src.kind == SRC_SCENE) {
		if (replay_path) {
			source_start(SRC_REPLAY);
		} else if (device_path) {
			source_start(SRC_V4L2);
		} else {
			note("no other source (try --replay or --device)");
		}
	} else if (src.kind == SRC_REPLAY) {
		if (device_path) {
			source_start(SRC_V4L2);
		} else {
			source_start(SRC_SCENE);
		}
	} else {
		source_start(SRC_SCENE);
	}
	chrome_redraw_mark();
}

/* The other rear camera. It shows the same as the main one: this is for a lens of
 * its own, not for getting closer. */
static void lens_toggle(void) {
	if (ui.recording) {
		note("stop recording before changing cameras");
		return;
	}
	if (ui.front) {
		note("the front has one camera");
		return;
	}
	ui.second = !ui.second;
	source_start(SRC_CAM);
	note("%s", src.name);
}

static void flash_next(void) {
	ui.flash = (ui.flash + 1) % FLASH_N;
	if (ui.flash != FLASH_OFF && !light(light_now)) {
		ui.flash = FLASH_OFF;
		note("no access to the flash");
	}
	light_rest();
	chrome_redraw_mark();
}

static void zoom_to(double zoom) {
	double was = quad.zoom;
	quad.zoom = fmin(Q_ZOOM_MAX, fmax(1, zoom));
	quad.zoom_at = zmc_now_ms();
	if (lrint(was * 10) != lrint(quad.zoom * 10)) {	/* what the button says */
		chrome_redraw_mark();
	}
}

/* The slider beside the brackets: which side it is on, for who holds the phone. */
#define EV_STAYS	3500
#define EV_MOST	3.0
#define EV_POINTS	26	/* a stop, along the line */

static bool ev_shows(void) {
	return (ui.focusing || ui.focused) && ui.focus_x > 0 && quad.spot.on;
}

/* up, for them, on the screen */
static void ev_up(double *x, double *y) {
	double a = ui.held * M_PI / 180;
	*x = sin(a);
	*y = -cos(a);
}

static void ev_draw(cairo_t *cr, double cx, double cy, double s) {
	/* on their right, unless the screen ends there */
	double half = EV_MOST * EV_POINTS, off = s + 26, ax = cos(ui.angle), ay = sin(ui.angle);
	double ex = cx + (off + 34) * ax, ey = cy + (off + 34) * ay;
	double side = ex < 0 || ex > zmc.width || ey < 0 || ey > zmc.height ? -1 : 1;
	upright(cr, cx, cy);
	double x = cx + side * off, y = cy - ui.ev * EV_POINTS;
	cairo_set_line_width(cr, 1.6);
	for (int pass = 0; pass < 2; pass++) {	/* a dark edge, for bright scenes */
		cairo_set_source_rgba(cr, pass ? 1 : 0, pass ? 1 : 0, pass ? 1 : 0, pass ? 0.8 : 0.35);
		cairo_set_line_width(cr, pass ? 1.6 : 3.6);
		if (y - 14 > cy - half) {
			cairo_move_to(cr, x, cy - half);
			cairo_line_to(cr, x, y - 14);
		}
		if (y + 14 < cy + half) {
			cairo_move_to(cr, x, y + 14);
			cairo_line_to(cr, x, cy + half);
		}
		cairo_stroke(cr);
	}
	for (int pass = 0; pass < 2; pass++) {	/* a sun */
		if (pass) {
			zmc_set_rgb(cr, ui.ev != 0 ? zmc.accent : 0xffffff);
		} else {
			cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
		}
		cairo_set_line_width(cr, pass ? 1.8 : 4);
		cairo_new_sub_path(cr);
		cairo_arc(cr, x, y, 4.4, 0, 2 * M_PI);
		pass ? cairo_fill(cr) : cairo_stroke(cr);
		for (int i = 0; i < 8; i++) {
			double a = i * M_PI / 4;
			cairo_move_to(cr, x + 7 * cos(a), y + 7 * sin(a));
			cairo_line_to(cr, x + 9.5 * cos(a), y + 9.5 * sin(a));
		}
		cairo_stroke(cr);
	}
	if (ui.ev != 0) {
		char n[12];
		snprintf(n, sizeof(n), "%+.1f", ui.ev);
		cairo_set_source_rgb(cr, 1, 1, 1);
		zmc_text_centred(cr, n, FONT_SEMIBOLD, 10.5, x + side * 24, y - 7);
	}
	upright_over(cr);
}

static void ev_moved(double x, double y, double from, double ev0) {
	double ux, uy;
	ev_up(&ux, &uy);
	double ev = ev0 + (x * ux + y * uy - from) / 45;
	ev = fmax(-EV_MOST, fmin(EV_MOST, ev));
	ev = fabs(ev) < 0.12 ? 0 : ev;		/* the middle holds a little */
	if ((ev == 0) != (ui.ev == 0) || (fabs(ev) == EV_MOST) != (fabs(ui.ev) == EV_MOST)) {
		zmc_haptic("tick");
	}
	if (fabs(ev - ui.ev) > 0.01) {
		ui.ev = ev;
		chrome_redraw_mark();
	}
	ui.ev_until = zmc_now_ms() + EV_STAYS;
}

static void focus_at(double x, double y) {
	double fx, fy;
	if (src.kind != SRC_QUAD || ui.shooting || shot_taking() || !quad_place(x, y, &fx, &fy)) {
		return;
	}
	/* its light too, whatever has the lens */
	quad.spot.on = true;
	quad.spot.x = fx;
	quad.spot.y = fy;
	quad.spot.lum = 0;
	quad.spot.off = 0;
	quad.calm = 0;
	ui.ev = 0;
	ui.ev_until = zmc_now_ms() + EV_STAYS;
	if (quad.cam->lens && !ui.ctl[1]) {
		quad_focus_start(fx, fy);
	}
	ui.focus_x = x;
	ui.focus_y = y;
	ui.focusing = true;
	ui.focused = false;
	ui.focus_at = zmc_now_ms();
	zmc_haptic("tick");
	chrome_redraw_mark();
}

/* Rear only; the driver limits how many moves one load may make. */
static void aperture_toggle(void) {
	if (raw.cam != RAW_REAR) {
		note("only the rear camera has an aperture");
		return;
	}
	bool to24 = !raw.f24;
	if (raw_say(to24 ? "ap24" : "ap15")) {
		raw.f24 = to24;
		note("aperture F%s", to24 ? "2.4" : "1.5");
	} else {
		note("the aperture did not move");
	}
}

static void facing_toggle(void) {
	if (ui.recording && src.kind == SRC_QUAD) {
		note("stop recording before changing cameras");
		return;
	}
	static bool ir_parked;	/* IR has no picture yet: the test scene shows, the next tap is rear */
	if (src.kind == SRC_RAW || ir_parked) {
		/* rear, front, IR, each from the one before */
		raw.cam = ir_parked ? RAW_REAR : raw.cam == RAW_REAR ? RAW_FRONT : RAW_IR;
		ui.front = raw.cam == RAW_FRONT;
		ir_parked = raw.cam == RAW_IR;
		source_start(SRC_RAW);
		return;
	}
#if HAVE_GSTREAMER
	if (src.kind == SRC_CAM || src.kind == SRC_QUAD) {
		ui.front = !ui.front;
		source_start(SRC_CAM);
		return;
	}
#endif
	if (src.kind != SRC_SCENE) {
		note("front/rear selection is available in test scene only");
		return;
	}
	ui.front = !ui.front;
	note("%s test scene", ui.front ? "front" : "rear");
}

static void dial_open(int c) {
	ui.dial = c;
	ui.dial_closing = false;
	ui.dial_anim = 0.01;
	ui.closing_ctl = c;
	chrome_redraw_mark();
	zmc_haptic("tick");
}

static void dial_close(void) {
	if (ui.dial < 0) {
		return;
	}
	ui.closing_ctl = ui.dial;
	ui.dial_closing = true;
	zmc_haptic("tap");
}

static void capture_or_start(void) {
	if (ui.mode == MODE_VIDEO) {
		if (ui.recording) {
			record_stop("recorded");
		} else {
			record_start();
		}
		return;
	}
	if (ui.timer_setting > 0) {
		ui.timer_left = ui.timer_setting;
		chrome_redraw_mark();
		return;
	}
	capture_photo();
}

static void timer_fire(void) {
	ui.timer_left = -1;
	capture_photo();
}

/* the gallery, on this video: it has the player */
static bool film_open(const char *path) {
	const char *home = getenv("HOME");
	char app[320];
	snprintf(app, sizeof(app), "%s/.local/share/ztos/apps/ca.ztos.gallery", home ? home : "");
	if (access(app, X_OK) != 0) {
		return false;
	}
	pid_t pid = fork();
	if (pid == 0) {
		if (fork() == 0) {
			setsid();
			execl(app, app, path, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	return pid > 0 && waitpid(pid, NULL, 0) == pid;
}

static void review_open(void) {
	if (is_film(last_path)) {
		if (ui.recording) {
			note("stop recording first");
		} else if (!film_open(last_path)) {
			note("the gallery, which plays videos, is not installed");
		}
		return;
	}
	cairo_surface_destroy(review_shot);
	review_shot = NULL;
	if (last_path[0]) {
		review_shot = photo_load(last_path, 2048);
	}
	if (review_shot) {
		ui.reviewing = true;
		chrome_redraw_mark();
	} else {
		note("nothing in the roll yet");
	}
}

static bool touch(int phase, int id, double x, double y, uint32_t time) {
	static enum hit down = HIT_NONE;
	static int ctl_i, menu_i;
	static double down_x, down_y, last_x, last_y, ev_from, ev_was;
	/* two fingers on the viewfinder: closer or further, and no tap for either of them */
	static struct { int id; bool on; double x, y; } finger[2];
	static bool pinched;
	static double pinch_from, zoom_from;
	int f = phase == 0 ? (finger[0].on ? 1 : 0) : finger[1].on && finger[1].id == id ? 1 : 0;
	if (phase <= 1) {
		finger[f].id = id;
		finger[f].on = true;
		finger[f].x = x;
		finger[f].y = y;
	} else {
		finger[f].on = false;
	}
	if (phase == 0 && f == 1) {
		if (down != HIT_VIEW || src.kind != SRC_QUAD || ui.menu || ui.about) {
			finger[1].on = false;
			return false;
		}
		pinched = true;
		ui.ev_drag = false;
		pinch_from = fmax(20, hypot(finger[0].x - finger[1].x, finger[0].y - finger[1].y));
		zoom_from = quad.zoom;
		return true;
	}
	if (pinched) {
		if (phase == 1 && finger[0].on && finger[1].on) {
			zoom_to(zoom_from * hypot(finger[0].x - finger[1].x, finger[0].y - finger[1].y) / pinch_from);
		}
		pinched = finger[0].on || finger[1].on;
		return true;
	}
	/* Wayland touch-up has no coordinates; retain the last finger position. */
	if (phase == 0 || phase == 1) {
		last_x = x;
		last_y = y;
	} else if (phase == 2) {
		x = last_x;
		y = last_y;
	}
	if (phase == 0) {
		down = hit_at(x, y);
		down_x = x;
		down_y = y;
		ctl_i = menu_i = -1;
		if (down == HIT_CONTROL) {
			for (int i = 0; i < N_CONTROLS; i++) {
				if (in_circle(x, y, ctl_cx(i), 32, 20)) {
					ctl_i = i;
				}
			}
		} else if (down == HIT_MENU) {
			menu_i = (int)((y - 58 - 6) / 44);
			if (menu_i < 0 || menu_i >= MENU_ITEMS) {
				menu_i = -1;
			}
		} else if (down == HIT_DIAL) {
			ui.dial_drag = true;
			int c = ui.dial;
			ui.dial_angle = atan2(-(y - dial_cy()), x - dial_cx()) * 180 / M_PI;
			if (ui.dial_angle < 0) {
				ui.dial_angle += 360;
			}
			int v = dial_index_at(c, x, y);
			if (v != ui.ctl[c]) {
				ui.ctl[c] = v;
				zmc_haptic("tick");
			}
		} else if (down == HIT_SHUTTER && ui.mode == MODE_PHOTO) {
			ui.shutter_at = time;
			ui.focus_x = 0;
			if (src.kind == SRC_QUAD && quad.cam->lens && !ui.ctl[1] && quad.af.state != AF_HOLD &&
					!quad_focus_busy() && !shot_taking()) {
				quad_focus_start(0.5, 0.5);
			}
			ui.focusing = true;
			ui.focused = false;
			ui.focus_at = time;
			chrome_redraw_mark();
			zmc_haptic("tick");
		}
		return true;
	}
	/* beside the brackets or anywhere else: up is brighter, down darker */
	if (phase == 1 && down == HIT_VIEW && ev_shows() && ui.dial < 0 && !ui.menu && !ui.about && !shot_taking()) {
		double ux, uy;
		ev_up(&ux, &uy);
		double up = (x - down_x) * ux + (y - down_y) * uy, across = (x - down_x) * uy - (y - down_y) * ux;
		if (!ui.ev_drag && fabs(up) > 12 && fabs(up) > fabs(across)) {
			ui.ev_drag = true;
			ev_from = x * ux + y * uy;
			ev_was = ui.ev;
		}
		if (ui.ev_drag) {
			ev_moved(x, y, ev_from, ev_was);
		}
		return true;
	}
	if (phase == 1 && ui.dial_drag) {
		int c = ui.dial;
		ui.dial_angle = atan2(-(y - dial_cy()), x - dial_cx()) * 180 / M_PI;
		if (ui.dial_angle < 0) {
			ui.dial_angle += 360;
		}
		int v = dial_index_at(c, x, y);
		if (v != ui.ctl[c]) {
			ui.ctl[c] = v;
			zmc_haptic("tick");
		}
		return true;
	}
	if (phase != 2) {
		return true;
	}
	bool moved = fabs(x - down_x) > 24 || fabs(y - down_y) > 24;
	bool off = moved && down != HIT_DIAL && down != HIT_VIEW;
	if (ui.dial_drag) {
		ui.dial_drag = false;
		return true;
	}
	if (ui.ev_drag) {
		ui.ev_drag = false;
		return true;
	}
	switch (down) {
	case HIT_BACK:
		if (!off) {
			if (ui.reviewing) {
				ui.reviewing = false;
				chrome_redraw_mark();
			} else {
				zmc_quit();
			}
		}
		break;
	case HIT_MORE:
		if (!off) {
			ui.menu = !ui.menu;
			zmc_haptic("tap");
			chrome_redraw_mark();
		}
		break;
	case HIT_CONTROL:
		if (!off && ui.dial == ctl_i && !ui.dial_closing) {
			dial_close();
		} else if (!off) {
			dial_open(ctl_i);
		}
		break;
	case HIT_SHUTTER:
		ui.focusing = ui.focused = false;
		ui.shutter_at = 0;
		if (off) {
			chrome_redraw_mark();
			break;
		}
		capture_or_start();
		chrome_redraw_mark();
		break;
	case HIT_VIDEO:
		if (!off) {
			if (ui.recording) {
				record_stop("recorded");
			}
			ui.mode = ui.mode == MODE_PHOTO ? MODE_VIDEO : MODE_PHOTO;
			zmc_haptic("tap");
			chrome_redraw_mark();
		}
		break;
	case HIT_FACING:
		if (!off) {
			facing_toggle();
			zmc_haptic("tap");
		}
		break;
	case HIT_LENSES:
		if (!off) {
			if (src.kind == SRC_RAW) {
				aperture_toggle();
			} else if (src.kind == SRC_QUAD) {
				lens_toggle();
			} else {
				source_cycle();
			}
			zmc_haptic("tap");
		}
		break;
	case HIT_FLASH:
		if (!off) {
			flash_next();
			zmc_haptic("tap");
		}
		break;
	case HIT_ZOOM:
		for (int i = 0; !off && i < N_ZOOM; i++) {
			if (in_circle(down_x, down_y, zoom_cx(i), zoom_cy(), 21)) {
				zoom_to(zoom_stop[i]);
				zmc_haptic("tap");
			}
		}
		break;
	case HIT_THUMB:
		if (!off) {
			review_open();
			zmc_haptic("tap");
		}
		break;
	case HIT_MENU:
		if (!off) {
			switch (menu_i) {
			case MENU_FACING: facing_toggle(); break;
			case MENU_SHAPE:
			case MENU_SIZE:
				if (ui.recording) {
					note("stop recording first");
					break;
				}
				if (menu_i == MENU_SHAPE) {
					ui.shape[ui.mode] = (enum shape)((ui.shape[ui.mode] + 1) % SHAPE_N);
				} else {
					ui.size[ui.mode] = (ui.size[ui.mode] + 1) % size_n[ui.mode];
				}
				ui.focusing = ui.focused = false;	/* the brackets' place moves */
				kept_save();
				zmc_haptic("tap");
				chrome_redraw_mark();
				return true;	/* it stays open, to go on to the next */
			case MENU_GRID: ui.grid = !ui.grid; kept_save(); break;
			case MENU_TIMER: ui.timer_setting = ui.timer_setting == 0 ? 3 : ui.timer_setting == 3 ? 10 : 0;
				break;
			case MENU_SOURCE: source_cycle(); break;
			case MENU_ROLL: ui.menu = false; review_open(); return true;
			case MENU_ABOUT: ui.about = true; break;
			}
			ui.menu = false;
			zmc_haptic("tap");
			chrome_redraw_mark();
		}
		break;
	case HIT_VIEW:
		if (ui.about) {
			ui.about = false;
			chrome_redraw_mark();
		} else if (ui.menu) {
			ui.menu = false;
			chrome_redraw_mark();
		} else if (ui.dial >= 0 && !ui.dial_closing) {
			dial_close();
		} else if (ui.timer_left > 0) {
			ui.timer_left = -1;	/* a tap cancels the self-timer */
			chrome_redraw_mark();
		} else if (!moved && !ui.reviewing) {
			focus_at(x, y);
		}
		break;
	default:
		break;
	}
	return true;
}

/* ---- the frame clock -------------------------------------------------------- */

static void v4l2_ready(int fd, void *data);

/* A frame is taken when it comes and not when the clock next looks: the two are not
 * quite the same speed, and a video would miss one now and then. */
static void quad_ready(int fd, void *data) {
	(void)fd;
	(void)data;
	if (!quad_poll()) {
		return;
	}
#if HAVE_X264
	if (ui.recording && !rec.on) {
		quad_to_frame();
	}
#else
	if (ui.recording) {
		quad_to_frame();
	}
#endif
	frame_arrived();
	zmc_present();
}

static void tick(void) {
	uint32_t now = zmc_now_ms();
	static uint32_t last_scene;
	if (ui.dial >= 0 && !ui.dial_closing) {
		ui.dial_anim = fmin(1, ui.dial_anim + 0.16);
	} else if (ui.dial_closing) {
		ui.dial_anim -= 0.2;
		if (ui.dial_anim <= 0) {
			ui.dial_anim = 0;
			ui.dial_closing = false;
			ui.dial = -1;
			chrome_redraw_mark();
		}
	}
	bool seeks = src.kind == SRC_QUAD && quad.cam->lens;	/* or the brackets only show the time */
	if (ui.focused && src.kind == SRC_QUAD && !ui.shutter_at && !ui.ev_drag &&
			(ev_shows() ? (int32_t)(now - ui.ev_until) > 0 : seeks && now - ui.focus_at > 900)) {
		ui.focused = false;
		chrome_redraw_mark();
	}
	if (ui.focusing && !ui.focused && (seeks ? !quad_focus_busy() : now - ui.focus_at > 550)) {
		ui.focus_at = now;
		ui.focusing = false;
		ui.focused = true;
		chrome_redraw_mark();
	}
	if (ui.timer_left > 0) {
		static uint32_t last_second;
		if (now / 1000 != last_second) {
			last_second = now / 1000;
			ui.timer_left--;
			zmc_haptic(ui.timer_left == 0 ? "click" : "tick");
			chrome_redraw_mark();
			if (ui.timer_left == 0) {
				timer_fire();
			}
		}
	}
	static uint32_t blink;		/* the clock and its dot; all the controls are drawn anew for it */
	if (ui.recording && now / 600 != blink) {
		blink = now / 600;
		chrome_redraw_mark();
	}
	if (chrome_stale || ui.dial_anim > 0 || ui.turning) {
		zmc_present();
	}
	if (now - last_scene >= FPS_MS - 8) {	/* the timer is a little early now and then */
		last_scene = now;
		save_finish();
		still_look();
		held_look();
#if HAVE_X264
		film_finish(false);
#endif
		if (src.kind == SRC_RAW) {
			uint32_t was = raw.seq;
			const char *why = raw_poll();
			if (why) {
				note("camera: %s", why);
				source_start(SRC_SCENE);
			} else if (raw.seq != was) {
				frame_arrived();
			}
		} else if (src.kind == SRC_QUAD) {
			if (ui.shooting && shot_ready()) {
				capture_photo();
			}
			shot_look();
			quad_ready(quad.fd, NULL);	/* also what restarts a camera that stopped */
		} else if (src.kind == SRC_SCENE) {
			scene_frame(now / 1000.0);
			frame_arrived();
#if HAVE_GSTREAMER
		} else if (src.kind == SRC_CAM && gst_sink) {
			GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(gst_sink), 0);
			if (sample) {
				GstBuffer *buf = gst_sample_get_buffer(sample);
				GstMapInfo map;
				if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
					uint8_t *out = (uint8_t *)cairo_image_surface_get_data(src.frame);
					int stride = cairo_image_surface_get_stride(src.frame);
					if (stride == src.w * 4 && map.size >= (size_t)stride * src.h) {
						memcpy(out, map.data, (size_t)stride * src.h);
					} else {
						for (int y = 0; y < src.h; y++) {
							memcpy(out + (size_t)y * stride, map.data + (size_t)y * src.w * 4, src.w * 4);
						}
					}
					cairo_surface_mark_dirty(src.frame);
					src.rev++;
					gst_buffer_unmap(buf, &map);
					frame_arrived();
				}
				gst_sample_unref(sample);
			}
#endif
		} else if (src.kind == SRC_REPLAY && src.map) {
			size_t n = src.size / src.frame_bytes;
			size_t i = (size_t)(now / 1000.0 * src.rate) % n;
			yuyv_frame((const uint8_t *)src.map + i * src.frame_bytes);
			frame_arrived();
		}
		zmc_present();
	}
}

static void v4l2_ready(int fd, void *data) {
	struct v4l2_buffer b;
	memset(&b, 0, sizeof(b));
	b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	b.memory = V4L2_MEMORY_MMAP;
	if (ioctl(fd, VIDIOC_DQBUF, &b) != 0) {
		return;
	}
	if (b.index >= (unsigned)src.nbuf) return;
	if (!(b.flags & V4L2_BUF_FLAG_ERROR) &&
			b.bytesused >= src.stride * src.h &&
			src.buf[b.index].len >= src.stride * src.h) {
		yuyv_frame((const uint8_t *)src.buf[b.index].start);
	}
	ioctl(fd, VIDIOC_QBUF, &b);
	frame_arrived();
	zmc_present();
}

/* ---- running ---------------------------------------------------------------- */

static double render(cairo_t *cr, int page) {
	/* the page is the black behind the viewfinder; everything else is drawn
	 * over it on the GPU, every frame */
	(void)page;
	cairo_set_source_rgb(cr, 0, 0, 0);
	cairo_paint(cr);
	return zmc.height;
}

static bool back(void) {
	if (ui.about || ui.menu || ui.reviewing || ui.timer_left > 0) {
		ui.about = ui.menu = ui.reviewing = false;
		ui.timer_left = -1;
		chrome_redraw_mark();
		return true;
	}
	if (ui.dial >= 0) {
		dial_close();
		return true;
	}
	return false;
}

static void arrived(int page) {
	(void)page;
	grain_make();
	white_make();
	roll_scan();
	thumb_load();
#if HAVE_GSTREAMER
	source_start(device_path ? SRC_V4L2 : replay_path ? SRC_REPLAY :
		access(RAW_DEV, F_OK) == 0 ? SRC_RAW : SRC_CAM);
#else
	source_start(device_path ? SRC_V4L2 : replay_path ? SRC_REPLAY :
		access(RAW_DEV, F_OK) == 0 ? SRC_RAW : SRC_SCENE);
#endif
	if (src.kind == SRC_SCENE) {
		snprintf(src.name, sizeof(src.name), "test scene 640x480");
	}
	zmc_every(FPS_MS, tick);
}

static const struct zmc_app camera = {
	.app_id = "ztcamera", .title = "Camera", .caps = "ZTCAMERA",
	.render = render, .back = back, .arrived = arrived, .overlay = overlay,
	.touch = touch, .two_fingers = true, .fixed = true, .overlay_above_header = true,
};

/* ---- one picture of it all, with no display at all -------------------------- */

/* Used for the reference shots (--render), and by nothing on the phone: the
 * same drawing calls the live app makes, put straight into a PNG. */
static int render_png(const char *path, int dial) {
	zmc.width = 360;
	zmc.height = 740;
	zmc.scale = 2;
	zmc.accent = zmc_config_accent();
	/* what arrived() would have: a scene, its grain, the roll */
	grain_make();
	white_make();
	roll_scan();
	thumb_load();
	source_start(SRC_SCENE);
	int scale = 2;
	cairo_surface_t *out = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
		zmc.width * scale, zmc.height * scale);
	cairo_t *cr = cairo_create(out);
	cairo_scale(cr, scale, scale);
	if (src.kind == SRC_SCENE) {
		scene_frame(9.75);
	}
	int fw = cairo_image_surface_get_width(src.frame), fh = cairo_image_surface_get_height(src.frame);
	double k = fmax((double)zmc.width / fw, (double)zmc.height / fh);
	double cw = zmc.width / k, ch = zmc.height / k;
	cairo_save(cr);
	cairo_scale(cr, k, k);
	cairo_translate(cr, -(fw - cw) / 2, -(fh - ch) / 2);
	cairo_set_source_surface(cr, src.frame, 0, 0);
	cairo_paint(cr);
	cairo_restore(cr);
	ui.dial = dial;
	ui.dial_anim = 1;
	if (dial >= 0) {
		dial_draw();
		cairo_save(cr);
		cairo_translate(cr, 0, dial_cy() - DIAL_SIZE / 2);
		cairo_scale(cr, (double)DIAL_SIZE / (DIAL_SIZE * DIAL_SCALE),
			(double)DIAL_SIZE / (DIAL_SIZE * DIAL_SCALE));
		cairo_set_source_surface(cr, dial_sf, 0, 0);
		cairo_paint(cr);
		cairo_restore(cr);
	}
	chrome_draw(cr);
	cairo_destroy(cr);
	int r = cairo_surface_write_to_png(out, path) == CAIRO_STATUS_SUCCESS ? 0 : 1;
	cairo_surface_destroy(out);
	return r;
}

static void usage(void) {
	fprintf(stderr,
		"ztcamera: the camera, in the Lumia Camera look\n"
		"\n"
		"  ztcamera [--front] [--device /dev/videoN] [--replay FILE [--size WxH] [--rate R]]\n"
		"  ztcamera --render OUT.png [dial 0-4]\n"
		"\n"
		"Without --device or --replay it draws its own test scene, which the\n"
		"manual controls (exposure, white balance, ISO, shutter, focus) drive.\n");
}

int main(int argc, char **argv) {
	const char *home = getenv("HOME");
	snprintf(roll_dir, sizeof(roll_dir), "%s/Pictures/" ROLL_DIR, home ? home : ".");
	char pics[240];
	snprintf(pics, sizeof(pics), "%s/Pictures", home ? home : ".");
	mkdir(pics, 0755);
	mkdir(roll_dir, 0755);	/* captures fail quietly without it */
	int dial_arg = -1;
	const char *out_png = NULL;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--device") && i + 1 < argc) {
			device_path = argv[++i];
		} else if (!strcmp(argv[i], "--replay") && i + 1 < argc) {
			replay_path = argv[++i];
		} else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
			sscanf(argv[++i], "%dx%d", &replay_w, &replay_h);
		} else if (!strcmp(argv[i], "--rate") && i + 1 < argc) {
			replay_rate = atof(argv[++i]);
		} else if (!strcmp(argv[i], "--render") && i + 1 < argc) {
			out_png = argv[++i];
		} else if (!strcmp(argv[i], "dial") && i + 1 < argc) {
			dial_arg = atoi(argv[++i]);
		} else if (!strcmp(argv[i], "--front")) {
			ui.front = true;
		} else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
			usage();
			return 0;
		} else {
			usage();
			return 2;
		}
	}
	if (out_png) {
		if (dial_arg < -1 || dial_arg >= N_CONTROLS) return 2;
		return render_png(out_png, dial_arg);
	}
#if !HAVE_GSTREAMER
	if (!device_path && !replay_path && access("/dev/video0", R_OK | W_OK) == 0) {
		device_path = "/dev/video0";
	}
#endif
	if (home) {
		snprintf(kept_path, sizeof(kept_path), "%s/.config/ztcamera", home);
		kept_load();
	}
	for (int i = 0; i < 6; i++) {
		signal((const int[]){ SIGTERM, SIGINT, SIGHUP, SIGSEGV, SIGABRT, SIGBUS }[i], light_killed);
	}
	int status = zmc_run(&camera, 0);
	record_stop(NULL);
	for (int i = 0; i < 300 && save.busy && !__atomic_load_n(&save.done, __ATOMIC_ACQUIRE); i++) {
		usleep(10000);		/* a photo half written would be lost */
	}
#if HAVE_X264
	film_finish(true);
#endif
	source_stop();
	return status;
}
