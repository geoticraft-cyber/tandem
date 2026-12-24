// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * change SECONDS: the matcher on pages that change right before it reads them,
 * as another thread could do it, but at the worst times and always the same:
 * mostly the bytes that just ended a match become the ones that go on with it.
 * The lengths have to be those of a page all the same. Build it with
 * -fsanitize=address,undefined.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "../src/format.h"
#include "pages.h"

static unsigned char *page;
static unsigned int often;

static uint64_t load_changed(const uint8_t *p)
{
	uint64_t v;

	if (p >= page && p < page + TD_PAGE && !rnd(often)) {
		size_t at = (size_t)(p - page) + rnd(4), n = 1 + rnd(8);
		size_t off = rnd(2) ? 16 : 1 + rnd(40);

		for (; n && at < TD_PAGE; n--, at++)
			page[at] = (unsigned char)(at >= off && rnd(16) ? page[at - off] : rnd(256));
	}
	memcpy(&v, p, 8);
	return v;
}
#define td_load64(p) load_changed(p)
#include "../src/match.h"

int main(int argc, char **argv)
{
	time_t end = time(NULL) + (argc > 1 ? atoi(argv[1]) : 5);
	uint16_t *table = malloc(sizeof(*table) << TD_HASH_BITS);
	struct td_seqs *seqs = malloc(sizeof(*seqs));
	uint8_t *lits = malloc(TD_LIT_ROOM);
	unsigned long pages = 0;

	page = malloc(TD_PAGE);
	if (!table || !seqs || !lits || !page)
		return 1;
	for (; time(NULL) < end; pages++) {
		unsigned int n, i, n_lits, sum, used = 0;

		if (pages % 2) {
			make_page(page, (uint32_t)pages);
		} else { /* records of which one byte is new, and then noise */
			unsigned int stop = rnd(TD_PAGE);

			for (i = 0; i < TD_PAGE; i++)
				page[i] = (unsigned char)(i < 16 || i % 16 == 15 || i > stop ? rnd(256) : page[i - 16]);
		}
		often = 1 + rnd(60);
		n = td_match(table, page, seqs, lits, &n_lits);
		sum = n_lits;
		for (i = 0; i < n; i++) {
			sum += seqs->len[i].ml;
			used += seqs->len[i].ll;
		}
		if (n > TD_MAX_SEQS || sum != TD_PAGE || used > n_lits)
			return printf("%u sequences of %u bytes\n", n, sum), 1;
	}
	printf("%lu pages changed at the worst times\n", pages);
	free(table);
	free(seqs);
	free(lits);
	free(page);
	return 0;
}
