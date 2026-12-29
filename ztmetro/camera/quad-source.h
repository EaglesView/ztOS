// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The OnePlus 6's cameras, straight from the kernel's camss: front (Sony IMX371),
 * main (IMX519) and second (IMX376), which sees the same as the main one, 1.06
 * times larger, and is no telephoto lens.
 *
 * The front's colour filters come in 2x2 blocks (Quad Bayer) while the driver calls the
 * frame a plain Bayer one: developed as that, it is grey with a lattice of dots.
 * Here each block becomes one pixel, 4656x3448 down to 2328x1724, which is a plain
 * Bayer frame again and has a quarter of the noise power. The GPU does the rest.
 *
 * The main one is a plain Bayer sensor with three useful ways to send: all of it at
 * half size (30 a second), all of it in full (11), or its middle in full (22), which
 * is what zoom uses.
 *
 * All numbers were measured on the phone, none are from a vendor's tuning (the front's
 * here; the rear's in the same way, but for the matrix and the corners):
 * - black 64.2 of 1023, from ladders of exposures at both ends of the gain
 * - analogue gain 1024/(1024-g), at most 1.88 (16 for the main one)
 * - white: daylight and warm light lie on a line in log(G/R), log(G/B)
 * - the colour matrix: 15 surfaces of one scene against a calibrated phone's photo,
 *   checked by leaving each out in turn
 * - corner fall-off: a white sheet
 * Included by ztcamera.c after raw-source.h, whose GL helpers it uses.
 */
#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <linux/media-bus-format.h>
#include <poll.h>
#include <sys/sysmacros.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#define Q_BUFS		8
#define Q_MERGE 6		/* frames a photo is made of */
#define Q_MERGE_FULL 4		/* of the main sensor's full 16 MP: they take 88 ms each */
#define Q_SHORT 8		/* and one this much darker, for what is too bright in them */
#define Q_CLOSER 1.7		/* the zoom from which the main sensor sends its middle in full */
#define Q_WIDER 1.62		/* and below which that middle no longer covers the picture */
#define Q_ZOOM_MAX 6.0

enum quad_mode { QUAD_FRONT, QUAD_MAIN, QUAD_MAIN_FULL, QUAD_MAIN_CLOSE, QUAD_SECOND };

struct quad_cam {
	const char *sensor, *lens, *name;	/* entities by how their names begin */
	int sw, sh;		/* what the sensor sends */
	bool blocks;		/* Quad Bayer: 2x2 of it to a pixel */
	bool pdaf;		/* every fourth blue pixel is there for focus, not colour */
	int mw, mh;		/* pixels of that worth having */
	int x0, y0, fw, fh;	/* and where they lie in the lens's whole picture */
	double line;		/* seconds a line */
	int blank, margin;	/* lines between frames at full rate; exposure ends this much earlier */
	int lines, lines_dim;	/* the longest exposure at full frame rate, and in the dark */
	double again_max, again_fast;	/* past the second, frames get longer first */
	double dim;		/* seconds x gain past which a photo wants the flash */
	int dgain;		/* what the driver calls a digital gain of 1 */
	float black;
	double day[2], warm[2], level;	/* white: log(G/R), log(G/B); level: the matrix's own */
	double keep;		/* how much of a warm light's colour stays in the picture */
	float floor, shot;	/* noise of a pixel, in quarters of a step, squared */
	float noise;		/* of the finished picture, beside the front camera's */
	float ccm[9];		/* column first */
};

/* The rear matrix is NOT fitted to a reference yet: plain, moderate, whites stay
 * white. Its whites are measured: the flash LEDs, and a warm lamp, on paper and white Lego. */
#define Q_REAR_WHITE { 0.780, 0.630 }, { 0.270, 1.260 }, 1, 0.15
#define Q_REAR_CCM { 1.75f, -.25f, -.02f, -.62f, 1.50f, -.60f, -.13f, -.25f, 1.62f }

static const struct quad_cam quad_cams[] = {
	[QUAD_FRONT] = { "imx371", NULL, "front camera (IMX371)", 4656, 3496, true, false,
		2328, 1724, 0, 0, 2328, 1724,	/* the last rows of it are empty */
		11.53e-6, 56, 10, 3542, 7225, 1.88, 1.88, 9, 1024, 64.2f,
		{ 0.8629, 0.5596 }, { 0.3784, 1.1086 }, 1.065, 0.35, 80, 1.4f, 1,
		{ 2.561f, -0.163f, 0.013f, -1.493f, 1.422f, -0.445f, -0.068f, -0.259f, 1.432f } },
	[QUAD_MAIN] = { "imx519", "lc898217xc 16", "main camera (IMX519)", 2328, 1748, false, false,
		2328, 1748, 0, 0, 2328, 1748,
		13.47e-6, 727, 32, 2443, 4950, 16, 8, 1.6, 256, 64.5f, Q_REAR_WHITE, 15, .15f, 1, Q_REAR_CCM },
	[QUAD_MAIN_FULL] = { "imx519", "lc898217xc 16", "main camera (IMX519)", 4656, 3496, false, false,
		4656, 3496, 0, 0, 4656, 3496,
		24.62e-6, 70, 32, 3534, 4000, 16, 4, 1.6, 256, 64, Q_REAR_WHITE, 40, .5f, 1.6f, Q_REAR_CCM },
	[QUAD_MAIN_CLOSE] = { "imx519", "lc898217xc 16", "main camera (IMX519), close", 3840, 2160, false, false,
		3840, 2160, 408, 668, 4656, 3496,
		21.05e-6, 1, 32, 2129, 3170, 16, 8, 1.6, 256, 64, Q_REAR_WHITE, 40, .5f, 1.6f, Q_REAR_CCM },
	[QUAD_SECOND] = { "imx376", "lc898217xc 17", "second camera (IMX376)", 2592, 1940, false, true,
		2592, 1940, 0, 0, 2592, 1940,
		7.03e-6, 2796, 20, 4716, 11800, 1.88, 1.88, 0.2, 1024, 64, Q_REAR_WHITE, 143, .9f, 1.2f, Q_REAR_CCM },
};

static struct {
	const struct quad_cam *cam;
	enum quad_mode mode;
	int w, h, wx, wy;	/* the picture: this much of the frame, from there */
	double zoom;
	uint32_t zoom_at;
	int fd, sub, lens;
	char lens_path[96];
	void *map[Q_BUFS];
	size_t len[Q_BUFS];
	int nbuf;
	uint16_t *bin;		/* the newest frame, at 4 x the sensor's scale */
	size_t room;
	uint32_t seq, drawn, filmed;
	int turn;		/* the video's picture against the phone's: degrees, against the clock */
	bool behind;		/* a video's frame is with the GPU, to be fetched */
	int64_t behind_when;
	uint32_t got, since;	/* frames since the start, and when the last one or the start was */
	int tries;
	int64_t when;		/* the middle of the newest frame's exposure: ns, CLOCK_MONOTONIC */
	unsigned skipped;	/* frames the sensor made that did not get here */
	double shown;		/* video: the zoom on its way to where it is wanted */
	int lines, settle, calm;	/* calm: frames since the exposure last had to change */
	double again, k;	/* k: what the GPU multiplies by */
	double lum;		/* log-mean green per line and gain */
	double lift;		/* brighter than usual: a scene that is all one tone */
	double peak;		/* the brightest of the frame, 1 is the sensor's end */
	double mean[3], warm;
	bool warm_set;
	struct { bool on; double x, y, lum; int off; } spot;	/* light is measured there: 0..1 of the frame */
	unsigned tex, mid, out, fbo, small, fbo2, film, planes[2];
	int tw, th;		/* the textures' size */
	int prog, green, fin, nv12, plain;
	struct {
		enum af_state state;
		int pos, wait, from, to, step;	/* of the lens; frames to let go by; the sweep */
		double best, worst, base, x, y;	/* sharpness; the place, 0..1 of the frame */
		int best_pos, n, off;
		bool weak;	/* nothing there to focus on */
	} af;
} quad = { .cam = quad_cams, .w = 2328, .h = 1724, .zoom = 1, .shown = 1, .fd = -1, .sub = -1, .lens = -1,
	.again = 1, .k = 1, .lines = 3542, .lift = 1, .peak = 1, .af = { .x = .5, .y = .5 } };

/* of the camera in use */
#define Q_SW (quad.cam->sw)
#define Q_SH (quad.cam->sh)
#define Q_W (quad.w)
#define Q_H (quad.h)
#define Q_BLACK (quad.cam->black)
#define Q_LINE (quad.cam->line)
#define Q_LINES (quad.cam->lines)
#define Q_LINES_DIM (quad.cam->lines_dim)
#define Q_FLICKER (1 / 120. / quad.cam->line)	/* whole periods of 60 Hz light show no bands */
#define Q_AGAIN_MAX (quad.cam->again_max)

/* Video keeps the sensor's 30 frames a second whatever the light: no exposure is longer
 * than one, gain makes up for it, and the noise stays. The zoom is all from the half-size
 * read-out, since changing over takes the picture away for a moment. */
#define Q_FILM (ui.mode == MODE_VIDEO)

/* ---- the kernel's side ---- */

static bool quad_node_path(const struct media_entity_desc *e, char *to, size_t size) {
	char path[80], line[128], dev[80] = "";
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/uevent", e->dev.major, e->dev.minor);
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "DEVNAME=%79s", dev) == 1) {
			break;
		}
	}
	if (f) {
		fclose(f);
	}
	snprintf(to, size, "/dev/%s", dev);
	return dev[0] != 0;
}

static int quad_node(const struct media_entity_desc *e) {
	char path[96];
	return quad_node_path(e, path, sizeof(path)) ? open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK) : -1;
}

static bool quad_ctl(uint32_t id, int v) {
	struct v4l2_ext_control c = { .id = id, .value = v };
	struct v4l2_ext_controls cs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &c };
	return ioctl(quad.sub, VIDIOC_S_EXT_CTRLS, &cs) == 0;
}

static void quad_expose(int lines, double again) {
	int g = (int)lrint(1024 - 1024 / fmin(again, Q_AGAIN_MAX));
	/* the frame grows with the exposure, never the other way round */
	int blank = lines > Q_LINES ? lines + quad.cam->margin - Q_SH : quad.cam->blank;
	if (lines > quad.lines) {
		quad_ctl(V4L2_CID_VBLANK, blank);
	}
	quad_ctl(V4L2_CID_EXPOSURE, lines);
	if (lines <= quad.lines) {
		quad_ctl(V4L2_CID_VBLANK, blank);
	}
	quad_ctl(V4L2_CID_ANALOGUE_GAIN, g < 0 ? 0 : g);
	quad.lines = lines;
	quad.again = again;
	quad.settle = 3;
	quad.calm = 0;
}

