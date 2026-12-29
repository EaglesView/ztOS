// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Video: MP4 with sound, at the sensor's own pace. The GPU makes each frame NV12
 * (quad_film in quad-source.h), a thread here has x264 encode it, and GStreamer adds
 * the microphone and writes the file. Both carry times of the same monotonic clock: a
 * frame that is late or lost is a gap in time and never moves the sound.
 *
 * The processor does it because the OnePlus 6's own encoder (venus) is not to be
 * trusted yet: on kernel 7.1-rc1 its firmware crashed in an ordinary test and took
 * half of the system along until a restart. x264 at its fastest does 720p at 47
 * frames a second there on noise, the worst there is; 1080p only just 30.
 * Included by ztcamera.c.
 */
#include <x264.h>
#include <gst/gst.h>
#include <gst/app/gstappsrc.h>

#define REC_SHORT	1080
#define REC_LONG	1920
#define REC_BYTES	(REC_SHORT * REC_LONG * 3 / 2)
#define REC_SLOTS	6		/* frames waiting for the encoder: a fifth of a second */
#define REC_KBIT	16000

static struct {
	bool on, stopping, done, failed, sound;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t some;
	uint8_t *slot[REC_SLOTS];
	int64_t when[REC_SLOTS];	/* ns, CLOCK_MONOTONIC */
	unsigned in, out;		/* slots filled, and emptied */
	unsigned lost;			/* no slot was free */
	GstElement *pipe, *video, *mic;
	x264_t *x;
	int w, h;
	int64_t zero, last;		/* the pipeline's start; the last frame's time in the file, us */
	char path[384];
} rec = { .lock = PTHREAD_MUTEX_INITIALIZER, .some = PTHREAD_COND_INITIALIZER };

