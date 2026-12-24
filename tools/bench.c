// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * bench FILE...: size and time for the pages of files, e.g. of a dump of
 * memory. Goes through 64 pages at a time, and takes the fastest of the passes
 * for each group of them, so that other work on the machine disturbs less.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/tandem.h"

#define GROUP 64
#define PASSES 25

static double now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (double)t.tv_sec * 1e6 + (double)t.tv_nsec * 1e-3;
}

int main(int argc, char **argv)
{
	static unsigned char in[GROUP][TANDEM_PAGE_SIZE], out[TANDEM_PAGE_SIZE];
	static unsigned char block[GROUP][TANDEM_BOUND];
	void *cm = aligned_alloc(64, TANDEM_COMPRESS_MEM);
	void *dm = aligned_alloc(64, TANDEM_DECOMPRESS_MEM);

	if (!cm || !dm)
		return 1;
	printf("%-28s %8s %8s %10s %10s\n", "", "pages", "bytes", "comp us", "dec us");
	for (int a = 1; a < argc; a++) {
		FILE *f = fopen(argv[a], "rb");
		double comp = 0, dec = 0, bytes = 0, pages = 0;
		size_t n, size[GROUP];

		if (!f)
			return perror(argv[a]), 1;
		while ((n = fread(in, TANDEM_PAGE_SIZE, GROUP, f))) {
			double best_c = 1e300, best_d = 1e300;

			for (int pass = 0; pass < PASSES; pass++) {
				double t0 = now(), t1, t2;

				for (size_t i = 0; i < n; i++)
					size[i] = tandem_compress(cm, in[i], block[i], TANDEM_BOUND);
				t1 = now();
				for (size_t i = 0; i < n; i++)
					if (size[i])
						tandem_decompress(dm, block[i], size[i], out);
					else
						memcpy(out, in[i], TANDEM_PAGE_SIZE);
				t2 = now();
				best_c = t1 - t0 < best_c ? t1 - t0 : best_c;
				best_d = t2 - t1 < best_d ? t2 - t1 : best_d;
			}
			for (size_t i = 0; i < n; i++) {
				if (size[i] && (tandem_decompress(dm, block[i], size[i], out) ||
						memcmp(out, in[i], TANDEM_PAGE_SIZE)))
					return printf("wrong page\n"), 1;
				bytes += size[i] ? (double)size[i] : TANDEM_PAGE_SIZE;
			}
			comp += best_c;
			dec += best_d;
			pages += (double)n;
		}
		fclose(f);
		if (pages)
			printf("%-28s %8.0f %8.1f %10.3f %10.3f\n", argv[a], pages, bytes / pages, comp / pages, dec / pages);
	}
	free(cm);
	free(dm);
	return 0;
}