/* Where the lens goes: low is near. The driver leaves out a value it was given last,
 * even over a power cut, hence the step beside it. */
static void quad_lens(int pos) {
	quad.af.pos = pos;
	if (quad.lens >= 0) {
		struct v4l2_ext_control c = { .id = V4L2_CID_FOCUS_ABSOLUTE };
		struct v4l2_ext_controls cs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &c };
		for (int i = 1; i >= 0; i--) {
			c.value = pos + i;
			ioctl(quad.lens, VIDIOC_S_EXT_CTRLS, &cs);
		}
	}
}

static void quad_close(void) {
	/* The lens first: with its motor powered, half of the main sensor's starts give no
	 * frame. (Its driver keeps the power a second longer; a udev rule makes that 0.) */
	if (quad.lens >= 0) {
		close(quad.lens);
		quad.lens = -1;
	}
	if (quad.fd >= 0) {
		zmc_watch_fd(quad.fd, NULL, NULL);
		int type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
		ioctl(quad.fd, VIDIOC_STREAMOFF, &type);
		for (int i = 0; i < quad.nbuf; i++) {
			munmap(quad.map[i], quad.len[i]);
		}
		close(quad.fd);
	}
	if (quad.sub >= 0) {
		close(quad.sub);
	}
	quad.nbuf = 0;
	quad.fd = quad.sub = -1;
}

static bool quad_queue(unsigned i) {
	struct v4l2_plane p = { 0 };
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_MMAP,
		.index = i, .m.planes = &p, .length = 1 };
	return ioctl(quad.fd, VIDIOC_QBUF, &b) == 0;
}

/* sensor -> csiphy -> csid0 -> vfe0's first raw output -> its video node */
static bool quad_route(int media) {
	enum { SENSOR, PHY, CSID, RDI, VIDEO, N };
	const char *const names[N] = { quad.cam->sensor, "msm_csiphy", "msm_csid0", "msm_vfe0_rdi0", "msm_vfe0_video0" };
	struct media_entity_desc e, at[N];
	bool have[N] = { false };
	uint32_t phy = 0;
	memset(&e, 0, sizeof(e));
	for (e.id = MEDIA_ENT_ID_FLAG_NEXT; ioctl(media, MEDIA_IOC_ENUM_ENTITIES, &e) == 0; e.id |= MEDIA_ENT_ID_FLAG_NEXT) {
		struct media_link_desc links[64];
		struct media_pad_desc pads[16];
		struct media_links_enum en = { .entity = e.id, .pads = pads, .links = links };
		if (e.links > 64 || e.pads > 16) {
			return false;
		}
		bool sensor = !strncmp(e.name, names[SENSOR], 6);
		if (ioctl(media, MEDIA_IOC_ENUM_LINKS, &en) == 0) {
			for (int i = 0; i < e.links; i++) {
				if (sensor) {
					phy = links[i].sink.entity;
				}
				if (!(links[i].flags & MEDIA_LNK_FL_IMMUTABLE) && (links[i].flags & MEDIA_LNK_FL_ENABLED)) {
					links[i].flags &= ~MEDIA_LNK_FL_ENABLED;
					ioctl(media, MEDIA_IOC_SETUP_LINK, &links[i]);
				}
			}
		}
		if (quad.cam->lens && !strncmp(e.name, quad.cam->lens, strlen(quad.cam->lens))) {
			quad_node_path(&e, quad.lens_path, sizeof(quad.lens_path));
		}
		for (int i = 0; i < N; i++) {
			if (i != PHY && !strncmp(e.name, names[i], i == SENSOR ? 6 : 32)) {
				at[i] = e;
				have[i] = true;
			}
		}
	}
	if (!have[SENSOR] || !phy || !have[CSID] || !have[RDI] || !have[VIDEO]) {
		return false;
	}
	memset(&at[PHY], 0, sizeof(at[PHY]));
	at[PHY].id = phy;
	if (ioctl(media, MEDIA_IOC_ENUM_ENTITIES, &at[PHY]) != 0) {
		return false;
	}
	for (int i = PHY; i < RDI; i++) {
		struct media_link_desc l = { .source = { .entity = at[i].id, .index = 1, .flags = MEDIA_PAD_FL_SOURCE },
			.sink = { .entity = at[i + 1].id, .index = 0, .flags = MEDIA_PAD_FL_SINK }, .flags = MEDIA_LNK_FL_ENABLED };
		if (ioctl(media, MEDIA_IOC_SETUP_LINK, &l) != 0) {
			return false;
		}
	}
	for (int i = SENSOR; i <= RDI; i++) {
		int fd = quad_node(&at[i]);
		struct v4l2_subdev_format f = { .which = V4L2_SUBDEV_FORMAT_ACTIVE, .pad = 0, .format = {
			.width = Q_SW, .height = Q_SH, .code = MEDIA_BUS_FMT_SRGGB10_1X10, .field = V4L2_FIELD_NONE } };
		bool ok = fd >= 0 && ioctl(fd, VIDIOC_SUBDEV_S_FMT, &f) == 0 && f.format.width == Q_SW && f.format.height == Q_SH;
		if (i == SENSOR && ok) {
			quad.sub = fd;
		} else if (fd >= 0) {
			close(fd);
		}
		if (!ok) {
			return false;
		}
	}
	quad.fd = quad_node(&at[VIDEO]);
	return quad.fd >= 0;
}

/* What of the frame the zoom leaves. Steps of four keep the colours in place. */
static void quad_window(void) {
	const struct quad_cam *c = quad.cam;
	quad.shown = Q_FILM && fabs(quad.zoom - quad.shown) > 0.004 ? quad.shown + (quad.zoom - quad.shown) * 0.3 : quad.zoom;
	int w = (int)(c->fw / quad.shown) / 16 * 16;
	w = w > c->mw ? c->mw / 8 * 8 : w;
	int h = (int)((double)w * c->fh / c->fw) / 4 * 4;
	if (h > c->mh) {
		h = c->mh;
		w = (int)((double)h * c->fw / c->fh) / 16 * 16;
	}
	if (w != quad.w || h != quad.h) {
		quad.af.n = 0;		/* sharpness is of another picture now */
	}
	quad.w = w;
	quad.h = h;
	quad.wx = (c->mw - w) / 2 / 4 * 4;
	quad.wy = (c->mh - h) / 2 / 4 * 4;
}

static void quad_plan(int *lines, double *again, double *k);
static void quad_ready(int fd, void *data);	/* ztcamera.c: there is a frame */

/* keep: another way to read the same sensor, so light, white and focus stay */
static bool quad_open(enum quad_mode mode, bool keep) {
	quad_close();
	double line = Q_LINE;
	quad.mode = mode;
	quad.cam = &quad_cams[mode];
	quad.lens_path[0] = 0;
	quad_window();
	int media = -1;
	for (int i = 0; i < 8 && media < 0; i++) {
		char path[24];
		struct media_device_info info;
		snprintf(path, sizeof(path), "/dev/media%d", i);
		media = open(path, O_RDWR | O_CLOEXEC);
		if (media >= 0 && (ioctl(media, MEDIA_IOC_DEVICE_INFO, &info) != 0 || strcmp(info.driver, "qcom-camss"))) {
			close(media);
			media = -1;
		}
	}
	if (media < 0) {
		return false;
	}
	bool ok = quad_route(media);
	close(media);
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE };
	f.fmt.pix_mp.width = Q_SW;
	f.fmt.pix_mp.height = Q_SH;
	f.fmt.pix_mp.pixelformat = V4L2_PIX_FMT_SRGGB10P;
	f.fmt.pix_mp.num_planes = 1;
	struct v4l2_requestbuffers r = { .count = Q_BUFS, .type = f.type, .memory = V4L2_MEMORY_MMAP };
	ok = ok && ioctl(quad.fd, VIDIOC_S_FMT, &f) == 0 && f.fmt.pix_mp.width == Q_SW &&
		f.fmt.pix_mp.pixelformat == V4L2_PIX_FMT_SRGGB10P && ioctl(quad.fd, VIDIOC_REQBUFS, &r) == 0 && r.count >= 2;
	src.stride = f.fmt.pix_mp.plane_fmt[0].bytesperline;
	for (unsigned i = 0; ok && i < r.count && i < Q_BUFS; i++) {
		struct v4l2_plane p = { 0 };
		struct v4l2_buffer b = { .type = f.type, .memory = V4L2_MEMORY_MMAP, .index = i, .m.planes = &p, .length = 1 };
		ok = ioctl(quad.fd, VIDIOC_QUERYBUF, &b) == 0 && p.length >= src.stride * Q_SH;
		void *m = ok ? mmap(NULL, p.length, PROT_READ, MAP_SHARED, quad.fd, p.m.mem_offset) : MAP_FAILED;
		if (m == MAP_FAILED) {
			ok = false;
			break;
		}
		quad.map[i] = m;
		quad.len[i] = p.length;
		quad.nbuf++;
		ok = quad_queue(i);
	}
	size_t room = (size_t)quad.cam->mw * quad.cam->mh * sizeof(uint16_t);
	if (quad.room < room) {
		free(quad.bin);
		quad.bin = calloc(1, room);
		quad.room = quad.bin ? room : 0;
	}
	int type = f.type;
	ok = ok && quad.bin;
	if (ok) {
		quad_ctl(V4L2_CID_HFLIP, 0);
		quad_ctl(V4L2_CID_VFLIP, 0);
		quad_ctl(V4L2_CID_WIDE_DYNAMIC_RANGE, 0);
		quad_ctl(V4L2_CID_DIGITAL_GAIN, quad.cam->dgain);
		quad.lines = 0;
		if (keep && quad.lum > 0) {
			int lines;
			double again;
			quad.lum *= Q_LINE / line;
			quad.spot.lum *= Q_LINE / line;
			quad_plan(&lines, &again, &quad.k);
			quad_expose(lines, again);
		} else {
			quad_expose((int)(Q_FLICKER * 2), 1);
		}
		ok = ioctl(quad.fd, VIDIOC_STREAMON, &type) == 0;
	}
	if (!ok) {
		fprintf(stderr, "ztcamera: %s: %s\n", quad.cam->name, strerror(errno));
		quad_close();
		return false;
	}
	quad.got = 0;
	quad.since = zmc_now_ms();
	zmc_watch_fd(quad.fd, quad_ready, NULL);
	if (!keep) {
		quad.seq = quad.drawn = 0;
		quad.tries = 0;
		quad.lum = 0;
		quad.lift = quad.peak = 1;
		quad.warm_set = false;
		quad.af.state = quad.cam->lens ? AF_WAIT_AE : AF_IDLE;
		quad.af.x = quad.af.y = 0.5;
		quad.af.pos = 540;
		quad.af.n = quad.af.wait = 0;
	}
	quad.drawn = quad.seq;	/* what is on the screen stays until there is a new frame */
	return true;
}

