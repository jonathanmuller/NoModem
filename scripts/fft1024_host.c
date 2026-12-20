/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Host FFT: forward, unnormalized, in place, natural order. */
#include <math.h>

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
	for (unsigned len = 2; len <= 1024; len <<= 1)
		for (unsigned i = 0; i < 1024; i += len)
			for (unsigned k = 0; k < len / 2; k++) {
				float a = -2 * M_PI * k / len, wr = cos(a), wi = sin(a);
				float *p = d + 2 * (i + k), *q = d + 2 * (i + k + len / 2);
				float xr = q[0] * wr - q[1] * wi, xi = q[0] * wi + q[1] * wr;
				q[0] = p[0] - xr, q[1] = p[1] - xi, p[0] += xr, p[1] += xi;
			}
}
