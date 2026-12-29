/* The gallery's work on pixels: what QImage has no call for, or is slow at.
 * Pictures are 32 bits a pixel, B G R A in memory (QImage's ARGB32 / RGB32). */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static inline uint8_t clip(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)(v + 0.5f); }

/* Light, contrast, colour, warmth: each -1..1, 0 leaves it. In place. */
void adjust(uint8_t *px, int w, int h, int stride, float light, float contrast, float colour, float warmth) {
	float curve[256], c = contrast >= 0 ? 1 + contrast * 1.2f : 1 + contrast * 0.8f, s = colour >= 0 ? 1 + colour * 1.5f : 1 + colour;
	for (int i = 0; i < 256; i++) {
		float v = i / 255.0f;
		/* light bends the middle, so that black stays black and white white */
		v = powf(v, powf(2.0f, -light * 1.2f));
		curve[i] = 255 * ((v - 0.5f) * c + 0.5f);
	}
	float red = 1 + warmth * 0.18f, blue = 1 - warmth * 0.18f;
	for (int y = 0; y < h; y++) {
		uint8_t *p = px + (size_t)y * stride;
		for (int x = 0; x < w; x++, p += 4) {
			float b = curve[p[0]] * blue, g = curve[p[1]], r = curve[p[2]] * red;
			float grey = 0.114f * b + 0.587f * g + 0.299f * r;
			p[0] = clip(grey + (b - grey) * s); p[1] = clip(grey + (g - grey) * s); p[2] = clip(grey + (r - grey) * s);
		}
	}
}

/* What would make it look right by itself: the ends of its tones drawn out to
 * black and white (but for the odd pixel), and its middle to the middle. */
void suggest(const uint8_t *px, int w, int h, int stride, float *light, float *contrast) {
	unsigned long n[256] = {0}, all = 0, sum = 0;
	for (int y = 0; y < h; y += 2) for (int x = 0; x < w; x += 2) {
		const uint8_t *p = px + (size_t)y * stride + 4 * x;
		n[(29 * p[0] + 150 * p[1] + 77 * p[2]) >> 8]++; all++;
	}
	int low = 0, high = 255, mid = 0;
	for (sum = 0; low < 255 && (sum += n[low]) < all / 200; low++);
	for (sum = 0; high > 0 && (sum += n[high]) < all / 200; high--);
	for (sum = 0; mid < 255 && (sum += n[mid]) < all / 2; mid++);
	float span = (high - low) / 255.0f, m = (mid + 0.5f) / 256;
	float c = span > 0.05f ? 1 / span : 1;
	*contrast = fminf(0.45f, fmaxf(0, (c - 1) / 1.2f));
	float to = 0.5f + (m - 0.5f) * 0.55f;	/* half way: a night stays a night */
	*light = fmaxf(-0.35f, fminf(0.6f, log2f(logf(m) / logf(to)) / 1.2f));
}

/* The part of the mask that is one with the point; 0 when there is nothing there.
 * box: x, y, w, h of it. */
int select_subject(const uint8_t *mask, int side, int at_x, int at_y, uint8_t *keep, int *box) {
	memset(keep, 0, (size_t)side * side);
	/* a finger covers its target: the nearest of it within reach will do */
	int best = -1, reach = side / 16;
	long near = 1L << 40;
	for (int y = at_y - reach; y <= at_y + reach; y++) for (int x = at_x - reach; x <= at_x + reach; x++) {
		if (x < 0 || y < 0 || x >= side || y >= side || mask[y * side + x] < 128) continue;
		long d = (long)(x - at_x) * (x - at_x) + (long)(y - at_y) * (y - at_y);
		if (d < near) { near = d; best = y * side + x; }
	}
	if (best < 0) return 0;
	int *stack = malloc(sizeof(int) * 4 * (size_t)side * side + 16), top = 0, count = 0;
	if (!stack) return 0;
	keep[best] = mask[best]; stack[top++] = best;
	int l = side, t = side, r = 0, b = 0;
	while (top) {
		int i = stack[--top], x = i % side, y = i / side;
		count++;
		if (x < l) l = x;
		if (x > r) r = x;
		if (y < t) t = y;
		if (y > b) b = y;
		const int to[4] = {x > 0 ? i - 1 : -1, x < side - 1 ? i + 1 : -1, y > 0 ? i - side : -1, y < side - 1 ? i + side : -1};
		for (int k = 0; k < 4; k++)
			if (to[k] >= 0 && !keep[to[k]] && mask[to[k]] >= 128) { keep[to[k]] = mask[to[k]]; stack[top++] = to[k]; }
	}
	free(stack);
	if (count < 48) return 0;
	/* its soft edge: a few steps out, never on to another thing */
	uint8_t *was = malloc((size_t)side * side);
	if (!was) return count;
	for (int step = 0; step < 4; step++) {
		memcpy(was, keep, (size_t)side * side);
		for (int y = 0; y < side; y++) for (int x = 0; x < side; x++) {
			int i = y * side + x;
			if (keep[i] || mask[i] < 6 || mask[i] >= 128) continue;
			if ((x && was[i - 1]) || (x < side - 1 && was[i + 1]) || (y && was[i - side]) || (y < side - 1 && was[i + side])) keep[i] = mask[i];
		}
	}
	free(was);
	l = l > 5 ? l - 5 : 0; t = t > 5 ? t - 5 : 0;
	r = r + 6 < side ? r + 6 : side; b = b + 6 < side ? b + 6 : side;
	box[0] = l; box[1] = t; box[2] = r - l; box[3] = b - t;
	return count;
}

