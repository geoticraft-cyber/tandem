// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * fuzz SEED SECONDS [FILE...]: decompresses damaged blocks, of pages of the
 * files or of pages that it makes, in buffers of exact size. Each twice, with
 * other bytes in the memory before: none of them may get into a page. Build it
 * with -fsanitize=address,undefined.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/tandem.h"
#include "pages.h"

int main(int argc, char **argv)
{
	static unsigned char page[TANDEM_PAGE_SIZE], block[TANDEM_BOUND + 64], other[TANDEM_BOUND + 64];
	void *cm = aligned_alloc(64, TANDEM_COMPRESS_MEM);
	void *dm = aligned_alloc(64, TANDEM_DECOMPRESS_MEM);
	unsigned long valid = 0, invalid = 0;
	size_t other_size = 0;
	uint64_t seed;
	time_t end;

	if (!cm || !dm)
		return 1;
	if (argc < 3)
		return 2;
	seed = strtoull(argv[1], NULL, 10) * 0x9e3779b97f4a7c15ULL + 1;
	end = time(NULL) + atoi(argv[2]);
	while (time(NULL) < end) {
		size_t n;

		rnd_state = seed;
		if (argc > 3) {
			FILE *f = fopen(argv[3 + rnd((uint32_t)argc - 3)], "rb");
			long pages;

			if (!f)
				return perror("open"), 1;
			fseek(f, 0, SEEK_END);
			pages = ftell(f) / TANDEM_PAGE_SIZE;
			if (!pages)
				return 1;
			fseek(f, (long)rnd((uint32_t)pages) * TANDEM_PAGE_SIZE, SEEK_SET);
			if (fread(page, sizeof(page), 1, f) != 1)
				return 1;
			fclose(f);
		} else {
			make_page(page, rnd(1U << 30));
		}
		/* the next pages do not depend on the damage to this one */
		seed = seed * 0xd1342543de82ef95ULL + 1;
		n = tandem_compress(cm, page, block, TANDEM_BOUND);
		if (!n)
			continue;
		for (int k = 0; k < 400; k++) {
			unsigned char *in, *out = malloc(TANDEM_PAGE_SIZE), *again = malloc(TANDEM_PAGE_SIZE);
			size_t size = n;
			int r;

			switch (rnd(8)) {
			case 0: /* shorter */
				size = rnd((uint32_t)n + 1);
				break;
			case 1: /* longer */
				size = n + rnd(TANDEM_BOUND + 33 - (uint32_t)n);
				break;
			default:
				break;
			}
			in = malloc(size ? size : 1);
			for (size_t i = 0; i < size; i++)
				in[i] = i < n ? block[i] : (unsigned char)rnd(256);
			switch (rnd(6)) {
			case 0: /* bits */
				for (uint32_t i = 1 + rnd(8); i && size; i--)
					in[rnd((uint32_t)size)] ^= (unsigned char)(1U << rnd(8));
				break;
			case 1: /* the header and the sizes */
				for (uint32_t i = 1 + rnd(3); i && size; i--)
					in[rnd(size < 14 ? (uint32_t)size : 14)] = (unsigned char)rnd(256);
				break;
			case 2: /* noise from somewhere on */
				for (size_t i = size ? rnd((uint32_t)size) : 0; i < size; i++)
					in[i] = (unsigned char)rnd(256);
				break;
			case 3: /* the end of another block */
				for (size_t i = size ? rnd((uint32_t)size) : 0; i < size && i < other_size; i++)
					in[i] = other[i];
				break;
			case 4: /* a run of one byte */
				if (size) {
					size_t from = rnd((uint32_t)size);

					memset(in + from, rnd(2) ? 255 : 0, rnd((uint32_t)(size - from) + 1));
				}
				break;
			default: /* one bit of the header */
				if (size >= 4)
					in[rnd(4)] ^= (unsigned char)(1U << rnd(8));
				break;
			}
			memset(dm, 0x55, TANDEM_DECOMPRESS_MEM);
			memset(out, 0x55, TANDEM_PAGE_SIZE);
			r = tandem_decompress(dm, in, size, out);
			memset(dm, 0xaa, TANDEM_DECOMPRESS_MEM);
			memset(again, 0xaa, TANDEM_PAGE_SIZE);
			if (tandem_decompress(dm, in, size, again) != r || (!r && memcmp(out, again, TANDEM_PAGE_SIZE)))
				return printf("the result depends on what was in memory\n"), 1;
			if (r != 0 && r != -1)
				return printf("returned %d\n", r), 1;
			if (r)
				invalid++;
			else
				valid++;
			free(in);
			free(out);
			free(again);
		}
		memcpy(other, block, n);
		other_size = n;
	}
	printf("%lu damaged blocks rejected, %lu decompressed to a page\n", invalid, valid);
	free(cm);
	free(dm);
	return 0;
}
