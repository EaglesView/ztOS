// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * The OnePlus 6's front camera (Sony IMX371), straight from the kernel's camss.
 *
 * Its colour filters come in 2x2 blocks (Quad Bayer) while the driver calls the
 * frame a plain Bayer one: developed as that, it is grey with a lattice of dots.
 * Here each block becomes one pixel, 4656x3448 down to 2328x1724, which is a plain
 * Bayer frame again and has a quarter of the noise power. The GPU does the rest.
 *
 * All numbers were measured on the phone, none are from a vendor's tuning:
 * - black 64.2 of 1023, from ladders of exposures at both ends of the gain
 * - analogue gain 1024/(1024-g), at most 1.88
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

#define Q_SW 4656
#define Q_SH 3496		/* the last rows of it are empty */
#define Q_W 2328
#define Q_H 1724
#define Q_BUFS 4
#define Q_BLACK 64.2f
#define Q_LINE 11.53e-6		/* seconds a line: (4656 + 1376) / 523.2 MHz */
#define Q_LINES 3542		/* the longest exposure at full frame rate */
#define Q_LINES_DIM 7225	/* and in the dark, 12 frames a second */
#define Q_FLICKER 722.7		/* 1/120 s: whole periods of 60 Hz light show no bands */
#define Q_AGAIN_MAX 1.88
#define Q_MERGE 6		/* frames a photo is made of */
#define Q_SHORT 8		/* and one this much darker, for what is too bright in them */

static struct {
	int fd, sub;
	void *map[Q_BUFS];
	size_t len[Q_BUFS];
	int nbuf;
	uint16_t *bin;		/* the newest frame, block sums: 4 x the sensor's scale */
	uint32_t seq, drawn;
	int lines, settle;
	double again, k;	/* k: what the GPU multiplies by */
	double lum;		/* log-mean green per line and gain */
	double lift;		/* brighter than usual: a scene that is all one tone */
	double peak;		/* the brightest of the frame, 1 is the sensor's end */
	double mean[3], warm;
	bool warm_set;
	unsigned tex, mid, out, fbo, small, fbo2;
	int prog, green, fin;
} quad = { .fd = -1, .sub = -1, .again = 1, .k = 1, .lines = Q_LINES, .lift = 1, .peak = 1 };

/* ---- the kernel's side ---- */

static int quad_node(const struct media_entity_desc *e) {
	char path[80], line[128], dev[96] = "";
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/uevent", e->dev.major, e->dev.minor);
	FILE *f = fopen(path, "r");
	while (f && fgets(line, sizeof(line), f)) {
		if (sscanf(line, "DEVNAME=%90s", dev) == 1) {
			break;
		}
	}
	if (f) {
		fclose(f);
	}
	snprintf(path, sizeof(path), "/dev/%s", dev);
	return dev[0] ? open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK) : -1;
}

static bool quad_ctl(uint32_t id, int v) {
	struct v4l2_ext_control c = { .id = id, .value = v };
	struct v4l2_ext_controls cs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &c };
	return ioctl(quad.sub, VIDIOC_S_EXT_CTRLS, &cs) == 0;
}

static void quad_expose(int lines, double again) {
	int g = (int)lrint(1024 - 1024 / again);
	/* the frame grows with the exposure, never the other way round */
	int blank = lines > Q_LINES ? lines + 10 - Q_SH : 56;
	if (lines > quad.lines) {
		quad_ctl(V4L2_CID_VBLANK, blank);
	}
	quad_ctl(V4L2_CID_EXPOSURE, lines);
	if (lines <= quad.lines) {
		quad_ctl(V4L2_CID_VBLANK, blank);
	}
	quad_ctl(V4L2_CID_ANALOGUE_GAIN, g < 0 ? 0 : g > 480 ? 480 : g);
	quad.lines = lines;
	quad.again = again;
	quad.settle = 3;
}