/* ---- a frame ---- */

/* Blocks of 2x2 to one, as sums. Four pixels are five bytes; the fifth holds the
 * low bits, which this sensor leaves at 2, so two is what they add. */
static void quad_bin_rows(const uint8_t *in, size_t stride, uint16_t *out, int y0, int y1) {
	/* the camera's memory is slow to read in small steps: a row at a time first */
	uint8_t line[2][Q_SW * 5 / 4 + 16];
	const int wide = Q_W * 5 / 2;
	in += (size_t)quad.wy * 2 * stride + (size_t)quad.wx / 2 * 5;
	for (int y = y0; y < y1; y++) {
		memcpy(line[0], in + (size_t)y * 2 * stride, (size_t)wide);
		memcpy(line[1], in + ((size_t)y * 2 + 1) * stride, (size_t)wide);
		const uint8_t *a = line[0], *b = line[1];
		uint16_t *o = out + (size_t)y * Q_W;
		int x = 0;
#ifdef __ARM_NEON
		/* 15 bytes in, 6 out: the pairs (0,1)(2,3) (5,6)(7,8) (10,11)(12,13) */
		static const uint8_t pick[16] = { 0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 255, 255, 255, 255 };
		uint8x16_t t = vld1q_u8(pick);
		uint16x8_t two = vdupq_n_u16(8);
		for (; x + 8 <= Q_W; x += 6, a += 15, b += 15) {
			uint16x8_t s = vpaddlq_u8(vqtbl1q_u8(vld1q_u8(a), t));
			s = vpadalq_u8(s, vqtbl1q_u8(vld1q_u8(b), t));
			vst1q_u16(o + x, vaddq_u16(vshlq_n_u16(s, 2), two));
		}
#endif
		for (; x < Q_W; x += 2, a += 5, b += 5) {
			o[x] = (uint16_t)((a[0] + a[1] + b[0] + b[1]) * 4 + 8);
			o[x + 1] = (uint16_t)((a[2] + a[3] + b[2] + b[3]) * 4 + 8);
		}
	}
}

/* A plain Bayer frame, to the same scale: four times the sensor's numbers. */
static void quad_plain_rows(const uint8_t *in, size_t stride, uint16_t *out, int y0, int y1) {
	uint8_t line[Q_SW * 5 / 4 + 16];
	const int w = Q_W;
	in += (size_t)quad.wy * stride + (size_t)quad.wx / 4 * 5;
	for (int y = y0; y < y1; y++) {
		memcpy(line, in + (size_t)y * stride, (size_t)w * 5 / 4);
		const uint8_t *a = line;
		uint16_t *o = out + (size_t)y * w;
		int x = 0;
#ifdef __ARM_NEON
		static const uint8_t high[8] = { 0, 1, 2, 3, 5, 6, 7, 8 }, low[8] = { 4, 4, 4, 4, 9, 9, 9, 9 };
		static const int8_t down[8] = { 0, -2, -4, -6, 0, -2, -4, -6 };
		uint8x8_t th = vld1_u8(high), tl = vld1_u8(low), three = vdup_n_u8(3);
		int8x8_t sh = vld1_s8(down);
		for (; x + 8 <= w; x += 8, a += 10) {
			uint8x16_t v = vld1q_u8(a);
			uint8x8_t l = vand_u8(vshl_u8(vqtbl1_u8(v, tl), sh), three);
			vst1q_u16(o + x, vorrq_u16(vshll_n_u8(vqtbl1_u8(v, th), 4), vshll_n_u8(l, 2)));
		}
#endif
		for (; x < w; x += 4, a += 5) {
			for (int i = 0; i < 4; i++) {
				o[x + i] = (uint16_t)(a[i] << 4 | (a[4] >> 2 * i & 3) << 2);
			}
		}
		if (quad.cam->pdaf && (y & 3) == 1) {
			o[1] = o[3];
			for (x = 5; x + 2 < w; x += 4) {
				o[x] = (uint16_t)((o[x - 2] + o[x + 2]) / 2);
			}
		}
	}
}

/* The newest frame into to; false if none came within wait ms. For a video the next one:
 * those that wait in line while the app is busy belong in it too. */
static bool quad_take(uint16_t *to, int wait) {
	int got = -1;
	for (;;) {
		struct pollfd p = { .fd = quad.fd, .events = POLLIN };
		if (got < 0 ? poll(&p, 1, wait) <= 0 : poll(&p, 1, 0) <= 0) {
			break;
		}
		struct v4l2_plane pl = { 0 };
		struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE, .memory = V4L2_MEMORY_MMAP,
			.m.planes = &pl, .length = 1 };
		if (ioctl(quad.fd, VIDIOC_DQBUF, &b) != 0) {
			break;
		}
		if ((b.flags & V4L2_BUF_FLAG_ERROR) || b.index >= (unsigned)quad.nbuf) {
			quad_queue(b.index);
			continue;
		}
		if (got >= 0) {
			quad_queue((unsigned)got);
		}
		got = (int)b.index;
		/* The time is that of the last row's arrival. (The driver's count leaves out the
		 * frames it had no buffer for: only the time tells.) */
		int64_t before = quad.when;
		quad.when = b.timestamp.tv_sec * 1000000000LL + b.timestamp.tv_usec * 1000LL -
			(int64_t)((Q_SH + quad.lines) * 0.5e9 * Q_LINE);
		if (ui.recording) {
			quad.skipped += quad.when - before > 50000000 ? (unsigned)((quad.when - before) / 33333333.) : 0;
			break;
		}
	}
	if (got < 0) {
		return false;
	}
	(quad.cam->blocks ? quad_bin_rows : quad_plain_rows)(quad.map[got], src.stride, to, 0, Q_H);
	quad_queue((unsigned)got);
	quad.since = zmc_now_ms();
	quad.tries = 0;
	if (!quad.got++ && quad.lens_path[0]) {
		quad.lens = open(quad.lens_path, O_RDWR | O_CLOEXEC);
		quad_lens(quad.af.pos);
	} else if (quad.got <= 3) {
		quad_lens(quad.af.pos);		/* just powered, it may not have listened */
	}
	return true;
}

/* ---- exposure and white, from cells over the whole frame ---- */

#define Q_DAY_R (quad.cam->day[0])	/* white in daylight */
#define Q_DAY_B (quad.cam->day[1])
#define Q_WARM_R (quad.cam->warm[0])	/* and in warm light */
#define Q_WARM_B (quad.cam->warm[1])

static void quad_plan(int *lines, double *again, double *k) {
	static const double shutter[10] = { 0, 4, 1, 1 / 4., 1 / 15., 1 / 30., 1 / 125., 1 / 500., 1 / 2000., 1 / 8000. };
	double ev = exp2(ev_wanted());
	double need = 0.145 * quad.lift * ev / fmax(quad.lum, 1e-9);	/* lines x gain x k */
	double l, g, most = Q_FILM ? fmin(Q_LINES, 1 / 30. / Q_LINE) : Q_LINES_DIM;
	if (ui.ctl[3]) {
		l = fmin(shutter[ui.ctl[3]] / Q_LINE, Q_FILM ? most : 1e9);
		g = need / 1.3 / l;
	} else if (ui.ctl[2]) {
		l = fmin(need / (100 << (ui.ctl[2] - 1)) * 100, most);
		g = 1;
	} else {
		l = fmin(need / 1.3, fmin(Q_LINES, most));
		if (need / 1.3 > Q_LINES * quad.cam->again_fast) {
			l = fmin(need / 1.3 / quad.cam->again_fast, most);
		}
		/* (a video's longest is as good as four periods) */
		if (l >= Q_FLICKER && !(Q_FILM && l >= most * 0.99)) {
			l = floor(l / Q_FLICKER) * Q_FLICKER;
		}
		g = need / 1.3 / l;
	}
	l = fmin(65000, fmax(24, l));	/* (a few lines only gives garbage) */
	if (ui.ctl[2]) {
		double iso = 1 << (ui.ctl[2] - 1);
		*again = fmin(iso, Q_AGAIN_MAX);
		*k = iso / *again;
	} else {
		*again = fmin(Q_AGAIN_MAX, fmax(1, g));
		*k = fmin(10, fmax(1, need / (l * *again)));
	}
	*lines = (int)l;
}

/* A white wall is as grey as anything to a meter. What tells it from a room is how
 * little its bright parts stand out: beside a calibrated phone's photos, a wall
 * (1.7 times the mean) wanted 2.7 times the light, a desk (2.4) and rooms none. */
static double quad_lift(double p90, double mean) {
	return 1 + 1.7 * fmin(1, fmax(0, (2.4 - p90 / fmax(mean, 1e-6)) / 0.7));
}

static int quad_up(const void *a, const void *b) {
	float x = *(const float *)a, y = *(const float *)b;
	return (x > y) - (x < y);
}

