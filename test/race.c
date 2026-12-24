// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * race SECONDS: compresses pages and decompresses blocks that another thread
 * writes to all the time, as can happen to memory that is swapped out while it
 * is in use. The page or the result is then wrong, but blocks are valid, and
 * nothing may be read or written outside of the buffers. Build it with -fsanitize=address,undefined.
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/tandem.h"
#include "pages.h"

static volatile int done;
static volatile size_t block_size = 1;
static unsigned char *page, *block;

static void *write_to_both(void *unused)
{
	uint64_t x = 88172645463325252ULL;

	while (!done) {
		x ^= x << 13;
		x ^= x >> 7;
		x ^= x << 17;
		((volatile unsigned char *)page)[x % TANDEM_PAGE_SIZE] = (unsigned char)(x >> 60 ? x >> 32 : 0);
		/* mostly the start, where the sizes are */
		((volatile unsigned char *)block)[(x >> 20) % (x >> 62 ? 14 : block_size)] ^= (unsigned char)(1U << (x >> 40 & 7));
	}
	return unused;
}

int main(int argc, char **argv)
{
	time_t end = time(NULL) + (argc > 1 ? atoi(argv[1]) : 5);
	void *cm = aligned_alloc(64, TANDEM_COMPRESS_MEM);
	void *dm = aligned_alloc(64, TANDEM_DECOMPRESS_MEM);
	unsigned char *out = malloc(TANDEM_PAGE_SIZE), *to = malloc(TANDEM_BOUND);
	static unsigned char made[TANDEM_PAGE_SIZE];
	unsigned long rounds = 0, valid = 0;
	pthread_t thread;

	page = malloc(TANDEM_PAGE_SIZE);
	block = malloc(TANDEM_BOUND);
	if (!cm || !dm || !out || !to || !page || !block)
		return 1;
	memset(page, 0, TANDEM_PAGE_SIZE);
	memset(block, 0, TANDEM_BOUND);
	if (pthread_create(&thread, NULL, write_to_both, NULL))
		return 1;
	for (; time(NULL) < end; rounds++) {
		size_t n;

		make_page(made, (uint32_t)rounds);
		memcpy(page, made, TANDEM_PAGE_SIZE);
		for (int i = 0; i < 20; i++)
			if ((n = tandem_compress(cm, page, to, TANDEM_BOUND)) && tandem_decompress(dm, to, n, out))
				return printf("a block that is not valid\n"), 1;
		n = tandem_compress(cm, made, to, TANDEM_BOUND);
		if (!n)
			continue;
		block_size = n;
		for (int i = 0; i < 20; i++) {
			memcpy(block, to, n);
			valid += !tandem_decompress(dm, block, n, out);
		}
	}
	done = 1;
	pthread_join(thread, NULL);
	printf("%lu pages and blocks changed meanwhile, %lu decompressed to a page\n", rounds, valid);
	free(page);
	free(block);
	free(out);
	free(to);
	free(cm);
	free(dm);
	return 0;
}