static void quad_close(void) {
	if (quad.fd >= 0) {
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
	static const char *const names[N] = { "imx371", "msm_csiphy", "msm_csid0", "msm_vfe0_rdi0", "msm_vfe0_video0" };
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

static bool quad_open(void) {
	quad_close();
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
	if (!quad.bin) {
		quad.bin = malloc(Q_W * Q_H * sizeof(uint16_t));
	}
	int type = f.type;
	ok = ok && quad.bin;
	if (ok) {
		quad_ctl(V4L2_CID_HFLIP, 0);
		quad_ctl(V4L2_CID_VFLIP, 0);
		quad_ctl(V4L2_CID_WIDE_DYNAMIC_RANGE, 0);
		quad_ctl(V4L2_CID_DIGITAL_GAIN, 1024);
		quad_expose((int)(Q_FLICKER * 4), 1);
		ok = ioctl(quad.fd, VIDIOC_STREAMON, &type) == 0;
	}
	if (!ok) {
		fprintf(stderr, "ztcamera: front camera: %s\n", strerror(errno));
		quad_close();
		return false;
	}
	quad.seq = quad.drawn = 0;
	quad.lum = 0;
	quad.lift = quad.peak = 1;
	quad.warm_set = false;
	return true;
}

/* ---- a frame ---- */

/* Blocks of 2x2 to one, as sums. Four pixels are five bytes; the fifth holds the
 * low bits, which this sensor leaves at 2, so two is what they add. */
static void quad_bin_rows(const uint8_t *in, size_t stride, uint16_t *out, int y0, int y1) {
	/* the camera's memory is slow to read in small steps: a row at a time first */
	uint8_t line[2][Q_SW * 5 / 4 + 16];
	for (int y = y0; y < y1; y++) {
		memcpy(line[0], in + (size_t)y * 2 * stride, Q_SW * 5 / 4);
		memcpy(line[1], in + ((size_t)y * 2 + 1) * stride, Q_SW * 5 / 4);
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

/* The newest frame into to; false if none came within wait ms. */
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
	}
	if (got < 0) {
		return false;
	}
	quad_bin_rows(quad.map[got], src.stride, to, 0, Q_H);
	quad_queue((unsigned)got);
	return true;
}

/* ---- exposure and white, from cells over the whole frame ---- */

#define Q_DAY_R 0.8629		/* log(2.37), log(1.75): white in daylight */
#define Q_DAY_B 0.5596
#define Q_WARM_R 0.3784		/* log(1.46), log(3.03): and in warm light */
#define Q_WARM_B 1.1086

static void quad_plan(int *lines, double *again, double *k) {
	static const double shutter[10] = { 0, 4, 1, 1 / 4., 1 / 15., 1 / 30., 1 / 125., 1 / 500., 1 / 2000., 1 / 8000. };
	double ev = exp2((ui.ctl[4] - 6) * 0.5);
	double need = 0.145 * quad.lift * ev / fmax(quad.lum, 1e-9);	/* lines x gain x k */
	double l, g;
	if (ui.ctl[3]) {
		l = shutter[ui.ctl[3]] / Q_LINE;
		g = need / 1.3 / l;
	} else if (ui.ctl[2]) {
		l = fmin(need / (100 << (ui.ctl[2] - 1)) * 100, Q_LINES_DIM);
		g = 1;
	} else {
		l = fmin(need / 1.3, Q_LINES);
		if (need / 1.3 > Q_LINES * Q_AGAIN_MAX) {
			l = fmin(need / 1.3 / Q_AGAIN_MAX, Q_LINES_DIM);
		}
		if (l >= Q_FLICKER) {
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
	static float cell[(Q_W / 32) * (Q_H / 32)], tops[(Q_W / 32) * (Q_H / 32)];
	int cells = 0;
	double logs = 0, n = 0, sum[3] = { 0, 0, 0 }, wt = 0, wa = 0, all = 0;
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
		quad.mean[i] = fmax(0, sum[i] / (Q_W / 32 * (Q_H / 32 - 1)));
	}
	double warm = fmin(1.4, fmax(0, wa / (wt + 0.02 * all + 1e-6)));
	quad.warm += (warm - quad.warm) * (quad.warm_set ? 0.15 : 1);
	quad.warm_set = true;
	if (quad.settle > 0) {		/* frames from before the last change */
		quad.settle--;
		return;
	}
	qsort(cell, (size_t)cells, sizeof(cell[0]), quad_up);
	qsort(tops, (size_t)cells, sizeof(tops[0]), quad_up);
	quad.lift += (quad_lift(cell[cells * 9 / 10], exp(logs / n)) - quad.lift) * 0.25;
	quad.peak += (fmin(1, fmax(0.02, tops[cells * 99 / 100])) - quad.peak) * 0.5;
	double lum = exp(logs / n) / (quad.lines * quad.again);
	quad.lum = quad.lum > 0 ? exp(log(quad.lum) * 0.5 + log(lum) * 0.5) : lum;
	int lines;
	double again, k;
	quad_plan(&lines, &again, &k);
	if (fabs(lines - quad.lines) > quad.lines * 0.06 || fabs(again - quad.again) > 0.06) {
		quad_expose(lines, again);
	}
	quad.k += (k - quad.k) * 0.5;
}

/* What red and blue are multiplied by. A third of a warm light's colour is left in
 * the picture: more than that and a white wall under a lamp is brown. */
static void quad_white(double *r, double *b) {
	static const double preset[5] = { 0, -0.12, 0, 0.45, 1.2 };
	double t = ui.ctl[0] ? preset[ui.ctl[0]] : quad.warm * 0.35;
	*r = exp(Q_DAY_R + (Q_WARM_R - Q_DAY_R) * t) / 1.065;
	*b = exp(Q_DAY_B + (Q_WARM_B - Q_DAY_B) * t) / 1.065;
}

static bool quad_poll(void) {
	if (quad.fd < 0 || !quad_take(quad.bin, 0)) {
		return false;
	}
	quad.seq++;
	quad_stats(quad.bin);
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
		"uniform vec2 size; uniform vec3 gain; uniform vec3 haze; uniform mat3 ccm; uniform float range; uniform float white;"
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
		" vec2 q=uv-.5; float r2=dot(q,q)*1.05;"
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
	GLuint t[4], b[2];
	glGenTextures(4, t);
	quad.mid = t[3];
	glGenFramebuffers(2, b);
	quad.tex = t[0];
	quad.out = t[1];
	quad.small = t[2];
	quad.fbo = b[0];
	quad.fbo2 = b[1];
	GLint held;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &held);
	glBindTexture(GL_TEXTURE_2D, quad.tex);
	raw_tex_params(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE_ALPHA, Q_W, Q_H, 0, GL_LUMINANCE_ALPHA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, quad.out);
	raw_tex_params(GL_LINEAR);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Q_W, Q_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, quad.mid);
	raw_tex_params(GL_NEAREST);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, Q_W, Q_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
	glBindTexture(GL_TEXTURE_2D, (GLuint)held);
	return true;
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
	static const float ccm[9] = { 2.561f, -0.163f, 0.013f, -1.493f, 1.422f, -0.445f, -0.068f, -0.259f, 1.432f };
	glUniformMatrix3fv(glGetUniformLocation(quad.prog, "ccm"), 1, GL_FALSE, ccm);	/* column first */
	quad_quad(q);
}

static void quad_finish(int frames) {
	glUseProgram((GLuint)quad.fin);
	glBindTexture(GL_TEXTURE_2D, quad.out);
	glUniform2f(glGetUniformLocation(quad.fin, "step1"), 1.f / Q_W, 1.f / Q_H);
	/* of the finished picture: with the gain, less with more frames */
	double noise = 0.02 * sqrt(quad.k * quad.again / frames);
	glUniform1f(glGetUniformLocation(quad.fin, "noise"), (float)fmin(0.09, fmax(0.008, noise)));
	glUniform1f(glGetUniformLocation(quad.fin, "sharp"), frames > 1 ? 0.7f : 0.5f);
}

/* The viewfinder: all of what a photo takes in, upright, and as a mirror shows it.
 * (The sensor lies on its side, the end of its rows up.) */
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
	if (zmc.style == ZMC_STYLE_DOTMATRIX && raw_gl()) {
		glUseProgram(raw.disp);
		glBindTexture(GL_TEXTURE_2D, quad.out);
		glUniform1f(raw.d_pitch, (float)(zmg_dot_pitch * zmc.scale));
	} else {
		quad_finish(1);
	}
	GLfloat was[4];
	glGetFloatv(GL_COLOR_CLEAR_VALUE, was);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glClearColor(was[0], was[1], was[2], was[3]);
	double tall = (double)zmc.width * Q_W / Q_H / zmc.height;
	float y = (float)fmin(1, tall), x = (float)fmin(1, 1 / tall);
	const float q[16] = { -x, y, 1, 1, x, y, 1, 0, -x, -y, 0, 1, x, -y, 0, 0 };
	quad_quad(q);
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
	static const float q[16] = { -1, -1, 1, 0, 1, -1, 1, 1, -1, 1, 0, 0, 1, 1, 0, 1 };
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

#define Q_TILE 64

/* how much two places differ, by green, every fourth pixel */
static double quad_cost(const uint16_t *a, const uint16_t *b, int x, int y, int size, int step, int dx, int dy) {
	double s = 0;
	int n = 0;
	for (int j = y; j < y + size; j += step) {
		if (j < 0 || j >= Q_H || j + dy < 0 || j + dy >= Q_H) {
			continue;
		}
		const uint16_t *p = a + (size_t)j * Q_W, *q = b + (size_t)(j + dy) * Q_W;
		for (int i = x + 1; i < x + size; i += step) {
			if (i < 0 || i >= Q_W || i + dx < 0 || i + dx >= Q_W) {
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
	double best = quad_cost(ref, f, 0, 0, Q_W, 16, 0, 0) * 0.98;
	for (int reach = 32, step = 8; step >= 2; reach = step, step /= 2) {
		int cx = *gx, cy = *gy;
		for (int dy = -reach; dy <= reach; dy += step) {
			for (int dx = -reach; dx <= reach; dx += step) {
				double c = quad_cost(ref, f, 0, 0, Q_W, 16, cx + dx, cy + dy);
				if (c < best) {
					best = c;
					*gx = cx + dx;
					*gy = cy + dy;
				}
			}
		}
	}
}

/* f onto ref: sum and weight gain what fits */
static void quad_merge(const uint16_t *ref, const uint16_t *f, float *sum, float *weight, double again) {
	int gx, gy;
	quad_align(ref, f, &gx, &gy);
	for (int ty = 0; ty < Q_H; ty += Q_TILE) {
		for (int tx = 0; tx < Q_W; tx += Q_TILE) {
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
			for (int y = ty; y < ty + Q_TILE && y < Q_H; y += 2) {
				if (y + by < 0 || y + by + 1 >= Q_H) {
					continue;
				}
				for (int x = tx; x < tx + Q_TILE && x < Q_W; x += 2) {
					if (x + bx < 0 || x + bx + 1 >= Q_W) {
						continue;
					}
					size_t a = (size_t)y * Q_W + x, b = (size_t)(y + by) * Q_W + x + bx;
					float d = 0, l = 0;
					for (int c = 0; c < 4; c++) {
						size_t o = (c & 1) + (size_t)(c >> 1) * Q_W;
						d += (float)f[b + o] - ref[a + o];
						l += ref[a + o];
					}
					/* measured, in block sums: a floor, and light's own noise */
					l = l / 4 - 4 * Q_BLACK;
					float var = (80 + 1.4f * (float)again * (l > 0 ? l : 0)) * 2 * 4;
					float w = 1 / (1 + d * d / (var * 4));
					w = w * w;
					for (int c = 0; c < 4; c++) {
						size_t o = (c & 1) + (size_t)(c >> 1) * Q_W;
						sum[a + o] += f[b + o] * w;
						weight[a + o] += w;
					}
				}
			}
		}
	}
}

/* The mean of the frames (sum, in block sums) with its brightest parts from a frame
 * ratio times darker. False, and sum as it was, if the two do not belong together. */
static bool quad_bright(float *sum, const uint16_t *ref, uint16_t *dark, uint16_t *tmp, double ratio) {
	const float zero = 4 * Q_BLACK, from = zero + 2300, full = zero + 3100;
	double a = 0, b = 0;
	for (size_t i = 0, n = (size_t)Q_W * Q_H; i < n; i++) {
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
	uint16_t *cut = malloc((size_t)Q_W * Q_H * 2);
	if (!cut) {
		return false;
	}
	for (size_t i = 0, n = (size_t)Q_W * Q_H; i < n; i++) {
		cut[i] = ref[i] < from ? ref[i] : (uint16_t)from;
	}
	int gx, gy;
	double red, blue;
	quad_align(cut, tmp, &gx, &gy);
	quad_white(&red, &blue);
	free(cut);
	for (int y = 0; y < Q_H; y += 2) {
		for (int x = 0; x < Q_W; x += 2) {
			float *p = sum + (size_t)y * Q_W + x;
			float top = fmaxf(fmaxf(p[0], p[1]), fmaxf(p[Q_W], p[Q_W + 1]));
			if (top <= from) {
				continue;
			}
			int sx = x + gx, sy = y + gy;
			sx = sx < 0 ? 0 : sx > Q_W - 2 ? Q_W - 2 : sx;
			sy = sy < 0 ? 0 : sy > Q_H - 2 ? Q_H - 2 : sy;
			const uint16_t *d = dark + (size_t)sy * Q_W + sx;
			float w = fminf(1, (top - from) / (full - from));
			/* Too bright here and dark there: something moved in between. Then it stays
			 * plain white, not a dark ghost of what was there later. */
			float green = fmaxf(p[1], p[Q_W]) - zero;
			float fits = ((float)(d[1] > d[Q_W] ? d[1] : d[Q_W]) - zero) * (float)ratio / fmaxf(green, 1);
			fits = fminf(1, fmaxf(0, (fits - 0.6f) / 0.3f));
			const float plain[4] = { green / (float)red, green, green, green / (float)blue };
			for (int c = 0; c < 4; c++) {
				size_t o = (c & 1) + (size_t)(c >> 1) * Q_W;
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
	for (int y = 0; y < Q_H; y += 4) {
		for (int x = 1; x < Q_W; x += 4) {
			int i = (int)((f[(size_t)y * Q_W + x] / 4 - Q_BLACK) / 959 * 64);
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

static cairo_surface_t *quad_capture(void) {
	size_t n = (size_t)Q_W * Q_H;
	uint16_t *ref = malloc(n * 2), *f = malloc(n * 2), *tmp = malloc(n * 2);
	float *sum = malloc(n * sizeof(float)), *weight = malloc(n * sizeof(float));
	cairo_surface_t *sf = NULL;
	int frames = 1, wait = (int)(quad.lines * Q_LINE * 1000 * 2) + 200;
	if (!ref || !f || !tmp || !sum || !weight || !quad_gl() || !quad_take(ref, wait)) {
		goto out;
	}
	for (size_t i = 0; i < n; i++) {
		sum[i] = ref[i];
		weight[i] = 1;
	}
	int want = quad.lines > 12000 ? 2 : Q_MERGE;
	while (frames < want && quad_take(f, wait)) {
		quad_merge(ref, f, sum, weight, quad.again);
		frames++;
	}
	size_t clipped = 0;
	for (size_t i = 0; i < n; i++) {
		sum[i] /= weight[i];
		clipped += sum[i] > 3700;
	}
	float range = 1;
	int lines = quad.lines, less = (int)fmax(24, lines * quad.again / Q_SHORT);
	double again = quad.again, ratio = lines * again / less;
	if (clipped > n / 500 && ratio > 1.5) {
		quad_expose(less, 1);
		bool ok = true;
		for (int i = 0; ok && i < 4; i++) {	/* the change takes three frames */
			ok = quad_take(f, wait);
		}
		for (int i = 0; ok && i < 2; i++) {	/* its noise grows by the ratio: three of them */
			ok = quad_take(tmp, wait);
			for (size_t j = 0; ok && j < n; j++) {
				f[j] = (uint16_t)(f[j] + tmp[j]);
			}
		}
		for (size_t j = 0; j < n; j++) {
			f[j] /= 3;
		}
		quad_expose(lines, again);
		if (ok && quad_bright(sum, ref, f, tmp, ratio)) {
			range = (float)ratio;
		}
	}
	/* 16 bits hold the range: sixteenths of the sensor's steps, or what fits */
	float scale = fminf(16, 60000 / (1023 * range));
	for (size_t i = 0; i < n; i++) {
		f[i] = (uint16_t)fminf(65535, sum[i] / 4 * scale + 0.5f);
	}
	sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, Q_H, Q_W);
	struct quad_held h = quad_hold();
	quad_develop(f, scale, range, fmin(range, quad_peak(sum)));
	if (!quad_read(sf, frames)) {
		cairo_surface_destroy(sf);
		sf = NULL;
	}
	quad.drawn = 0;
	quad_release(&h);
out:
	free(ref);
	free(f);
	free(tmp);
	free(sum);
	free(weight);
	return sf;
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
