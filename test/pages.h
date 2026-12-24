/* test pages of many kinds: what a page of memory can look like, and the edges of the format */
#ifndef PAGES_H
#define PAGES_H

#include <stdint.h>
#include <string.h>

static uint64_t rnd_state = 1;

static uint32_t rnd(uint32_t n)
{
	rnd_state ^= rnd_state << 13;
	rnd_state ^= rnd_state >> 7;
	rnd_state ^= rnd_state << 17;
	return (uint32_t)(rnd_state >> 32) % n;
}

/* page number k */
static void make_page(unsigned char *p, uint32_t k)
{
	static const char words[] = "the page of memory is in use and so it has a list of names, sizes and flags; ";
	uint32_t i, n, off;

	rnd_state = (k + 1ULL) * 0x9e3779b97f4a7c15ULL;
	memset(p, 0, 4096);
	switch (k % 8) {
	case 0: /* one run after so many other bytes: all literal and match lengths */
		n = k / 8 % 4096;
		for (i = 0; i < n; i++)
			p[i] = (unsigned char)rnd(256);
		break;
	case 1: /* pointers and small numbers */
		for (i = 0; i < 4096; i += 8) {
			uint64_t v = rnd(3) ? 0x7f0000000000ULL + rnd(1U << rnd(24)) * 16ULL : rnd(100);

			memcpy(p + i, &v, 8);
		}
		break;
	case 2: /* text */
		for (i = 0; i < 4096;) {
			off = rnd(sizeof(words) - 1);
			for (n = 1 + rnd(20); n && i < 4096; n--)
				p[i++] = (unsigned char)words[off++ % (sizeof(words) - 1)];
		}
		break;
	case 3: /* few different bytes */
		n = 1 + rnd(16);
		for (i = 0; i < 4096; i++)
			p[i] = (unsigned char)rnd(n);
		break;
	case 4: /* literals and matches of any length and offset */
	case 5:
		for (i = 0; i < 4096;) {
			for (n = rnd(1U << rnd(8)); n && i < 4096; n--)
				p[i++] = (unsigned char)rnd(1U << (1 + rnd(8)));
			if (!i)
				continue;
			off = 1 + rnd(rnd(2) || i < 40 ? i : 40);
			for (n = 4 + rnd(1U << rnd(11)); n && i < 4096; n--, i++)
				p[i] = p[i - off];
		}
		break;
	case 6: /* the shortest sequences, as many as there can be */
		for (i = 0; i < 4096; i++)
			p[i] = i < 1 + k / 8 % 64 ? (unsigned char)rnd(256) : p[i - 1 - k / 8 % 64];
		for (i = 0; i < 4096; i += 4 + rnd(1 + rnd(8)))
			p[i] ^= (unsigned char)(rnd(4) ? 1 : rnd(256));
		break;
	default: /* records with changes */
		n = 8 * (1 + rnd(40));
		for (i = 0; i < 4096; i++)
			p[i] = i < n || !rnd(12) ? (unsigned char)rnd(64) : p[i - n];
		break;
	}
}

#endif
