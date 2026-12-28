/* SPDX-License-Identifier: MIT */
/* Automatic TX power replayed over a recorded link, through src/pwr_auto.c.
 *
 *   pwr_sim MAX MIN DISTORTS EXTRA_DB SLOPE SPARE [trace] < frames
 *
 * A frame a line: seconds, the SNR read (dB), the lower of the two gains, the
 * width (MHz), the dBm it was sent at, 1 while armed. For a power other than
 * the recorded one the received level moves dB for dB (times SLOPE, from the
 * recorded power), its thermal SNR is K less the gain (K: AR_PWR_AUTO_SPARE_GAIN's
 * sweep), and what else held the recorded SNR down (reflections, the
 * estimator, another transmitter) stays. DISTORTS 1 adds the Lite+
 * transmitter's own noise above 21 dBm, as measured at 1 m on 2026-12-27.
 * EXTRA_DB weakens the whole recording: the same flight farther out.
 * SPARE 1 turns the power-to-spare rule on, 0 leaves it off.
 * The peer changes its power five frames after a request (TTL 5 at most).
 * Simulated: no error of a frame, no MCS, no heat. Prints one line. */
#include "ar_pwr_auto.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef SPARE_ON
#define SPARE_ON(c, on) ar_pwr_auto_spare(c, (unsigned)(on))
#endif

static double lin(double db) { return pow(10, db / 10); }
static double clean(double inv) { return inv < 1e-9 ? 90 : -10 * log10(inv); }
static double tx_noise(double dbm, int distorts)   /* 1/SNR above the clean transmitter's */
{
	static const double at[7] = {24.5, 24.5, 23.7, 23.0, 21.7, 20.3, 18.0};   /* 20..26 dBm */
	if (!distorts || dbm <= 20) { return 0; }
	if (dbm > 26) { dbm = 26; }
	int i = (int)dbm - 20; double f = dbm - (int)dbm, v = i >= 6 ? at[6] : at[i] + f * (at[i + 1] - at[i]);
	return 1 / lin(v) - 1 / lin(at[0]);
}
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

int main(int argc, char **argv)
{
	if (argc < 7) { fprintf(stderr, "pwr_sim MAX MIN DISTORTS EXTRA_DB SLOPE SPARE [trace] < frames\n"); return 2; }
	const int max = atoi(argv[1]), min = atoi(argv[2]), distorts = atoi(argv[3]);
	const double extra = atof(argv[4]), slope = atof(argv[5]);
	const int trace = argc > 7, spare = atoi(argv[6]);
	struct ar_pwr_auto c; ar_pwr_auto_init(&c);
	if (ar_pwr_auto_set_range(&c, 1, (unsigned)max, (unsigned)min)) { return 2; }
	static double snrs[4000000], base[4000000];
	double t, snr, gain, sent, last = -1, mw = 0, secs = 0, dbm_sum = 0; int width, armed, power = max, pending = 0, wait = 0, was = 0;
	size_t n = 0; unsigned ups = 0, downs = 0, low = 0, low_rec = 0, at[40] = {0};
	unsigned run = 0, worst = 0;
	while (scanf("%lf %lf %lf %d %lf %d", &t, &snr, &gain, &width, &sent, &armed) == 6) {
		if (!armed) { was = 0; continue; }
		if (!was || t - last > 1) { ar_pwr_auto_reset(&c); SPARE_ON(&c, spare); power = max; ar_pwr_auto_peer(&c, (uint8_t)power); pending = 0; was = 1; last = t; }
		const double k = width == 40 ? 93.5 : width == 20 ? 95.5 : 97;
		if (snr < 1) { snr = 1; }
		double other = 1 / lin(snr) - 1 / lin(k - gain) - tx_noise(sent, distorts);
		if (other < 1 / lin(27.0)) { other = 1 / lin(27.0); }
		double g = gain + extra + slope * (sent - power); if (g < 26) { g = 26; } if (g > 95) { g = 95; }
		const double s = clean(other + 1 / lin(k - g) + tx_noise(power, distorts));
		double gr = gain + extra; if (gr > 95) { gr = 95; }
		const double r = clean(other + 1 / lin(k - gr) + tx_noise(sent, distorts));   /* at the recorded power */
		const double dt = t - last; last = t;
		mw += lin(power) * dt; dbm_sum += power * dt; secs += dt; at[power]++;
		snrs[n] = s; base[n] = r; n++;
		low += s < 17; low_rec += r < 17;
		run = s < 14 ? run + 1 : 0; if (run > worst) { worst = run; }
		if (pending && !--wait) { power = pending; pending = 0; ar_pwr_auto_peer(&c, (uint8_t)power); }
		uint8_t target, direction;
		const int code = (int)(g + 0.5);
		if (ar_pwr_auto_record(&c, (uint32_t)(t * 1000), 0, (uint16_t)(36 * lin(s) + 0.5), (uint8_t)code, (uint8_t)code, &target, &direction) && !pending) {
			const int next = ar_pwr_auto_apply((uint8_t)power, target, direction, (uint8_t)min, (uint8_t)max);
			ar_pwr_auto_sent(&c, target, direction);
			if (next) { pending = next; wait = 5; if (next > power) { ups++; } else { downs++; } if (trace) { fprintf(stderr, "%.2f %d->%d snr %.1f gain %.1f\n", t, power, next, s, g); } }
			else { ar_pwr_auto_peer(&c, (uint8_t)power); }
		}
	}
	if (!n) { puts("nothing armed"); return 1; }
	qsort(snrs, n, sizeof *snrs, cmp); qsort(base, n, sizeof *base, cmp);
	printf("%6.0f s  power mean %4.1f dBm (%3.0f mW)  SNR p1 %4.1f p5 %4.1f med %4.1f  under 17 dB %5.2f%%  longest under 14 dB %4u frames  ups %3u downs %3u  | recorded p1 %4.1f p5 %4.1f med %4.1f under 17 %5.2f%%\n",
		secs, dbm_sum / secs, mw / secs, snrs[n / 100], snrs[n / 20], snrs[n / 2], 100. * low / n, worst, ups, downs,
		base[n / 100], base[n / 20], base[n / 2], 100. * low_rec / n);
	return 0;
}
