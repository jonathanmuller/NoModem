/* SPDX-License-Identifier: AGPL-3.0-or-later */
/* Cell search at 1 MS/s: PSS (pss.c), SSS (sss.c), test bursts (synth.c). Plain C, also built on the PC. */
#ifndef CELL_SEARCH_H_
#define CELL_SEARCH_H_

#include <stdbool.h>
#include <stdint.h>

#define CS_RAW_HZ 16000000.0f	/* the capture rate */
#define CS_DEC 16
#define CS_FS (CS_RAW_HZ / CS_DEC)	/* the search rate */
#define CS_PSS_LEN 67		/* the useful symbol (66.7 us) at CS_FS */

/* A PSS peak: root, normalized |correlation|^2 (0..1), useful-part start (samples at CS_FS), offset (cell - LO). */
struct pss_cand {
	float metric, cfo_hz;
	int nid2, pos;
};
/* Per root up to CS_PSS_CANDS offsets (local maxima, strongest first: the true one or one of its Zadoff-Chu aliases,
 * +-2 or 3 subcarriers and a few samples off); best: the strongest root; floor: the mean over lags of the best metric. */
#define CS_PSS_CANDS 8
struct pss_hit {
	struct pss_cand cand[3][CS_PSS_CANDS];
	float floor;
	int best;
};

/* PSS subcarrier n (0..61): offset from the carrier (Hz) and value; the decimator's response at f. */
float cs_tone_hz(int n);
void cs_pss_value(int nid2, int n, float *re, float *im);
float cs_cic(float f);

int pss_init(void);	/* 0, -1 (memory) */
/* Borrow 12,288 floats, 16-byte aligned, until pss_free(). */
int pss_init_workspace(float *storage, unsigned floats);
void pss_free(void);
/* Raw receive words (I bits 19:10, Q 9:0) from sample phase: mean removed, CIC2 / 16; complex (re, im) pairs. */
int cs_decimate_by(const uint32_t *words, int n, int d, int phase, float *out); /* CIC2 / d */
#define cs_decimate(words, n, phase, out) cs_decimate_by(words, n, CS_DEC, phase, out)
/* The best PSS metric of root nid2 at offset cfo_hz over all positions of x (1 MS/s). */
float cs_pss_peak(const float *x, int n, int nid2, float cfo_hz);
/* Every lag of n (<= 1024) samples, all roots, offsets up to +-shifts x 4.88 kHz (CS_SHIFTS_WIDE: +-53.7 kHz). */
#define CS_SHIFTS_WIDE 11
void pss_search(const float *x, int n, int shifts, struct pss_hit *hit);
/* The candidate at pos +-2 and its offset to tens of Hz (metric 0: out of the burst). */
void pss_refine(const float *x, int n, struct pss_cand *c);

/* SSS (36.211 6.11.2) for a refined PSS: the four timings (FDD/TDD x normal/extended CP), all 168 groups, both
 * halves of the frame, coherent against the PSS. metric 0..1; second: the best other hypothesis. */
enum cs_layout { CS_FDD_NORMAL, CS_FDD_EXT, CS_TDD_NORMAL, CS_TDD_EXT };
struct sss_hit {
	float metric, second;
	int nid1, sf; /* sf: 0 (the PSS is in subframe 0, TDD: 1) or 5 (6) */
	enum cs_layout layout;
};
void sss_detect(const float *x, int n, const struct pss_cand *pss, struct sss_hit *hit);

/* One root's candidates on a burst decimated at both phases (x1: 8 raw samples later): each refined, the better
 * phase's SSS; the strongest SSS wins. 2: a cell (SSS >= CS_SSS_MIN and 1.8 x the next hypothesis); 1: maybe one
 * (>= CS_SSS_WEAK and 2 x; a weak or same-frequency cell, but strong cells 100-500 kHz away fake these with a wrong
 * PCI: keep only if its MIB's CRC agrees); 0: none. */
#define CS_PSS_MIN 0.3f	/* worth an SSS (noise <= 0.26 in the probe flight) */
#define CS_SSS_MIN 0.4f	/* noise and off-raster PSS peaks <= 0.24 on the PC */
#define CS_SSS_WEAK 0.2f
struct cs_ident {
	struct pss_cand pss;
	struct sss_hit sss;
	int pci;
	bool half;
};
int cs_identify(const float *x0, int n0, const float *x1, int n1, const struct pss_cand *cands,
		struct cs_ident *out);

/* Test bursts (16 MS/s words): PSS and SSS of cell pci (frame half sf 0/5, FDD normal CP) with the PSS's useful
 * part at sample at, offset cfo_hz, amplitude amp, complex white noise of rms noise per component. */
float cs_gauss(uint32_t *seed);
void cs_synth_words(uint32_t *words, int n, int at, int pci, int sf, float cfo_hz, float amp, float noise,
		    uint32_t *seed);
#endif
