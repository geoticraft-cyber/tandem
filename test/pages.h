/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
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
	static const unsigned char few[37] = {
		1, 8, 9, 10, 24, 25, 41, 42, 43, 44, 45, 46, 64, 65, 66, 67, 71, 72, 73, 137, 138, 140, 141, 175, 176,
		177, 178, 181, 182, 183, 196, 197, 198, 199, 207, 208, 209
	};
	uint32_t i, n, off;

	rnd_state = (k + 1ULL) * 0x9e3779b97f4a7c15ULL;
	memset(p, 0, 4096);
	switch (k % 11) {
	case 0: /* one run after so many other bytes: all literal and match lengths */
		n = k / 10 % 4096;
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
			p[i] = i < 1 + k / 10 % 64 ? (unsigned char)rnd(256) : p[i - 1 - k / 10 % 64];
		for (i = 0; i < 4096; i += 4 + rnd(1 + rnd(8)))
			p[i] ^= (unsigned char)(rnd(4) ? 1 : rnd(256));
		break;
	case 7: /* many sequences of few bits, and then bytes that are not matched */
		off = 1 + rnd(16);
		n = 5 + rnd(6);
		for (i = 0; i < 4096; i++)
			p[i] = i < off || i > 200 + k / 10 % 512 ? (unsigned char)rnd(256) :
			       i % n ? p[i - off] : (unsigned char)(p[i - off] + 1);
		break;
	case 8: /* every other literal a 0, in one bit, and no pair of the others twice */
		n = 257 + rnd(250);
		for (i = 1, off = 0; i < n; i += 2) {
			off += 1 + i / 2 / 37;
			p[i] = few[off % 37];
		}
		if (rnd(2))
			memset(p + n, 255, 4096 - n);
		break;
	case 9: { /* tables of numbers that grow, and some that do not */
		uint64_t v[8], add[8], x;
		uint32_t s = 1 + rnd(8), odd = rnd(3) ? 0 : 1 + rnd(200);

		for (i = 0; i < s; i++) {
			v[i] = rnd(1U << rnd(31));
			v[i] <<= rnd(33);
			add[i] = rnd(4) ? rnd(1U << rnd(12)) : 0;
		}
		for (i = 0; i < 512; i++) {
			x = v[i % s] += odd && !rnd(odd) ? rnd(1U << 30) : add[i % s];
			memcpy(p + 8 * i, &x, 8);
		}
		n = rnd(4) ? 0 : rnd(4096);
		for (i = 0; i < n; i++)
			p[i] = (unsigned char)rnd(256);
		break;
	}
	default: /* records with changes */
		n = 8 * (1 + rnd(40));
		for (i = 0; i < 4096; i++)
			p[i] = i < n || !rnd(12) ? (unsigned char)rnd(64) : p[i - n];
		break;
	}
}

#endif
