/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <assert.h>
#include <math.h>
#include "cell_search.h"
#include "main/search.h"

void fft1024_init(void);
void fft1024_fwd(float *data);

/* Compare every output bin to a direct DFT, including negative frequencies. */
static void check_fft(void)
{
	static float data[2048], input[2048];
	uint32_t seed = 37;
	fft1024_init();
	fft1024_fwd(data);
	for (int i = 0; i < 2048; i++) {
		assert(data[i] == 0);
		seed = 1664525u * seed + 1013904223u;
		input[i] = data[i] = (float)(seed >> 8) / 8388608.0f - 1;
	}
	fft1024_fwd(data);
	double error = 0, power = 0;
	for (int k = 0; k < 1024; k++) {
		double re = 0, im = 0;
		for (int i = 0; i < 1024; i++) {
			double a = -6.283185307179586 * k * i / 1024;
			re += input[2*i] * cos(a) - input[2*i+1] * sin(a);
			im += input[2*i] * sin(a) + input[2*i+1] * cos(a);
		}
		double dr = data[2*k] - re, di = data[2*k+1] - im;
		error += dr * dr + di * di;
		power += re * re + im * im;
	}
	assert(error < 1e-9 * power);
}

int main(void)
{
	check_fft();
	static _Alignas(16) uint32_t words[16380];
	static float phases[2][2048];
	uint32_t seed = 42;
	assert(search_snapshot(words, 12287, phases) == -2);
	assert(pss_init_workspace((float *)words, 12287) == -1);
	assert(pss_init_workspace((float *)(words + 1), 16379) == -1);
	for (int i = 0; i < 16; i++) {
		cs_synth_words(words, 16380, 3300 + 500 * i, 123 + i, (i % 2) * 5, (i % 5 - 2) * 20000, i % 4 == 3 ? 0 : 150, 40, &seed);
		assert(search_snapshot(words, 16380, phases) == (i % 4 == 3 ? -1 : 123 + i));
	}
	/* Returning borrowed storage must leave the allocating path usable. */
	assert(pss_init() == 0);
	pss_free();
}
