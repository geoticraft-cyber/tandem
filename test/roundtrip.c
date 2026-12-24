// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * roundtrip [FILE...]: compresses and decompresses every page of the files, or
 * without one pages that it makes, in buffers of exact size. The hash of all
 * blocks has to be the same for every compiler and CPU.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/tandem.h"
#include "pages.h"

#define PAGES 50000 /* that it makes */

int main(int argc, char **argv)
{
	uint64_t hash = 14695981039346656037ULL;
	unsigned long pages = 0, bytes = 0, stored = 0;
	void *cm = aligned_alloc(64, TANDEM_COMPRESS_MEM);
	void *dm = aligned_alloc(64, TANDEM_DECOMPRESS_MEM);

	if (!cm || !dm)
		return 1;
	for (int a = argc > 1; a < argc; a++) {
		const char *name = a ? argv[a] : "made";
		FILE *f = a ? fopen(name, "rb") : NULL;
		static unsigned char in[TANDEM_PAGE_SIZE];

		if (a && !f)
			return perror(name), 1;
		for (long k = 0; f ? fread(in, sizeof(in), 1, f) == 1 : k < PAGES; k++) {
			unsigned char *page = malloc(4096), *b = malloc(4096);
			unsigned char *out = malloc(4096), *exact;
			size_t n;
			int r;

			if (!f)
				make_page(in, (uint32_t)k);
			memcpy(page, in, 4096);
			n = tandem_compress(cm, page, b, 4096);
			pages++;
			if (!n) {
				stored++;
				bytes += 4096;
			} else {
				exact = malloc(n);
				memcpy(exact, b, n);
				r = tandem_decompress(dm, exact, n, out);
				if (r || memcmp(out, page, 4096)) {
					unsigned i = 0;

					while (i < 4096 && out[i] == page[i])
						i++;
					printf("%s page %ld: returned %d, first difference at %u, %zu bytes, header %08x\n",
					       name, k, r, i, n, *(unsigned *)exact);
					return 1;
				}
				/* other bytes in the memory before: none may get into a block */
				memset(cm, 0xaa, TANDEM_COMPRESS_MEM);
				memset(b, 0xaa, 4096);
				if (tandem_compress(cm, page, b, 4096) != n || memcmp(b, exact, n))
					return printf("the block depends on what was in memory\n"), 1;
				memset(cm, 0x55, TANDEM_COMPRESS_MEM);
				if (tandem_compress(cm, page, exact, n) != n || (n > 1 && tandem_compress(cm, page, exact, n - 1)))
					return printf("wrong capacity\n"), 1;
				for (size_t i = 0; i < n; i++)
					hash = (hash ^ exact[i]) * 1099511628211ULL;
				bytes += n;
				free(exact);
			}
			free(page);
			free(b);
			free(out);
		}
		if (f)
			fclose(f);
	}
	printf("%lu pages, %.1f bytes per page, %lu stored, hash %016lx\n", pages, (double)bytes / pages, stored, hash);
	free(cm);
	free(dm);
	return 0;
}