static void quad_stats(const uint16_t *f) {
	static float cell[4656 / 32 * (3496 / 32)], tops[4656 / 32 * (3496 / 32)];
	int cells = 0;
	double logs = 0, n = 0, slogs = 0, sn = 0, sum[3] = { 0, 0, 0 }, wt = 0, wa = 0, all = 0;
	double dr = Q_WARM_R - Q_DAY_R, db = Q_WARM_B - Q_DAY_B, len = hypot(dr, db);
	dr /= len;
	db /= len;
	for (int y = 16; y + 32 <= Q_H; y += 32) {
		for (int x = 12; x + 32 <= Q_W; x += 32) {
			double c[3] = { 0, 0, 0 };
			int top = 0;
			for (int j = 0; j < 32; j += 8) {
				const uint16_t *a = f + (size_t)(y + j) * Q_W + x, *b = a + Q_W;
				for (int i = 0; i < 32; i += 8) {
					c[0] += a[i];
					c[1] += (a[i + 1] + b[i]) * 0.5;
					c[2] += b[i + 1];
					top = a[i + 1] > top ? a[i + 1] : top;
				}
			}
			for (int i = 0; i < 3; i++) {
				c[i] = c[i] / 64 - Q_BLACK;
				sum[i] += c[i];
			}
			cell[cells] = (float)fmax(c[1] / 959, 5e-4);
			tops[cells++] = (float)((top / 4. - Q_BLACK) / 959);
			double mid = x > Q_W / 4 && x < Q_W * 3 / 4 && y > Q_H / 4 && y < Q_H * 3 / 4 ? 2 : 1;
			logs += mid * log(fmax(c[1] / 959, 5e-4));
			n += mid;
			if (quad.spot.on) {	/* mostly there, and a little of all the rest */
				double u = (x + 16.) / Q_W - quad.spot.x, v = ((y + 16.) / Q_H - quad.spot.y) * Q_H / Q_W;
				double w = 0.1 + 6 * exp(-(u * u + v * v) / (2 * 0.08 * 0.08));
				slogs += w * log(fmax(c[1] / 959, 5e-4));
				sn += w;
			}
			if (c[0] < 4 || c[1] < 4 || c[2] < 4 || top > 3600) {
				continue;
			}
			/* how near to the line of whites, and where along it */
			double r = log(c[1] / c[0]) - Q_DAY_R, b = log(c[1] / c[2]) - Q_DAY_B;
			double along = (r * dr + b * db) / len, off = (r * -db + b * dr) / 0.12;
			double w = sqrt(fmin(c[1], 250));
			all += w;
			if (along > -0.15 && along < 1.4) {
				w *= exp(-off * off);
				wt += w;
				wa += w * along;
			}
		}
	}
	for (int i = 0; i < 3; i++) {
		quad.mean[i] = fmax(0, sum[i] / fmax(1, cells));
	}
	double warm = fmin(1.4, fmax(0, wa / (wt + 0.02 * all + 1e-6)));
	quad.warm += (warm - quad.warm) * (quad.warm_set ? 0.15 : 1);
	quad.warm_set = true;
	bool focusing = quad.af.state == AF_SWEEP || quad.af.state == AF_REFINE;
	if (quad.settle > 0) {		/* frames from before the last change */
		quad.settle--;
		return;
	}
	qsort(cell, (size_t)cells, sizeof(cell[0]), quad_up);
	qsort(tops, (size_t)cells, sizeof(tops[0]), quad_up);
	quad.lift += (quad_lift(cell[cells * 9 / 10], exp(logs / n)) - quad.lift) * 0.25;
	quad.peak += (fmin(1, fmax(0.02, tops[cells * 99 / 100])) - quad.peak) * 0.5;
	double all_lum = exp(logs / n) / (quad.lines * quad.again), lum = all_lum;
	if (quad.spot.on) {
		quad.spot.lum = quad.spot.lum > 0 ? quad.spot.lum : all_lum;
		/* another scene altogether: what was tapped is not there any more */
		quad.spot.off = fabs(log(all_lum / quad.spot.lum)) > 1.1 && !ui.recording ? quad.spot.off + 1 : 0;
		if (quad.spot.off > 15) {
			spot_clear();
		} else {
			lum = exp(slogs / sn) / (quad.lines * quad.again);
		}
	}
	/* a lamp switched on is not something to get used to slowly */
	quad.lum = quad.lum > 0 && fabs(log(quad.lum / lum)) < 0.7 ? sqrt(quad.lum * lum) : lum;
	int lines;
	double again, k;
	quad_plan(&lines, &again, &k);
	quad.calm++;
	if (!focusing && (fabs(lines - quad.lines) > quad.lines * 0.06 ||
			fabs(again - quad.again) > 0.06 * fmax(1, quad.again / 2))) {
		quad_expose(lines, again);
	}
	quad.k += (k - quad.k) * 0.5;
}

/* What red and blue are multiplied by. Some of a warm light's colour is left in
 * the picture: more than that and a white wall under a lamp is brown. */
static void quad_white(double *r, double *b) {
	static const double preset[5] = { 0, -0.12, 0, 0.45, 1.2 };
	double t = ui.ctl[0] ? preset[ui.ctl[0]] : quad.warm * quad.cam->keep;
	*r = exp(Q_DAY_R + (Q_WARM_R - Q_DAY_R) * t) / quad.cam->level;
	*b = exp(Q_DAY_B + (Q_WARM_B - Q_DAY_B) * t) / quad.cam->level;
}

/* ---- focus: the lens goes where the picture is sharpest ---- */

#define AF_FAR 720		/* past the farthest thing in the room; 900 on is all blur */
#define AF_NEAR 40
#define AF_COARSE 60
#define AF_CLOSE 15

/* How much green changes over a few pixels round the place, without its noise and
 * whatever the light. */
static double quad_sharp(const uint16_t *f) {
	int size = (quad.w < quad.h ? quad.w : quad.h) / 4, far = quad.cam->mw > 3000 ? 8 : 4;
	int cx = (int)(quad.af.x * quad.w), cy = (int)(quad.af.y * quad.h);
	int x0 = cx - size / 2, y0 = cy - size / 2;
	x0 = (x0 < 0 ? 0 : x0 > quad.w - size - far ? quad.w - size - far : x0) & ~1;
	y0 = (y0 < 0 ? 0 : y0 > quad.h - size ? quad.h - size : y0) & ~1;
	double diff = 0, sum = 0, n = 0;
	for (int y = y0; y + 1 < y0 + size; y += 4) {
		const uint16_t *a = f + (size_t)y * quad.w, *b = a + quad.w;
		int64_t row = 0, all = 0;
		for (int x = x0; x + 1 < x0 + size; x += 2) {
			int g = a[x + 1] + b[x], d = g - a[x + 1 + far] - b[x + far];
			row += (int64_t)d * d;
			all += g;
		}
		diff += (double)row;
		sum += (double)all;
		n += size / 2;
	}
	double mean = fmax(sum / n / 2 - 4 * Q_BLACK, 4);
	double noise = 4 * (quad.cam->floor + quad.cam->shot * mean) * quad.again;
	return fmax(diff / n - noise, noise * 0.1) / (mean * mean);
}

static bool quad_focus_busy(void) {
	return quad.af.state == AF_WAIT_AE || quad.af.state == AF_SWEEP || quad.af.state == AF_REFINE;
}

static void quad_focus_start(double x, double y) {
	quad.af.x = x;
	quad.af.y = y;
	quad.af.n = 0;
	quad.af.state = quad.cam->lens ? AF_WAIT_AE : AF_IDLE;
}

static void quad_sweep(enum af_state state, int from, int to, int step) {
	quad.af.state = state;
	quad.af.from = from;
	quad.af.to = to;
	quad.af.step = step;
	quad.af.wait = 3;	/* the first move is the longest */
	quad_lens(from);
}

/* once a frame */
static void quad_focus(const uint16_t *f) {
	static const int fixed[4] = { 0, 150, 540, 650 };	/* the dial's */
	if (!quad.cam->lens) {
		return;
	}
	if (ui.ctl[1]) {
		quad.af.state = AF_IDLE;
		if (quad.af.pos != fixed[ui.ctl[1]]) {
			quad_lens(fixed[ui.ctl[1]]);
		}
		return;
	}
	double s;
	switch (quad.af.state) {
	case AF_IDLE:		/* the dial is back at auto */
		quad_focus_start(0.5, 0.5);
		break;
	case AF_WAIT_AE:
		if (quad.calm >= 2 || ++quad.af.n > 40) {
			quad.af.best = 0;
			quad.af.worst = 1e9;
			quad_sweep(AF_SWEEP, AF_FAR, AF_NEAR, -AF_COARSE);
		}
		break;
	case AF_SWEEP:
	case AF_REFINE:
		if (--quad.af.wait > 0) {
			break;
		}
		s = quad_sharp(f);
		if (s > quad.af.best) {
			quad.af.best = s;
			quad.af.best_pos = quad.af.pos;
		}
		quad.af.worst = fmin(quad.af.worst, s);
		int next = quad.af.pos + quad.af.step;
		/* well past a clear top there is no need to go on */
		bool past = quad.af.state == AF_SWEEP && quad.af.best > 4 * quad.af.worst && s < 0.3 * quad.af.best &&
			quad.af.best_pos - quad.af.pos >= 3 * AF_COARSE;
		if (!past && (quad.af.step < 0 ? next >= quad.af.to : next <= quad.af.to)) {
			quad_lens(next);
			quad.af.wait = 2;
		} else if (quad.af.state == AF_SWEEP) {
			quad.af.weak = quad.af.best < 1.3 * quad.af.worst;
			if (quad.af.weak) {
				quad_lens(fixed[2]);
				quad.af.state = AF_HOLD;
				quad.af.n = quad.af.off = 0;
			} else {
				int at = quad.af.best_pos;
				quad.af.best = 0;	/* anew: the light may have moved on since */
				quad_sweep(AF_REFINE, at - 3 * AF_CLOSE, at + 3 * AF_CLOSE, AF_CLOSE);
			}
		} else {
			quad_lens(quad.af.best_pos);
			quad.af.state = AF_HOLD;
			quad.af.n = quad.af.off = 0;
		}
		break;
	case AF_HOLD:
		s = quad_sharp(f);
		if (quad.settle > 0 || ++quad.af.n < 4) {
			quad.af.base = s;
			break;
		}
		if (quad.af.n < 12) {
			quad.af.base += (s - quad.af.base) * 0.3;
			break;
		}
		/* something else is there now */
		quad.af.off = s < 0.45 * quad.af.base || s > 2.5 * quad.af.base ? quad.af.off + 1 : 0;
		if (quad.af.off > 12 && !ui.recording) {	/* no hunting in a video: there a tap asks */
			spot_clear();
			quad_focus_start(0.5, 0.5);
		}
		break;
	}
}

static bool shot_taking(void);
static bool shot_poll(void);

static bool quad_poll(void) {
	if (quad.fd < 0) {
		return false;
	}
	if (shot_taking()) {
		return shot_poll();
	}
	/* the way to read the main sensor that suits the zoom, once the finger rests */
	uint32_t now = zmc_now_ms();
	if (quad.got && quad.mode == QUAD_MAIN && !Q_FILM && quad.zoom >= Q_CLOSER && now - quad.zoom_at > 250) {
		quad_open(QUAD_MAIN_CLOSE, true);
	} else if (quad.got && quad.mode == QUAD_MAIN_CLOSE && (Q_FILM || quad.zoom < Q_WIDER)) {
		quad_open(QUAD_MAIN, true);
	}
	quad_window();
	if (!quad_take(quad.bin, 0)) {
		/* a start that gives nothing, or a stream that stopped */
		uint32_t late = quad.got ? 1500 : 400;
		if (zmc_now_ms() - quad.since > late && quad.tries < 10) {
			int tries = quad.tries + 1;
			quad_open(quad.mode, quad.seq > 0);
			quad.tries = tries;
			if (tries == 10) {
				note("the camera gives no picture");
			}
		}
		return false;
	}
	quad.seq++;
	quad_stats(quad.bin);
	quad_focus(quad.bin);
	return true;
}