/* the mean of (2r+1)^2 round each, whatever r: sums that slide */
static void blur(const float *in, float *out, float *tmp, int w, int h, int r) {
	for (int y = 0; y < h; y++) {
		const float *p = in + (size_t)y * w; float *q = tmp + (size_t)y * w, sum = 0; int n = 0;
		for (int x = 0; x < r && x < w; x++) { sum += p[x]; n++; }
		for (int x = 0; x < w; x++) {
			if (x + r < w) { sum += p[x + r]; n++; }
			if (x - r - 1 >= 0) { sum -= p[x - r - 1]; n--; }
			q[x] = sum / n;
		}
	}
	float *sum = calloc(w, sizeof(float));
	if (!sum) return;
	int n = 0;
	for (int y = 0; y < r && y < h; y++) { for (int x = 0; x < w; x++) sum[x] += tmp[(size_t)y * w + x]; n++; }
	for (int y = 0; y < h; y++) {
		if (y + r < h) { for (int x = 0; x < w; x++) sum[x] += tmp[(size_t)(y + r) * w + x]; n++; }
		if (y - r - 1 >= 0) { for (int x = 0; x < w; x++) sum[x] -= tmp[(size_t)(y - r - 1) * w + x]; n--; }
		for (int x = 0; x < w; x++) out[(size_t)y * w + x] = sum[x] / n;
	}
	free(sum);
}

/* A coarse mask (one byte a pixel, already the picture's size) drawn to the
 * picture's own edges: a guided filter (He, Sun and Tang), the picture's light as
 * the guide. Then the thin haze at either end is taken off. Returns 0 when there
 * is no memory for it: the mask is left as it was. */
int refine(const uint8_t *px, int stride, uint8_t *alpha, int alpha_stride, int w, int h, int r, float eps) {
	size_t n = (size_t)w * h;
	float *m = malloc(n * 7 * sizeof(float));
	if (!m) return 0;
	float *I = m, *p = m + n, *mI = m + 2 * n, *mp = m + 3 * n, *a = m + 4 * n, *b = m + 5 * n, *t = m + 6 * n;
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		const uint8_t *c = px + (size_t)y * stride + 4 * x; size_t i = (size_t)y * w + x;
		I[i] = (0.114f * c[0] + 0.587f * c[1] + 0.299f * c[2]) / 255; p[i] = alpha[(size_t)y * alpha_stride + x] / 255.0f;
	}
	blur(I, mI, t, w, h, r); blur(p, mp, t, w, h, r);
	for (size_t i = 0; i < n; i++) { a[i] = I[i] * p[i]; b[i] = I[i] * I[i]; }
	blur(a, a, t, w, h, r); blur(b, b, t, w, h, r);
	for (size_t i = 0; i < n; i++) {
		float k = (a[i] - mI[i] * mp[i]) / (b[i] - mI[i] * mI[i] + eps);
		a[i] = k; b[i] = mp[i] - k * mI[i];
	}
	blur(a, a, t, w, h, r); blur(b, b, t, w, h, r);
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
		size_t i = (size_t)y * w + x;
		float v = (a[i] * I[i] + b[i] - 0.18f) / 0.64f, was = p[i];
		if (was < 0.004f) v = 0;	/* it sharpens the edge; it does not find new things */
		alpha[(size_t)y * alpha_stride + x] = clip(255 * v);
	}
	free(m);
	return 1;
}

/* The colour of what was behind clings to the edge: there, the colour of the
 * nearest solid part of the subject instead. */
void unfringe(uint8_t *px, int stride, const uint8_t *alpha, int alpha_stride, int w, int h, int steps) {
	uint8_t *done = malloc((size_t)w * h), *next = malloc((size_t)w * h);
	if (!done || !next) { free(done); free(next); return; }
	for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) done[(size_t)y * w + x] = alpha[(size_t)y * alpha_stride + x] >= 250;
	for (int s = 0; s < steps; s++) {
		memcpy(next, done, (size_t)w * h);
		for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
			size_t i = (size_t)y * w + x;
			if (done[i] || !alpha[(size_t)y * alpha_stride + x]) continue;
			int sum[3] = {0}, k = 0;
			for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
				int X = x + dx, Y = y + dy;
				if (X < 0 || Y < 0 || X >= w || Y >= h || !done[(size_t)Y * w + X]) continue;
				const uint8_t *c = px + (size_t)Y * stride + 4 * X;
				sum[0] += c[0]; sum[1] += c[1]; sum[2] += c[2]; k++;
			}
			if (!k) continue;
			uint8_t *c = px + (size_t)y * stride + 4 * x;
			c[0] = sum[0] / k; c[1] = sum[1] / k; c[2] = sum[2] / k; next[i] = 1;
		}
		memcpy(done, next, (size_t)w * h);
	}
	free(done); free(next);
}

/* How like the words each picture is: rows of n numbers against one. */
void likeness(const float *rows, int count, int n, const float *words, float *to) {
	for (int i = 0; i < count; i++) {
		float sum = 0; const float *r = rows + (size_t)i * n;
		for (int k = 0; k < n; k++) sum += r[k] * words[k];
		to[i] = sum;
	}
}

/* A video's pixels come with nothing in their fourth byte; what is then drawn over
 * them would mix with that. */
void opaque(uint32_t *px, int n) {
	for (int i = 0; i < n; i++) {
		px[i] |= 0xff000000u;
	}
}
