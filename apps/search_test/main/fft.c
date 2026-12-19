/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <math.h>
/* Scalar radix-2 FFT adapted from scripts/cell_tables.c. Reuse twiddles across bursts. */
#ifdef LTE_REUSE_CAPTURE
#include <stdint.h>
#include <string.h>

/* ESP32C3/ESP32C6 have software float. Scale each block into 18 bits of magnitude.
 * Even a coherent sum of 1024 complex samples has two spare sign/guard
 * bits. Q24 twiddle products fit int64_t. Reuse the float buffer via
 * memcpy to avoid aliasing and another 8 KiB allocation. */
static int32_t tw[512][2];

static void transform(float *d)
{
	float peak = 0;
	for (int i = 0; i < 2048; i++) {
		float v = fabsf(d[i]);
		if (v > peak) peak = v;
	}
	if (!peak) return;
	float scale = 262144.0f / peak;
	for (int i = 0; i < 2048; i++) {
		int32_t v = (int32_t)(d[i] * scale);
		memcpy(&d[i], &v, sizeof(v));
	}
	for (unsigned len = 2; len <= 1024; len <<= 1) {
		for (unsigned k = 0; k < len / 2; k++) {
			const int32_t *w = tw[k * (1024 / len)];
			for (unsigned i = k; i < 1024; i += len) {
				float *p = d + 2 * i, *q = p + len;
				int32_t a[2], b[2];
				memcpy(a, p, sizeof(a));
				memcpy(b, q, sizeof(b));
				int64_t re = (int64_t)b[0] * w[0] - (int64_t)b[1] * w[1];
				int64_t im = (int64_t)b[0] * w[1] + (int64_t)b[1] * w[0];
				int32_t xr = (re + (1 << 23)) >> 24, xi = (im + (1 << 23)) >> 24;
				b[0] = a[0] - xr;
				b[1] = a[1] - xi;
				a[0] += xr;
				a[1] += xi;
				memcpy(p, a, sizeof(a));
				memcpy(q, b, sizeof(b));
			}
		}
	}
	float inverse = 1.0f / scale;
	for (int i = 0; i < 2048; i++) {
		int32_t v;
		memcpy(&v, &d[i], sizeof(v));
		d[i] = v * inverse;
	}
}
#else
static float tw[512][2];
#endif

void fft1024_fwd(float *d)
{
	for (unsigned i = 1, j = 0; i < 1024; i++) {
		unsigned b = 512;
		for (; j & b; b >>= 1) j ^= b;
		j |= b;
		if (i < j) {
			float t[2] = {d[2 * i], d[2 * i + 1]};
			d[2 * i] = d[2 * j], d[2 * i + 1] = d[2 * j + 1], d[2 * j] = t[0], d[2 * j + 1] = t[1];
		}
	}
#ifdef LTE_REUSE_CAPTURE
	transform(d);
#else
	for (unsigned len = 2; len <= 1024; len <<= 1)
		for (unsigned i = 0; i < 1024; i += len)
			for (unsigned k = 0; k < len / 2; k++) {
				const float *w = tw[k * (1024 / len)];
				float wr = w[0], wi = w[1];
				float *p = d + 2 * (i + k), *q = d + 2 * (i + k + len / 2);
				float xr = q[0] * wr - q[1] * wi, xi = q[0] * wi + q[1] * wr;
				q[0] = p[0] - xr, q[1] = p[1] - xi, p[0] += xr, p[1] += xi;
			}
#endif
}

void fft1024_init(void)
{
	for (int k = 0; k < 512; k++) {
		float a = -6.28318530718f * k / 1024;
#ifdef LTE_REUSE_CAPTURE
		tw[k][0] = lroundf(cosf(a) * (1 << 24));
		tw[k][1] = lroundf(sinf(a) * (1 << 24));
#else
		tw[k][0] = cosf(a);
		tw[k][1] = sinf(a);
#endif
	}
}
