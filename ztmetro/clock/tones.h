// SPDX-License-Identifier: GPL-2.0-or-later
/* The alarm sounds, made here from sines: one loop each, 48 kHz mono. The peak is
 * half of full scale and nothing is lower than 390 Hz, as some phones' speakers
 * have no protection of their own. */
#ifndef ZT_TONES_H
#define ZT_TONES_H

#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#define TONE_RATE 48000

struct note { double at, hz, gain, decay, bright; };	/* s, Hz, 0..1, s to a third, overtones */

static inline void tone_note(double *mix, int frames, struct note n) {
	int from = (int)(n.at * TONE_RATE), len = (int)(n.decay * 5 * TONE_RATE);
	for (int i = 0; i < len; i++) {
		double t = (double)i / TONE_RATE, w = 2 * M_PI * n.hz * t;
		double env = exp(-t / n.decay) * fmin(1, t / 0.004);
		double v = sin(w) + n.bright * (0.5 * sin(2 * w) * exp(-t / n.decay) + 0.35 * sin(3 * w) * exp(-2 * t / n.decay));
		mix[(from + i) % frames] += v * env * n.gain;	/* (its tail runs on into the loop's start) */
	}
}

/* Returns the loop (free it) and its length. */
static inline int16_t *tone_make(int tone, int *frames) {
	static const double SCALE[] = { 523.25, 587.33, 659.26, 783.99, 880.00, 1046.50 };
	double seconds = tone == 0 ? 6 : tone == 1 ? 4 : tone == 2 ? 3.2 : tone == 3 ? 2 : 1.6;
	int n = (int)(seconds * TONE_RATE);
	double *mix = calloc((size_t)n, sizeof(double));
	int16_t *out = malloc((size_t)n * sizeof(int16_t));
	if (!mix || !out) {
		free(mix);
		free(out);
		return NULL;
	}
	if (tone == 0) {		/* sunrise: slow, rising */
		static const int M[] = { 0, 2, 3, 5, 4, 3, 2, 3 };
		for (int i = 0; i < 8; i++) tone_note(mix, n, (struct note){ i * 0.75, SCALE[M[i]], 0.8, 0.7, 0.25 });
	} else if (tone == 1) {		/* bell: two strokes, partials of a bell */
		for (int i = 0; i < 2; i++) {
			double at = i * 2.0, hz = i ? 659.26 : 783.99;
			tone_note(mix, n, (struct note){ at, hz, 0.8, 0.8, 0 });
			tone_note(mix, n, (struct note){ at, hz * 2.4, 0.4, 0.45, 0 });
			tone_note(mix, n, (struct note){ at, hz * 3.0, 0.25, 0.3, 0 });
			tone_note(mix, n, (struct note){ at, hz * 4.5, 0.12, 0.15, 0 });
		}
	} else if (tone == 2) {		/* marimba: a quick figure */
		static const int M[] = { 0, 3, 5, 3, 4, 2, 3, 0 };
		for (int i = 0; i < 16; i++) {
			if (i % 8 == 7) continue;
			tone_note(mix, n, (struct note){ i * 0.2, SCALE[M[i % 8]] * (i >= 8 ? 1.122 : 1), 0.9, 0.16, 0.5 });
		}
	} else if (tone == 3) {		/* classic: four beeps and a rest */
		for (int i = 0; i < 4; i++) {
			for (int k = 0; k < TONE_RATE * 9 / 100; k++) {
				double t = (double)k / TONE_RATE, e = fmin(1, fmin(t, 0.09 - t) / 0.004);
				mix[(int)(i * 0.17 * TONE_RATE) + k] += e * (sin(2 * M_PI * 1976 * t) + 0.25 * sin(2 * M_PI * 3952 * t));
			}
		}
	} else {			/* pulse: insistent */
		for (int i = 0; i < 4; i++) {
			tone_note(mix, n, (struct note){ i * 0.2, 880, 0.8, 0.09, 0.8 });
			tone_note(mix, n, (struct note){ i * 0.2 + 0.1, 1174.66, 0.8, 0.09, 0.8 });
		}
	}
	double top = 1e-9;
	for (int i = 0; i < n; i++) top = fmax(top, fabs(mix[i]));
	for (int i = 0; i < n; i++) out[i] = (int16_t)lround(mix[i] / top * 16383);
	free(mix);
	*frames = n;
	return out;
}

#endif