/* ---- the picture ---- */

static bool quad_gl(void) {
	if (quad.prog) {
		return quad.prog > 0;
	}
	static const char vs[] =
		"attribute vec2 position; attribute vec2 texcoord; varying vec2 uv;"
		"void main(){ uv=texcoord; gl_Position=vec4(position,0.0,1.0); }";
	/* First green everywhere, along an edge and not across it: the two directions
	 * weigh in by how smooth each is. Out go green and the pixel itself, 16 bits each. */
	static const char fg[] =
		"precision highp float; varying vec2 uv; uniform sampler2D bayer; uniform vec2 size; uniform float scale;"
		"float px(float x,float y){ return dot(texture2D(bayer,uv+vec2(x,y)/size).ra,vec2(255.,65280.))*scale; }"
		"uniform float range; vec2 pack(float v){ v=floor(clamp(v*.96/range,0.,1.)*65535.+.5); float h=floor(v/256.); return vec2(h,v-h*256.)/255.; }"
		"void main(){"
		" float n1=px(0.,-1.),s1=px(0.,1.),w1=px(-1.,0.),e1=px(1.,0.);"
		" float n2=px(0.,-2.),s2=px(0.,2.),w2=px(-2.,0.),e2=px(2.,0.);"
		/* a stuck pixel is outside all its neighbours of the same colour */
		" float hi=max(max(n2,s2),max(w2,e2)),lo=min(min(n2,s2),min(w2,e2));"
		" float c=clamp(px(0.,0.),lo-(hi-lo)*.5-.004,hi+(hi-lo)*.5+.004);"
		" vec2 p=mod(floor(uv*size),2.); float g=c;"
		" if(abs(p.x-p.y)<.5){"
		"  float dh=abs(w1-e1)+abs(2.*c-w2-e2)+.002,dv=abs(n1-s1)+abs(2.*c-n2-s2)+.002;"
		"  float gh=(w1+e1)*.5+(2.*c-w2-e2)*.25,gv=(n1+s1)*.5+(2.*c-n2-s2)*.25;"
		"  dh*=dh; dv*=dv; g=(gh*dv+gv*dh)/(dh+dv);"
		"  float a=min(min(n1,s1),min(w1,e1)),b=max(max(n1,s1),max(w1,e1)); g=clamp(g,a-(b-a)*.25,b+(b-a)*.25);"
		" }"
		" gl_FragColor=vec4(pack(g),pack(c)); }";
	/* Then red and blue by their difference from green; light, white, colour, tone */
	static const char fs[] =
		"precision highp float; varying vec2 uv; uniform sampler2D bayer;"
		"uniform vec2 size; uniform vec3 gain; uniform vec3 haze; uniform mat3 ccm; uniform float range; uniform float white; uniform vec4 part;"
		"vec2 at(float x,float y){ vec4 t=texture2D(bayer,uv+vec2(x,y)/size)*255.;"
		" return vec2(t.r*256.+t.g,t.b*256.+t.a)/62913.6*range; }"
		/* by difference from green, but no further than the neighbours of that colour go:
		 * across a hard edge the guess would fall below nothing, a cyan line */
		"float four(float g,vec2 a,vec2 b,vec2 c,vec2 d){ float x=g+(a.y-a.x+b.y-b.x+c.y-c.x+d.y-d.x)*.25;"
		" float l=min(min(a.y,b.y),min(c.y,d.y)),h=max(max(a.y,b.y),max(c.y,d.y)); return clamp(x,l,h); }"
		"float two(float g,vec2 a,vec2 b){ return clamp(g+(a.y-a.x+b.y-b.x)*.5,min(a.y,b.y),max(a.y,b.y)); }"
		"vec3 curve(vec3 x){ return x*(1.+x/(white*white))/(1.+x); }"
		"void main(){"
		" vec2 o=at(0.,0.); float g=o.x; vec2 p=mod(floor(uv*size),2.); vec3 v;"
		" if(abs(p.x-p.y)<.5){"
		"  float x=four(g,at(-1.,-1.),at(1.,-1.),at(-1.,1.),at(1.,1.));"
		"  v=p.x<.5?vec3(o.y,g,x):vec3(x,g,o.y);"
		" }else{"
		"  float h=two(g,at(-1.,0.),at(1.,0.)),u=two(g,at(0.,-1.),at(0.,1.));"
		"  v=p.y<.5?vec3(h,g,u):vec3(u,g,h);"
		" }"
		" vec2 q=uv*part.xy+part.zw-.5; float r2=dot(q,q)*1.05;"
		" v=(v-haze)*(1.+r2*(1.+r2));"
		/* where green is at the sensor's end the others are not, and it would be pink */
		" v*=gain; v=mix(v,vec3(max(v.g,max(v.r,v.b))),smoothstep(.86,.97,(g-.067)/range));"
		" v=ccm*max(v,0.);"
		/* what is far brighter than the picture's white loses its colour, as in any photo */
		" float y=dot(v,vec3(.2126,.7152,.0722));"
		" v=max(mix(v,vec3(y),.7*smoothstep(.8,3.,y)),0.);"
		/* half by channel, half by the brightest: bright red stays red, not pink */
		" float m=max(max(v.r,v.g),max(v.b,1e-5));"
		" v=mix(curve(v),v*(curve(vec3(m)).r/m),.6);"
		" v=clamp(v,0.,1.);"
		" v=mix(v*12.92,1.055*pow(max(v,1e-5),vec3(.41667))-.055,step(.0031308,v));"
		" v=mix(v,v*v*(3.-2.*v),.35);"
		" gl_FragColor=vec4(v,1.); }";
	/* noise out of the colour, a little out of the light, edges back in */
	static const char ff[] =
		"precision highp float; varying vec2 uv; uniform sampler2D frame; uniform vec2 step1;"
		"uniform float noise; uniform float sharp;"
		"const vec3 Y=vec3(.299,.587,.114);"
		"void main(){"
		" vec3 c=texture2D(frame,uv).rgb; float y=dot(c,Y);"
		" vec3 cs=c-y; float cw=1.,ls=y,lw=1.,near=0.;"
		" for(int i=0;i<16;i++){"
		"  float a=float(i)*2.39996,r=1.+float(i)*.45;"
		"  vec3 t=texture2D(frame,uv+vec2(cos(a),sin(a))*r*step1).rgb; float ty=dot(t,Y),e=(ty-y)/noise;"
		"  float w=exp(-e*e*.12); cs+=(t-ty)*w; cw+=w;"
		"  if(i<8){ w=exp(-e*e*.8)*.6; ls+=ty*w; lw+=w; }"
		" }"
		" near=(dot(texture2D(frame,uv+vec2(step1.x,0.)).rgb+texture2D(frame,uv-vec2(step1.x,0.)).rgb"
		"  +texture2D(frame,uv+vec2(0.,step1.y)).rgb+texture2D(frame,uv-vec2(0.,step1.y)).rgb,Y))*.25;"
		" float edge=y-near; edge*=smoothstep(noise*.5,noise*2.,abs(edge));"
		" gl_FragColor=vec4(clamp(ls/lw+clamp(edge*sharp,-.12,.12)+cs/cw,0.,1.),1.); }";
	GLuint p = raw_program(vs, fs), f = raw_program(vs, ff), g = raw_program(vs, fg);
	if (!p || !f || !g) {
		quad.prog = -1;
		return false;
	}
	quad.prog = p;
	quad.fin = f;
	quad.green = g;
	/* a video's picture as the encoder takes it, NV12 of BT.709: four numbers to a pixel,
	 * first all of the light, then the colour of each 2x2 */
	static const char fn[] =
		"precision highp float; uniform sampler2D frame; uniform vec2 size;"
		"vec3 at(float x,float y){ return texture2D(frame,vec2(x,y)/size).rgb; }"
		"float Y(vec3 c){ return dot(c,vec3(.18259,.61423,.06201))+.06275; }"
		"vec2 C(vec3 c){ return vec2(dot(c,vec3(-.10064,-.33857,.43922)),dot(c,vec3(.43922,-.39894,-.04027)))+.50196; }"
		"void main(){ vec2 p=floor(gl_FragCoord.xy); float x=p.x*4.;"
		" if(p.y<size.y){ float y=p.y+.5;"
		"  gl_FragColor=vec4(Y(at(x+.5,y)),Y(at(x+1.5,y)),Y(at(x+2.5,y)),Y(at(x+3.5,y))); }"
		" else{ float y=(p.y-size.y)*2.+1.;"
		"  gl_FragColor=vec4(C(at(x+1.,y)),C(at(x+3.,y))); } }";
	quad.nv12 = (int)raw_program(vs, fn);
	static const char fp[] =
		"precision highp float; varying vec2 uv; uniform sampler2D frame; void main(){ gl_FragColor=texture2D(frame,uv); }";
	quad.plain = (int)raw_program(vs, fp);
	GLuint t[7], b[2];
	glGenTextures(7, t);
	quad.film = t[4];
	quad.planes[0] = t[5];
	quad.planes[1] = t[6];
	quad.mid = t[3];
	glGenFramebuffers(2, b);
	quad.tex = t[0];
	quad.out = t[1];
	quad.small = t[2];
	quad.fbo = b[0];
	quad.fbo2 = b[1];
	return true;
}

/* textures of the picture's size, which the zoom changes */
static void quad_room(void) {
	if (quad.tw == Q_W && quad.th == Q_H) {
		return;
	}
	quad.tw = Q_W;
	quad.th = Q_H;
	const struct { unsigned tex; GLenum filter, format; } t[3] = { { quad.tex, GL_NEAREST, GL_LUMINANCE_ALPHA },
		{ quad.mid, GL_NEAREST, GL_RGBA }, { quad.out, GL_LINEAR, GL_RGBA } };
	for (int i = 0; i < 3; i++) {
		glBindTexture(GL_TEXTURE_2D, t[i].tex);
		raw_tex_params(t[i].filter);
		glTexImage2D(GL_TEXTURE_2D, 0, (GLint)t[i].format, Q_W, Q_H, 0, t[i].format, GL_UNSIGNED_BYTE, NULL);
	}
}

static void quad_quad(const float q[16]) {
	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), q);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(float), q + 2);
	glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