static bool rec_pipeline(bool sound) {
	char text[1024];
	/* The microphone is faint: 15 dB more, and a limiter for who shouts. */
	snprintf(text, sizeof(text),
		/* in pieces while it runs, so that a crash or an empty battery leaves a file */
		"mp4mux name=mux fragment-duration=1000 fragment-mode=first-moov-then-finalise ! filesink name=file sync=false async=false "
		"appsrc name=video is-live=true format=time caps=video/x-h264,stream-format=byte-stream,"
		"alignment=au,width=%d,height=%d,framerate=30/1 ! queue ! h264parse ! mux. %s",
		rec.w, rec.h, sound ? "pulsesrc name=mic provide-clock=false client-name=Camera ! "
		"audio/x-raw,rate=48000,channels=1 ! audioconvert ! volume volume=5.6 ! rglimiter ! audioconvert ! "
		"queue max-size-time=3000000000 max-size-buffers=0 max-size-bytes=0 ! fdkaacenc bitrate=128000 ! aacparse ! mux." : "");
	GError *err = NULL;
	rec.pipe = gst_parse_launch(text, &err);
	if (!rec.pipe || err) {
		fprintf(stderr, "ztcamera: video: %s\n", err ? err->message : "no pipeline");
		g_clear_error(&err);
		if (rec.pipe) {
			gst_object_unref(rec.pipe);
			rec.pipe = NULL;
		}
		return false;
	}
	GstElement *file = gst_bin_get_by_name(GST_BIN(rec.pipe), "file");
	g_object_set(file, "location", rec.path, NULL);
	gst_object_unref(file);
	rec.video = gst_bin_get_by_name(GST_BIN(rec.pipe), "video");
	rec.mic = sound ? gst_bin_get_by_name(GST_BIN(rec.pipe), "mic") : NULL;
	GstClock *clock = gst_system_clock_obtain();	/* CLOCK_MONOTONIC, as the sensor's times are */
	gst_pipeline_use_clock(GST_PIPELINE(rec.pipe), clock);
	gst_object_unref(clock);
	if (gst_element_set_state(rec.pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE &&
			gst_element_get_state(rec.pipe, NULL, NULL, 2 * GST_SECOND) != GST_STATE_CHANGE_FAILURE) {
		rec.zero = (int64_t)gst_element_get_base_time(rec.pipe);
		return true;
	}
	return false;
}

static void rec_unpipe(void) {
	if (rec.pipe) {
		gst_element_set_state(rec.pipe, GST_STATE_NULL);
		g_clear_object(&rec.video);
		g_clear_object(&rec.mic);
		gst_object_unref(rec.pipe);
		rec.pipe = NULL;
	}
}

/* what x264 gave, to the file */
static void rec_push(x264_nal_t *nal, int size, const x264_picture_t *pic) {
	if (size <= 0) {
		return;
	}
	GstBuffer *b = gst_buffer_new_allocate(NULL, (gsize)size, NULL);
	gst_buffer_fill(b, 0, nal[0].p_payload, (gsize)size);
	GST_BUFFER_PTS(b) = (GstClockTime)pic->i_pts * 1000;
	GST_BUFFER_DTS(b) = (GstClockTime)pic->i_dts * 1000;
	if (!pic->b_keyframe) {
		GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
	}
	if (gst_app_src_push_buffer(GST_APP_SRC(rec.video), b) != GST_FLOW_OK) {
		rec.failed = true;
	}
}

static void *rec_thread(void *unused) {
	(void)unused;
	x264_nal_t *nal;
	x264_picture_t in, out;
	int n;
	x264_picture_init(&in);
	in.img.i_csp = X264_CSP_NV12;
	in.img.i_plane = 2;
	in.img.i_stride[0] = in.img.i_stride[1] = rec.w;
	for (;;) {
		pthread_mutex_lock(&rec.lock);
		while (rec.in == rec.out && !rec.stopping) {
			pthread_cond_wait(&rec.some, &rec.lock);
		}
		bool more = rec.in != rec.out;
		unsigned i = rec.out % REC_SLOTS;
		pthread_mutex_unlock(&rec.lock);
		if (!more) {
			break;
		}
		int64_t at = (rec.when[i] - rec.zero) / 1000;
		if (at > rec.last) {	/* (from before the start: not in the file) */
			rec.last = at;
			in.i_pts = at;
			in.img.plane[0] = rec.slot[i];
			in.img.plane[1] = rec.slot[i] + rec.w * rec.h;
			int size = x264_encoder_encode(rec.x, &nal, &n, &in, &out);
			rec_push(nal, size, &out);
		}
		pthread_mutex_lock(&rec.lock);
		rec.out++;
		pthread_mutex_unlock(&rec.lock);
	}
	while (x264_encoder_delayed_frames(rec.x) > 0) {
		int size = x264_encoder_encode(rec.x, &nal, &n, NULL, &out);
		if (size < 0) {
			break;
		}
		rec_push(nal, size, &out);
	}
	gst_app_src_end_of_stream(GST_APP_SRC(rec.video));
	if (rec.mic) {
		gst_element_send_event(rec.mic, gst_event_new_eos());
	}
	GstBus *bus = gst_element_get_bus(rec.pipe);
	GstMessage *m = gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
	if (!m || GST_MESSAGE_TYPE(m) == GST_MESSAGE_ERROR) {
		rec.failed = true;
	}
	if (m) {
		gst_message_unref(m);
	}
	gst_object_unref(bus);
	rec_unpipe();
	x264_encoder_close(rec.x);
	rec.x = NULL;
	__atomic_store_n(&rec.done, true, __ATOMIC_RELEASE);
	return NULL;
}

/* wide: a landscape picture */
/* w, h: at most REC_LONG x REC_SHORT, multiples of four */
static bool rec_begin(const char *path, int w, int h) {
	if (rec.on || (size_t)w * h * 3 / 2 > REC_BYTES) {
		return false;
	}
	if (!gst_is_initialized()) {
		gst_init(NULL, NULL);
	}
	snprintf(rec.path, sizeof(rec.path), "%s", path);
	rec.w = w;
	rec.h = h;
	rec.stopping = rec.done = rec.failed = false;
	rec.in = rec.out = rec.lost = 0;
	rec.last = -1;
	for (int i = 0; i < REC_SLOTS; i++) {
		if (!rec.slot[i] && !(rec.slot[i] = malloc(REC_BYTES))) {
			return false;
		}
	}
	x264_param_t p;
	x264_param_default_preset(&p, "ultrafast", NULL);
	p.i_width = rec.w;
	p.i_height = rec.h;
	p.i_csp = X264_CSP_NV12;
	p.i_threads = 4;
	p.i_fps_num = 30;
	p.i_fps_den = 1;
	p.b_vfr_input = 1;		/* times are the sensor's, in microseconds */
	p.i_timebase_num = 1;
	p.i_timebase_den = 1000000;
	p.i_keyint_max = 30;
	p.rc.i_rc_method = X264_RC_ABR;
	/* fewer pixels need less, but more each */
	const int kbit = (int)(REC_KBIT * pow((double)w * h / (REC_LONG * REC_SHORT), 0.75));
	p.rc.i_bitrate = kbit;
	p.rc.i_vbv_max_bitrate = p.rc.i_vbv_buffer_size = kbit * 3 / 2;
	p.b_annexb = 1;
	p.b_repeat_headers = 1;
	p.i_log_level = X264_LOG_WARNING;
	p.vui.b_fullrange = 0;
	p.vui.i_colorprim = p.vui.i_transfer = p.vui.i_colmatrix = 1;	/* BT.709 */
	x264_param_apply_profile(&p, "high");
	rec.x = x264_encoder_open(&p);
	if (!rec.x) {
		return false;
	}
	rec.sound = rec_pipeline(true);
	if (!rec.sound) {
		rec_unpipe();
		if (!rec_pipeline(false)) {
			rec_unpipe();
			x264_encoder_close(rec.x);
			rec.x = NULL;
			return false;
		}
	}
	if (pthread_create(&rec.thread, NULL, rec_thread, NULL) != 0) {
		rec_unpipe();
		x264_encoder_close(rec.x);
		rec.x = NULL;
		return false;
	}
	rec.on = true;
	return true;
}

/* Where the next frame goes; NULL if the encoder has fallen behind. */
static uint8_t *rec_room(void) {
	pthread_mutex_lock(&rec.lock);
	bool full = rec.in - rec.out >= REC_SLOTS;
	pthread_mutex_unlock(&rec.lock);
	if (full) {
		rec.lost++;
		return NULL;
	}
	return rec.slot[rec.in % REC_SLOTS];
}

static void rec_filled(int64_t when) {
	pthread_mutex_lock(&rec.lock);
	rec.when[rec.in % REC_SLOTS] = when;
	rec.in++;
	pthread_cond_signal(&rec.some);
	pthread_mutex_unlock(&rec.lock);
}

/* No more frames: the thread writes the rest and closes the file. */
static void rec_end(void) {
	pthread_mutex_lock(&rec.lock);
	rec.stopping = true;
	pthread_cond_signal(&rec.some);
	pthread_mutex_unlock(&rec.lock);
}

/* True once, when the file is whole (or failed); wait for it if asked. */
static bool rec_over(bool wait) {
	if (!rec.on || (!wait && !__atomic_load_n(&rec.done, __ATOMIC_ACQUIRE))) {
		return false;
	}
	pthread_join(rec.thread, NULL);
	rec.on = false;
	return true;
}