/* What drawing here changes and the core counts on. */
struct quad_held { GLint prog, fbo, vp[4]; GLboolean blend, scissor; };
static struct quad_held quad_hold(void) {
	struct quad_held h;
	glGetIntegerv(GL_CURRENT_PROGRAM, &h.prog);
	glGetIntegerv(GL_FRAMEBUFFER_BINDING, &h.fbo);
	glGetIntegerv(GL_VIEWPORT, h.vp);
	h.blend = glIsEnabled(GL_BLEND);
	h.scissor = glIsEnabled(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glDisable(GL_SCISSOR_TEST);
	glActiveTexture(GL_TEXTURE0);
	return h;
}
static void quad_release(const struct quad_held *h) {
	glUseProgram((GLuint)h->prog);
	glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)h->fbo);
	glViewport(h->vp[0], h->vp[1], h->vp[2], h->vp[3]);
	if (h->blend) {
		glEnable(GL_BLEND);
	}
	if (h->scissor) {
		glEnable(GL_SCISSOR_TEST);
	}
}

/* f (scale times the sensor's numbers, up to range times its end) into quad.out;
 * peak is what becomes white */
static void quad_develop(const uint16_t *f, float scale, float range, double peak) {
	quad_room();
	glBindTexture(GL_TEXTURE_2D, quad.tex);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 2);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, Q_W, Q_H, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, f);
	glBindFramebuffer(GL_FRAMEBUFFER, quad.fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.mid, 0);
	glViewport(0, 0, Q_W, Q_H);
	static const float q[16] = { -1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1 };
	glUseProgram((GLuint)quad.green);
	glUniform2f(glGetUniformLocation(quad.green, "size"), Q_W, Q_H);
	glUniform1f(glGetUniformLocation(quad.green, "scale"), 1 / (959.f * scale));
	glUniform1f(glGetUniformLocation(quad.green, "range"), range);
	quad_quad(q);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.out, 0);
	glBindTexture(GL_TEXTURE_2D, quad.mid);
	glUseProgram((GLuint)quad.prog);
	double r, b;
	quad_white(&r, &b);
	float k = (float)(quad.k * 959 / 900);
	glUniform2f(glGetUniformLocation(quad.prog, "size"), Q_W, Q_H);
	glUniform3f(glGetUniformLocation(quad.prog, "gain"), k * (float)r, k, k * (float)b);
	glUniform1f(glGetUniformLocation(quad.prog, "range"), range);
	glUniform1f(glGetUniformLocation(quad.prog, "white"), (float)fmin(8, fmax(1.2, k * peak)));
	/* black, and the light the lens scatters over the whole frame */
	glUniform3f(glGetUniformLocation(quad.prog, "haze"), (Q_BLACK + 0.025f * (float)quad.mean[0]) / 959,
		(Q_BLACK + 0.025f * (float)quad.mean[1]) / 959, (Q_BLACK + 0.025f * (float)quad.mean[2]) / 959);
	glUniformMatrix3fv(glGetUniformLocation(quad.prog, "ccm"), 1, GL_FALSE, quad.cam->ccm);
	const float fw = (float)quad.cam->fw, fh = (float)quad.cam->fh;
	glUniform4f(glGetUniformLocation(quad.prog, "part"), Q_W / fw, Q_H / fh,
		(quad.cam->x0 + quad.wx) / fw, (quad.cam->y0 + quad.wy) / fh);
	quad_quad(q);
}

static void quad_finish(int frames) {
	glUseProgram((GLuint)quad.fin);
	glBindTexture(GL_TEXTURE_2D, quad.out);
	glUniform2f(glGetUniformLocation(quad.fin, "step1"), 1.f / Q_W, 1.f / Q_H);
	/* of the finished picture: with the gain, less with more frames */
	double noise = 0.02 * quad.cam->noise * sqrt(quad.k * quad.again / frames);
	glUniform1f(glGetUniformLocation(quad.fin, "noise"), (float)fmin(0.09, fmax(0.008, noise)));
	glUniform1f(glGetUniformLocation(quad.fin, "sharp"), frames > 1 ? 0.7f : 0.5f);
}

/* How high the picture is on the screen, and how wide, 1 being all of it */
static void quad_turned(int turn, float x, float y, float *s, float *t);
/* How much of the picture's width, and of its height, the shape asked for keeps */
static double quad_side(void) {
	double tall = shape_tall();
	return tall > 0 ? fmin(1, Q_W / tall / Q_H) : 1;
}
static double quad_length(void) {
	double tall = shape_tall();
	return tall > 0 ? fmin(1, Q_H * tall / Q_W) : 1;
}
static void quad_extent(double *x, double *y) {
	double tall = (double)zmc.width * Q_W * quad_length() / (Q_H * quad_side()) / zmc.height;
	*y = fmin(1, tall);
	*x = fmin(1, 1 / tall);
}

/* A place on the screen, in points, to one in the frame, 0..1; false outside it. */
static bool quad_place(double px, double py, double *fx, double *fy) {
	double x, y;
	quad_extent(&x, &y);
	double u = (px / zmc.width - 0.5) / x + 0.5, v = (py / zmc.height - 0.5) / y + 0.5;
	*fx = 0.5 + (v - 0.5) * quad_length();
	*fy = 0.5 - (u - 0.5) * quad_side();
	return u >= 0 && u <= 1 && v >= 0 && v <= 1;
}

/* The viewfinder: all of what a photo takes in, upright; the front's as a mirror
 * shows it. (The sensors lie on their sides: the end of the front's rows is up, the
 * start of the rear ones'.) */
static void quad_draw(void) {
	if (!quad.seq || !quad_gl()) {
		return;
	}
	struct quad_held h = quad_hold();
	if (quad.drawn != quad.seq) {
		quad_develop(quad.bin, 4, 1, quad.peak);
		quad.drawn = quad.seq;
		glBindFramebuffer(GL_FRAMEBUFFER, (GLuint)h.fbo);
		glViewport(h.vp[0], h.vp[1], h.vp[2], h.vp[3]);
	}
	bool done = false;
	if (zmc.style == ZMC_STYLE_DOTMATRIX && raw_gl()) {
		glUseProgram(raw.disp);
		glBindTexture(GL_TEXTURE_2D, quad.out);
		glUniform1f(raw.d_pitch, (float)(zmg_dot_pitch * zmc.scale));
	} else if (quad.plain && quad.filmed == quad.seq) {
		glUseProgram((GLuint)quad.plain);	/* the video has it finished already */
		glBindTexture(GL_TEXTURE_2D, quad.film);
		done = true;
	} else {
		quad_finish(1);
	}
	GLfloat was[4];
	glGetFloatv(GL_COLOR_CLEAR_VALUE, was);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(was[0], was[1], was[2], was[3]);
	double ex, ey;
	quad_extent(&ex, &ey);
	const float x = (float)ex, y = (float)ey, top = (float)(0.5 + (quad.mode == QUAD_FRONT ? 0.5 : -0.5) * quad_length());
	const float a = (float)(0.5 + quad_side() / 2), b = 1 - a;
	const float q[16] = { -x, y, top, a, x, y, top, b, -x, -y, 1 - top, a, x, -y, 1 - top, b };
	float f[16];		/* (turned back for the screen) */
	for (int i = 0; i < 4; i++) {
		f[i * 4] = i % 2 ? x : -x;
		f[i * 4 + 1] = i / 2 ? -y : y;
		quad_turned((360 - quad.turn) % 360, (float)(i % 2), (float)(i / 2), &f[i * 4 + 2], &f[i * 4 + 3]);
	}
	quad_quad(done ? f : q);
	quad_release(&h);
}

/* quad.out as a w x h picture, upright and not mirrored */
static bool quad_read(cairo_surface_t *sf, int frames) {
	int w = cairo_image_surface_get_width(sf), h = cairo_image_surface_get_height(sf);
	int st = cairo_image_surface_get_stride(sf);
	uint8_t *d = cairo_image_surface_get_data(sf);
	if (!d || st != w * 4) {
		return false;
	}
	glBindTexture(GL_TEXTURE_2D, quad.small);
	raw_tex_params(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindFramebuffer(GL_FRAMEBUFFER, quad.fbo2);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.small, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		return false;
	}
	glViewport(0, 0, w, h);
	quad_finish(frames);
	/* the first row read back is the picture's top */
	const float top = quad.mode == QUAD_FRONT ? 1 : 0;
	const float q[16] = { -1, -1, top, 1 - top, 1, -1, top, top, -1, 1, 1 - top, 1 - top, 1, 1, 1 - top, top };
	quad_quad(q);
	cairo_surface_flush(sf);
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, d);
	for (size_t i = 0, n = (size_t)w * h; i < n; i++) {
		uint32_t v = ((uint32_t *)d)[i];
		((uint32_t *)d)[i] = 0xff000000u | (v & 0xff) << 16 | (v & 0xff00) | (v >> 16 & 0xff);
	}
	cairo_surface_mark_dirty(sf);
	return true;
}

/* ---- a photo: several frames laid over each other ---- */

/*
 * The viewfinder goes on meanwhile. quad_poll() collects the frames as they come, a
 * thread lays them together, and quad_shot() has the GPU make the picture. Everything
 * the picture depends on is kept in shot.look, as the camera may be read another way
 * before the thread is done.
 */
struct quad_look {
	const struct quad_cam *cam;
	enum quad_mode mode;
	int w, h, wx, wy, lines;
	double again, k, mean[3], warm;
};

enum shot_state { SHOT_NONE, SHOT_OPEN, SHOT_TAKE, SHOT_DARK, SHOT_MERGE, SHOT_FAILED };
static struct {
	enum shot_state state;
	bool full;		/* with all of the main sensor's pixels */
	int want, n, skip;
	uint16_t *frame[Q_MERGE], *dark;
	int darks;
	double ratio;		/* how much darker those are, 1 without any */
	float range, scale;
	double peak, red, blue;
	bool done;		/* the thread is */
	struct quad_look look;
	uint32_t began, taken, merged;
} shot;

#define S_W (shot.look.w)
#define S_H (shot.look.h)
#define Q_TILE 64

/* how much two places differ, by green, every fourth pixel */
static double quad_cost(const uint16_t *a, const uint16_t *b, int x, int y, int size, int step, int dx, int dy) {
	double s = 0;
	int n = 0;
	for (int j = y; j < y + size; j += step) {
		if (j < 0 || j >= S_H || j + dy < 0 || j + dy >= S_H) {
			continue;
		}
		const uint16_t *p = a + (size_t)j * S_W, *q = b + (size_t)(j + dy) * S_W;
		for (int i = x + 1; i < x + size; i += step) {
			if (i < 0 || i >= S_W || i + dx < 0 || i + dx >= S_W) {
				continue;
			}
			s += abs((int)p[i] - q[i + dx]);
			n++;
		}
	}
	return n ? s / n : 1e9;
}

/* Where the whole of f lies on ref. Shifts are even, to keep the colours. */
static void quad_align(const uint16_t *ref, const uint16_t *f, int *gx, int *gy) {
	*gx = *gy = 0;
	double best = quad_cost(ref, f, 0, 0, S_W, 16, 0, 0) * 0.98;
	for (int reach = shot.look.cam->mw > 3000 ? 64 : 32, step = 8; step >= 2; reach = step, step /= 2) {
		int cx = *gx, cy = *gy;
		for (int dy = -reach; dy <= reach; dy += step) {
			for (int dx = -reach; dx <= reach; dx += step) {
				double c = quad_cost(ref, f, 0, 0, S_W, 16, cx + dx, cy + dy);
				if (c < best) {
					best = c;
					*gx = cx + dx;
					*gy = cy + dy;
				}
			}
		}
	}
}

struct quad_part {
	const uint16_t *ref, *f;
	float *sum, *weight;
	double again;
	int gx, gy, first;
};

#define Q_THREADS 4

/* every Q_THREADS'th row of tiles, from the first */
static void *quad_merge_part(void *data) {
	const struct quad_part *part = data;
	const uint16_t *ref = part->ref, *f = part->f;
	float *sum = part->sum, *weight = part->weight;
	const float again = (float)part->again;
	const int gx = part->gx, gy = part->gy;
	for (int ty = part->first * Q_TILE; ty < S_H; ty += Q_TILE * Q_THREADS) {
		for (int tx = 0; tx < S_W; tx += Q_TILE) {
			int bx = gx, by = gy;
			double tb = quad_cost(ref, f, tx, ty, Q_TILE, 4, gx, gy) * 0.95;
			for (int dy = -4; dy <= 4; dy += 2) {
				for (int dx = -4; dx <= 4; dx += 2) {
					double c = quad_cost(ref, f, tx, ty, Q_TILE, 4, gx + dx, gy + dy);
					if (c < tb) {
						tb = c;
						bx = gx + dx;
						by = gy + dy;
					}
				}
			}
			for (int y = ty; y < ty + Q_TILE && y < S_H; y += 2) {
				if (y + by < 0 || y + by + 1 >= S_H) {
					continue;
				}
				for (int x = tx; x < tx + Q_TILE && x < S_W; x += 2) {
					if (x + bx < 0 || x + bx + 1 >= S_W) {
						continue;
					}
					size_t a = (size_t)y * S_W + x, b = (size_t)(y + by) * S_W + x + bx;
					float d = 0, l = 0;
					for (int c = 0; c < 4; c++) {
						size_t o = (c & 1) + (size_t)(c >> 1) * S_W;
						d += (float)f[b + o] - ref[a + o];
						l += ref[a + o];
					}
					/* measured, in block sums: a floor, and light's own noise */
					l = l / 4 - 4 * shot.look.cam->black;
					float var = (shot.look.cam->floor + shot.look.cam->shot * again * (l > 0 ? l : 0)) * 2 * 4;
					float w = 1 / (1 + d * d / (var * 4));
					w = w * w;
					for (int c = 0; c < 4; c++) {
						size_t o = (c & 1) + (size_t)(c >> 1) * S_W;
						sum[a + o] += f[b + o] * w;
						weight[a + o] += w;
					}
				}
			}
		}
	}
	return NULL;
}

/* f onto ref: sum and weight gain what fits */
static void quad_merge(const uint16_t *ref, const uint16_t *f, float *sum, float *weight, double again) {
	struct quad_part part[Q_THREADS];
	pthread_t t[Q_THREADS];
	bool on[Q_THREADS];
	int gx, gy;
	quad_align(ref, f, &gx, &gy);
	for (int i = 0; i < Q_THREADS; i++) {
		part[i] = (struct quad_part){ ref, f, sum, weight, again, gx, gy, i };
		on[i] = pthread_create(&t[i], NULL, quad_merge_part, &part[i]) == 0;
		if (!on[i]) {
			quad_merge_part(&part[i]);
		}
	}
	for (int i = 0; i < Q_THREADS; i++) {
		if (on[i]) {
			pthread_join(t[i], NULL);
		}
	}
}

/* The mean of the frames (sum, in block sums) with its brightest parts from a frame
 * ratio times darker. False, and sum as it was, if the two do not belong together. */
static bool quad_bright(float *sum, const uint16_t *ref, uint16_t *dark, uint16_t *tmp, double ratio) {
	const float zero = 4 * shot.look.cam->black, from = zero + 2300, full = zero + 3100;
	double a = 0, b = 0;
	for (size_t i = 0, n = (size_t)S_W * S_H; i < n; i++) {
		float v = (dark[i] - zero) * (float)ratio + zero;
		if (sum[i] > zero + 800 && sum[i] < from) {
			a += sum[i] - zero;
			b += v - zero;
		}
		tmp[i] = (uint16_t)fminf(from, fmaxf(0, v));
	}
	if (a > 0 && fabs(b / a - 1) > 0.25) {
		return false;	/* the sensor had not followed, or the light changed */
	}
	uint16_t *cut = malloc((size_t)S_W * S_H * 2);
	if (!cut) {
		return false;
	}
	for (size_t i = 0, n = (size_t)S_W * S_H; i < n; i++) {
		cut[i] = ref[i] < from ? ref[i] : (uint16_t)from;
	}
	int gx, gy;
	quad_align(cut, tmp, &gx, &gy);
	free(cut);
	for (int y = 0; y < S_H; y += 2) {
		for (int x = 0; x < S_W; x += 2) {
			float *p = sum + (size_t)y * S_W + x;
			float top = fmaxf(fmaxf(p[0], p[1]), fmaxf(p[S_W], p[S_W + 1]));
			if (top <= from) {
				continue;
			}
			int sx = x + gx, sy = y + gy;
			sx = sx < 0 ? 0 : sx > S_W - 2 ? S_W - 2 : sx;
			sy = sy < 0 ? 0 : sy > S_H - 2 ? S_H - 2 : sy;
			const uint16_t *d = dark + (size_t)sy * S_W + sx;
			float w = fminf(1, (top - from) / (full - from));
			/* Too bright here and dark there: something moved in between. Then it stays
			 * plain white, not a dark ghost of what was there later. */
			float green = fmaxf(p[1], p[S_W]) - zero;
			float fits = ((float)(d[1] > d[S_W] ? d[1] : d[S_W]) - zero) * (float)ratio / fmaxf(green, 1);
			fits = fminf(1, fmaxf(0, (fits - 0.6f) / 0.3f));
			const float plain[4] = { green / (float)shot.red, green, green, green / (float)shot.blue };
			for (int c = 0; c < 4; c++) {
				size_t o = (c & 1) + (size_t)(c >> 1) * S_W;
				float v = plain[c] + ((d[o] - zero) * (float)ratio - plain[c]) * fits;
				p[o] += (v + zero - p[o]) * w;
			}
		}
	}
	return true;
}

/* how bright the brightest 0.3 % of green is, 1 being the sensor's end */
static double quad_peak(const float *f) {
	static uint32_t bins[1024];
	uint32_t n = 0, over = 0;
	memset(bins, 0, sizeof(bins));
	for (int y = 0; y < S_H; y += 4) {
		for (int x = 1; x < S_W; x += 4) {
			int i = (int)((f[(size_t)y * S_W + x] / 4 - shot.look.cam->black) / 959 * 64);
			bins[i < 0 ? 0 : i > 1023 ? 1023 : i]++;
			n++;
		}
	}
	int i = 1023;
	while (i > 0 && (over += bins[i]) < n * 3 / 1000) {
		i--;
	}
	return (i + 1) / 64.;
}

static struct quad_look quad_look_now(void) {
	return (struct quad_look){ quad.cam, quad.mode, quad.w, quad.h, quad.wx, quad.wy, quad.lines, quad.again, quad.k,
		{ quad.mean[0], quad.mean[1], quad.mean[2] }, quad.warm };
}
static void quad_look_be(const struct quad_look *l) {
	quad.cam = l->cam;
	quad.mode = l->mode;
	quad.w = l->w;
	quad.h = l->h;
	quad.wx = l->wx;
	quad.wy = l->wy;
	quad.lines = l->lines;
	quad.again = l->again;
	quad.k = l->k;
	memcpy(quad.mean, l->mean, sizeof(quad.mean));
	quad.warm = l->warm;
}

static void shot_free(void) {
	for (int i = 0; i < Q_MERGE; i++) {
		free(shot.frame[i]);
		shot.frame[i] = NULL;
	}
	free(shot.dark);
	shot.dark = NULL;
}

/* The frames to one: into frame[0], shot.scale times the sensor's numbers. */
static void *shot_merge(void *unused) {
	(void)unused;
	size_t n = (size_t)S_W * S_H;
	uint16_t *ref = shot.frame[0];
	float *sum = malloc(n * sizeof(float)), *weight = malloc(n * sizeof(float));
	shot.range = 1;
	if (sum && weight) {
		for (size_t i = 0; i < n; i++) {
			sum[i] = ref[i];
			weight[i] = 1;
		}
		for (int i = 1; i < shot.n; i++) {
			quad_merge(ref, shot.frame[i], sum, weight, shot.look.again);
		}
		for (size_t i = 0; i < n; i++) {
			sum[i] /= weight[i];
		}
		uint16_t *tmp = shot.n > 1 ? shot.frame[1] : NULL;	/* (done with) */
		if (shot.dark && tmp) {
			for (size_t i = 0; i < n; i++) {
				shot.dark[i] = (uint16_t)(shot.dark[i] / shot.darks);
			}
			if (quad_bright(sum, ref, shot.dark, tmp, shot.ratio)) {
				shot.range = (float)shot.ratio;
			}
		}
		/* 16 bits hold the range: sixteenths of the sensor's steps, or what fits */
		shot.scale = fminf(16, 60000 / (1023 * shot.range));
		shot.peak = fmin(shot.range, quad_peak(sum));
		for (size_t i = 0; i < n; i++) {
			ref[i] = (uint16_t)fminf(65535, sum[i] / 4 * shot.scale + 0.5f);
		}
	} else {			/* the first alone is a photo too */
		shot.n = 1;
		shot.scale = 4;
		shot.peak = 1;
	}
	free(sum);
	free(weight);
	__atomic_store_n(&shot.done, true, __ATOMIC_RELEASE);
	return NULL;
}

static bool quad_bright_enough(void) {
	return quad.lines * Q_LINE * quad.again * quad.k < 0.45;	/* 1/10 s and a gain of 4.5 */
}

/* Frames are being collected: neither light nor focus may change. */
static bool shot_taking(void) {
	return shot.state == SHOT_OPEN || shot.state == SHOT_TAKE || shot.state == SHOT_DARK;
}

static void shot_begin(void) {
	shot.look = quad_look_now();
	quad_white(&shot.red, &shot.blue);
	shot.n = shot.darks = 0;
	shot.ratio = 1;
	/* so many that it takes no more than 0.4 s, as long as there are three */
	double each = fmax(quad.lines, Q_SH + quad.cam->blank) * Q_LINE;
	int most = shot.full ? Q_MERGE_FULL : Q_MERGE;
	shot.want = (int)fmin(most, fmax(each > 0.14 ? 2 : 3, floor(0.4 / each)));
	shot.state = SHOT_TAKE;
}

/* A photo begins with the next frame. full: with all of the main sensor's pixels,
 * which costs a changeover there and back. */
static bool shot_start(bool full) {
	if (shot.state || !quad.seq) {
		return false;
	}
	shot.began = zmc_now_ms();
	shot.done = false;
	shot.full = full && quad.mode == QUAD_MAIN && quad_bright_enough();
	if (shot.full) {
		if (!quad_open(QUAD_MAIN_FULL, true)) {
			quad_open(QUAD_MAIN, true);
			return false;
		}
		shot.skip = 4;		/* the lens is back in place by then */
		shot.state = SHOT_OPEN;
	} else {
		shot_begin();
	}
	return true;
}

static uint16_t *shot_room(void) {
	return malloc((size_t)S_W * S_H * sizeof(uint16_t));
}

/* All frames are here, or no more will come. */
static void shot_taken(bool ok) {
	pthread_t t;
	shot.taken = zmc_now_ms();
	if (shot.full) {
		quad_open(QUAD_MAIN, true);	/* (quad_poll starts it again if this fails) */
	} else if (shot.ratio > 1) {
		quad_expose(shot.look.lines, shot.look.again);
	}
	if (shot.darks < 3) {
		free(shot.dark);
		shot.dark = NULL;
	}
	if (!ok || !shot.n) {
		shot_free();
		shot.state = SHOT_FAILED;
		return;
	}
	shot.state = SHOT_MERGE;
	if (pthread_create(&t, NULL, shot_merge, NULL) != 0) {
		shot_merge(NULL);
	} else {
		pthread_detach(t);
	}
}

/* In place of the viewfinder's own reading, while frames are collected. True if there is
 * a new one for the viewfinder too. */
static bool shot_poll(void) {
	uint32_t now = zmc_now_ms();
	int patience = (int)(quad.lines * Q_LINE * 1000 * 2) + 400;
	if (now - shot.began > 6000) {
		shot_taken(shot.n > 0 && shot.state != SHOT_OPEN);
		return false;
	}
	if (now - quad.since > (uint32_t)patience) {	/* a start that gave nothing, or a stream that stopped */
		if (shot.state == SHOT_OPEN) {
			quad_open(QUAD_MAIN_FULL, true);
		} else {
			shot_taken(shot.n > 0);
		}
		return false;
	}
	if (shot.state == SHOT_OPEN) {
		uint16_t *to = malloc((size_t)Q_W * Q_H * sizeof(uint16_t));
		if (to && quad_take(to, 0) && --shot.skip <= 0) {
			shot_begin();
		}
		free(to);
		return false;
	}
	if (shot.state == SHOT_DARK) {
		uint16_t *to = shot.skip > 0 || shot.darks ? shot_room() : shot.dark;
		if (to && quad_take(to, 0)) {
			if (shot.skip > 0) {
				shot.skip--;	/* the change takes three frames */
			} else {
				for (size_t i = 0, n = shot.darks ? (size_t)S_W * S_H : 0; i < n; i++) {
					shot.dark[i] = (uint16_t)(shot.dark[i] + to[i]);
				}
				shot.darks++;	/* its noise grows by the ratio: three of them */
			}
		}
		if (to != shot.dark) {
			free(to);
		}
		if (shot.darks == 3) {
			shot_taken(true);
		}
		return false;
	}
	uint16_t *to = shot_room();
	if (!to) {
		shot_taken(shot.n > 0);
		return false;
	}
	if (!quad_take(to, 0)) {
		free(to);
		return false;
	}
	shot.frame[shot.n++] = to;
	if (!shot.full) {
		memcpy(quad.bin, to, (size_t)S_W * S_H * sizeof(uint16_t));
		quad.seq++;
	}
	if (shot.n == shot.want) {
		size_t clipped = 0, n = (size_t)S_W * S_H;
		for (size_t i = 0; i < n; i += 5) {
			clipped += to[i] > 3700;
		}
		int less = (int)fmax(24, quad.lines * quad.again / Q_SHORT);
		double ratio = quad.lines * quad.again / less;
		if (clipped > n / 5 / 500 && ratio > 1.5 && (shot.dark = shot_room())) {
			shot.ratio = ratio;
			shot.skip = 3;
			shot.state = SHOT_DARK;
			quad_expose(less, 1);
		} else {
			shot_taken(true);
		}
	}
	return !shot.full;
}

/* The photo, once it is there: all of the frame, upright. NULL with SHOT_NONE: it failed. */
static cairo_surface_t *shot_picture(void) {
	if (shot.state == SHOT_FAILED) {
		shot.state = SHOT_NONE;
		return NULL;
	}
	if (shot.state != SHOT_MERGE || !__atomic_load_n(&shot.done, __ATOMIC_ACQUIRE)) {
		return NULL;
	}
	shot.merged = zmc_now_ms();
	cairo_surface_t *sf = NULL;
	if (quad_gl()) {
		struct quad_look now = quad_look_now();
		struct quad_held h = quad_hold();
		quad_look_be(&shot.look);
		sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, Q_H, Q_W);
		quad_develop(shot.frame[0], shot.scale, shot.range, shot.peak);
		if (!quad_read(sf, shot.n)) {
			cairo_surface_destroy(sf);
			sf = NULL;
		}
		quad_look_be(&now);
		quad.drawn = 0;
		quad_release(&h);
	}
	fprintf(stderr, "ztcamera: photo: %d frames%s of %dx%d, %.0f ms each: taken in %u ms, merged in %u, developed in %u\n",
		shot.n, shot.dark ? " and 3 dark" : "", S_W, S_H, shot.look.lines * shot.look.cam->line * 1000,
		shot.taken - shot.began, shot.merged - shot.taken, zmc_now_ms() - shot.merged);
	shot_free();
	shot.state = SHOT_NONE;
	return sf;
}

/* The camera is being changed: what is still being collected is given up. */
static void shot_drop(void) {
	if (shot_taking()) {
		shot_free();
		shot.state = SHOT_NONE;
	}
}

/* The small frame a recording is made of. */
static void quad_to_frame(void) {
	if (!src.frame || !quad_gl()) {
		return;
	}
	struct quad_held h = quad_hold();
	if (quad.drawn != quad.seq) {
		quad_develop(quad.bin, 4, 1, quad.peak);
		quad.drawn = quad.seq;
	}
	if (quad_read(src.frame, 1)) {
		src.rev++;
	}
	quad_release(&h);
}

/* A point of the picture turned by a quarter, two or three (degrees, against the clock),
 * from the left and the top, 0..1: where it is in the picture as it was. */
static void quad_turned(int turn, float x, float y, float *s, float *t) {
	*s = turn == 90 ? 1 - y : turn == 180 ? 1 - x : turn == 270 ? y : x;
	*t = turn == 90 ? x : turn == 180 ? 1 - y : turn == 270 ? 1 - x : y;
}

/* The newest frame as a video's: NV12, w x h, turned as quad.turn says. What comes out is the one before
 * it, and when that was: waiting for the GPU to finish the newest would cost more time
 * than a frame has. to may be NULL; quad.behind says whether there is one to fetch. */
static bool quad_film(uint8_t *to, int w, int h, int64_t *when) {
	if (!quad.seq || !quad_gl() || !quad.nv12) {
		return false;
	}
	struct quad_held was = quad_hold();
	if (quad.drawn != quad.seq) {
		quad_develop(quad.bin, 4, 1, quad.peak);
		quad.drawn = quad.seq;
	}
	static int fw, fh, flip;
	if (fw != w || fh != h) {
		fw = w;
		fh = h;
		const struct { unsigned tex; int w, h; } t[3] = { { quad.film, w, h },
			{ quad.planes[0], w / 4, h * 3 / 2 }, { quad.planes[1], w / 4, h * 3 / 2 } };
		for (int i = 0; i < 3; i++) {
			glBindTexture(GL_TEXTURE_2D, t[i].tex);
			raw_tex_params(GL_LINEAR);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, t[i].w, t[i].h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
		}
	}
	glBindFramebuffer(GL_FRAMEBUFFER, quad.fbo2);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.film, 0);
	bool ok = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	glViewport(0, 0, w, h);
	quad_finish(1);
	const bool front = quad.mode == QUAD_FRONT;
	const float top = 0.5f + (front ? 0.5f : -0.5f) * (float)quad_length(), half = (float)quad_side() / 2;
	const float l = front ? 0.5f - half : 0.5f + half, r = 1 - l;
	float q[16];
	for (int i = 0; i < 4; i++) {
		float x = (float)(i % 2), y = (float)(i / 2), s, t;
		quad_turned(quad.turn, x, y, &s, &t);
		q[i * 4] = x * 2 - 1;
		q[i * 4 + 1] = y * 2 - 1;
		q[i * 4 + 2] = top + (1 - 2 * top) * t;
		q[i * 4 + 3] = l + (r - l) * s;
	}
	quad_quad(q);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.planes[flip], 0);
	ok = ok && glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
	glViewport(0, 0, w / 4, h * 3 / 2);
	glUseProgram((GLuint)quad.nv12);
	glBindTexture(GL_TEXTURE_2D, quad.film);
	glUniform2f(glGetUniformLocation(quad.nv12, "size"), (float)w, (float)h);
	static const float all[16] = { -1, -1, 0, 0, 1, -1, 1, 0, -1, 1, 0, 1, 1, 1, 1, 1 };
	quad_quad(all);
	glFlush();
	quad.filmed = quad.seq;
	flip = !flip;
	bool got = quad.behind && to;
	if (got) {
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, quad.planes[flip], 0);
		glPixelStorei(GL_PACK_ALIGNMENT, 4);
		glReadPixels(0, 0, w / 4, h * 3 / 2, GL_RGBA, GL_UNSIGNED_BYTE, to);
		*when = quad.behind_when;
	}
	quad.behind = ok;
	quad.behind_when = quad.when;
	quad_release(&was);
	return got && glGetError() == GL_NO_ERROR;
}
