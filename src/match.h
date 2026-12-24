/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * The matcher: a page to a list of sequences and its literals. It is on its own
 * so that the table trainer counts what the compressor writes.
 */
#ifndef TANDEM_MATCH_H
#define TANDEM_MATCH_H

#include <stddef.h>

#include "format.h"

#define TD_HASH_BITS 11U
#define TD_LIT_ROOM (TD_PAGE + 64U)
/* a match at least this long is taken at once, see td_match() */
#define TD_LONG_MATCH 20U
/* so near, the last offset is not compared with others, see td_match_to() */
#define TD_NEAR 2U
/* and after so many of them in a row a better offset is looked for */
#define TD_REPEATS 6U
/* the fast loop tries up to 29 positions and loads up to 36 bytes from each */
#define TD_FAST_END (TD_PAGE - 64U)
/* no match is looked for from here on: 16 literals are copied from a position */
#define TD_LAST_END (TD_PAGE - 16U)

typedef uint8_t td_v32 __attribute__((vector_size(32), aligned(1), may_alias));

/* bit i: are bytes i of a and b the same? */
TD_INLINE uint32_t td_equal32(const uint8_t *a, const uint8_t *b)
{
	typedef char v __attribute__((vector_size(32)));

	return (uint32_t)__builtin_ia32_pmovmskb256(
		(v)(*(const td_v32 *)a == *(const td_v32 *)b));
}

/* how many bytes at a and b are the same, up to max */
TD_INLINE unsigned int td_same(const uint8_t *a, const uint8_t *b,
			       unsigned int max)
{
	unsigned int n = 0;

	while (n + 32U <= max) {
		uint32_t ne = ~td_equal32(a + n, b + n);

		if (ne)
			return n + (unsigned int)__builtin_ctz(ne);
		n += 32U;
	}
	while (n < max && a[n] == b[n])
		n++;
	return n;
}

/* so many sequences, and room for whole vectors after the last */
#define TD_SEQ_ROOM (TD_MAX_SEQS + 9U)

/* how the matcher leaves them */
struct td_seqs {
	struct {
		uint16_t ll, ml;
	} len[TD_SEQ_ROOM];
	uint32_t off[TD_SEQ_ROOM]; /* 0: the one of the last match */
};

/* returns the number of the next one */
TD_INLINE unsigned int td_seq(struct td_seqs *__restrict seqs, unsigned int n,
			      unsigned int ll, unsigned int ml,
			      unsigned int off)
{
	seqs->len[n].ll = (uint16_t)ll;
	seqs->len[n].ml = (uint16_t)ml;
	seqs->off[n] = off;
	return n + 1U;
}

/* the same for the offset last at pos, with bits of 0 past the page's end */
TD_INLINE uint32_t td_equal_last(const uint8_t *src, unsigned int pos,
				 unsigned int last)
{
	uint32_t m = 0;
	unsigned int i;

	if (pos <= TD_PAGE - 32U)
		return td_equal32(src + pos, src + pos - last);
	if (last <= TD_PAGE - 32U)
		return td_equal32(src + TD_PAGE - 32, src + TD_PAGE - 32 - last) >>
		       (pos - (TD_PAGE - 32U));
	for (i = 0; pos + i < TD_PAGE; i++)
		m |= (uint32_t)(src[pos + i] == src[pos + i - last]) << i;
	return m;
}

TD_INLINE size_t td_hash(uint64_t v)
{
	/* the low 5 bytes */
	return (v << 24) * 0x9e3779b185ebca87ULL >> (64U - TD_HASH_BITS);
}

struct td_matcher {
	unsigned int pos, anchor; /* where to go on, and the first literal */
	unsigned int last; /* the last offset */
	unsigned int n; /* sequences */
	uint8_t *lit;
};

/* a sequence that is not of one token, or that has many literals */
static TD_NOINLINE uint8_t *td_put_long(struct td_seqs *seqs, uint8_t *seq,
					unsigned int ll, unsigned int ml,
					unsigned int off, uint8_t *lit,
					const uint8_t *from)
{
	unsigned int n = (unsigned int)(seq - (uint8_t *)seqs->len) / 4U;

	memcpy(lit, from, ll);
	for (; ll > TD_LL_MAX; ll -= TD_LL_MAX)
		n = td_seq(seqs, n, TD_LL_MAX, 0, 0);
	while (ml > TD_ML_MAX) {
		/* at least 4 are left for the next one */
		unsigned int part = ml - 4U < TD_ML_MAX ? ml - 4U : TD_ML_MAX;

		n = td_seq(seqs, n, ll, part, off);
		ml -= part;
		ll = 0;
		off = 0;
	}
	n = td_seq(seqs, n, ll, ml, off);
	return (uint8_t *)&seqs->len[n];
}

/*
 * Matches from s->pos up to end. Greedy. After each match one compare of 32
 * bytes says where the last offset matches next, and how long. If that is at
 * most TD_NEAR bytes on, it is the next match, and nothing else is tried: in
 * memory pages most matches are like that, and so they take no branch that is
 * hard to predict. Before one further on, a table of the last position of each
 * hash is searched for a match, but not right before it: about every second time
 * there is one, which is hard to predict, and most are too short to be better.
 * This is also done after TD_REPEATS matches in a row without it, or a poor
 * offset could stay for a whole page, and then right before it a match of
 * TD_LONG_MATCH is taken. A match from the table grows backward into the literals
 * before it.
 *
 * There are never more than TD_MAX_SEQS: each takes 4 bytes of the page or more,
 * and the first one also a literal.
 */
TD_INLINE void td_match_to(struct td_matcher *s, unsigned int end, int fast,
			   uint16_t *__restrict table,
			   const uint8_t *__restrict src,
			   struct td_seqs *seqs)
{
	size_t pos = s->pos;
	unsigned int anchor = s->anchor;
	/* of the next sequence: one address, not a base and a number */
	uint8_t *seq = (uint8_t *)&seqs->len[s->n];
	/* where src would be the last offset further on: one step less to the
	 * next match, and each of them waits for the one before */
	uintptr_t moved = (uintptr_t)src - s->last;
	uint8_t *lit = s->lit;
	/* the last offset is not taken unseen from this sequence on */
	uint8_t *search = seq + 4U * TD_REPEATS;

	while (td_likely(pos < end)) {
		uint32_t same, run, stopped;
		size_t base = pos, stop, from, limit;
		unsigned int len, ll, off = 0, near, none = 29;
		uint64_t v;

		if (fast) {
			same = td_equal32(src + pos,
					  (const uint8_t *)(moved + pos));
		} else {
			same = td_equal_last(src, (unsigned int)pos,
					     (unsigned int)((uintptr_t)src -
							    moved));
			none = end - (unsigned int)pos < none ? end - (unsigned int)pos : none;
		}
		run = same & same >> 1;
		run &= run >> 2;
		/* none if there is not one in the positions that are seen whole */
		near = (unsigned int)__builtin_ctz(run | 1U << none);
		stop = pos + near;
		if (td_likely(near <= TD_NEAR && (fast || near != none)) &&
		    td_likely(seq < search))
			goto repeat;
		search = seq + 4U * TD_REPEATS;
		limit = stop - (near != none && near > TD_NEAR);
		/* never, but if the page is changed meanwhile */
		if (td_unlikely(pos >= limit))
			goto repeat;
		for (;;) {
			unsigned int back;
			size_t h;

			v = td_load64(src + pos);
			h = td_hash(v);
			from = table[h];
			table[h] = (uint16_t)pos;
			if (td_load32(src + from) != (uint32_t)v) {
				if (td_likely(++pos != limit))
					continue;
				if (near == none)
					goto next;
				table[td_hash(td_load64(src + stop - 1U))] =
					(uint16_t)(stop - 1U);
				goto repeat;
			}
			if (fast) {
				uint32_t eq = td_equal32(src + pos + 4U,
							 src + from + 4U);

				if (td_likely(~eq))
					len = 4U + (unsigned int)
						__builtin_ctz(~eq);
				else
					len = 36U + td_same(src + pos + 36U,
							    src + from + 36U,
							    TD_PAGE - (unsigned int)pos - 36U);
				if (pos + 1U == stop && near != none &&
				    len < TD_LONG_MATCH)
					goto repeat;
				same = eq;
				base = pos + 4U;
				stopped = ~eq & (eq + 1U);
				run = eq & eq >> 1;
				run &= run >> 2;
			} else {
				len = 4U + td_same(src + pos + 4U,
						   src + from + 4U,
						   TD_PAGE - (unsigned int)pos - 4U);
				if (pos + 1U == stop && near != none &&
				    len < TD_LONG_MATCH)
					goto repeat;
			}
			back = 0;
			off = (unsigned int)(pos - from);
			ll = (unsigned int)pos - anchor;
			if (td_likely(from >= 8U)) {
				uint64_t x = td_load64(src + pos - 8U) ^
					     td_load64(src + from - 8U);

				back = x ? (unsigned int)__builtin_clzll(x) >> 3 :
					   8U;
				back = back < ll ? back : ll;
			}
			pos += len;
			ll -= back;
			len += back;
			moved = (uintptr_t)src - off;
			goto put;
		}
repeat:
		/*
		 * The lowest bit of run is where the match starts. To add it
		 * to same carries to where the match ends. This does not wait
		 * for near, and the next match waits for this.
		 */
		ll = (unsigned int)stop - anchor;
		stopped = (same + (run & -run)) & ~same;
		if (td_likely(stopped)) {
			pos = base + (unsigned int)__builtin_ctz(stopped);
		} else {
			pos = base + 32U;
			pos += td_same(src + pos, (const uint8_t *)(moved + pos),
				       TD_PAGE - (unsigned int)pos);
		}
		len = (unsigned int)(pos - stop);
put:
		if (td_likely(ll <= (fast ? 32U : 16U) && len <= TD_ML_MAX)) {
			memcpy(lit, src + anchor, fast ? 32U : 16U);
			uint32_t both = ll | len << 16;

			memcpy(seq, &both, 4);
			memcpy(seq + offsetof(struct td_seqs, off), &off, 4);
			seq += 4;
		} else {
			seq = td_put_long(seqs, seq, ll, len, off, lit,
					  src + anchor);
		}
		lit += ll;
		anchor = (unsigned int)pos;
		if (td_unlikely(pos >= end))
			break;
		table[td_hash(td_load64(src + pos - 2U))] = (uint16_t)(pos - 2U);
		if (fast) {
			/*
			 * One more in the bytes that were compared? Then the next
			 * match does not have to wait for a load.
			 */
			run &= -stopped;
			if ((run & ((stopped << 3) - stopped)) &&
			    td_likely(seq < search)) {
				stop = base + (unsigned int)__builtin_ctz(run);
				off = 0;
				goto repeat;
			}
		}
next:;
	}
	s->pos = (unsigned int)pos;
	s->anchor = anchor;
	s->last = (unsigned int)((uintptr_t)src - moved);
	s->n = (unsigned int)(seq - (uint8_t *)seqs->len) / 4U;
	s->lit = lit;
}

/* most of the page; on its own, as then the loop has all of the registers */
static TD_NOINLINE void td_match_fast(struct td_matcher *s,
				      uint16_t *__restrict table,
				      const uint8_t *__restrict src,
				      struct td_seqs *__restrict seqs)
{
	td_match_to(s, TD_FAST_END, 1, table, src, seqs);
}

/*
 * A page to sequences and the literals of all of them, and then the ones after
 * the last sequence, *n_lits together. Returns the number of sequences.
 */
TD_INLINE unsigned int td_match(uint16_t *__restrict table,
				const uint8_t *__restrict src,
				struct td_seqs *__restrict seqs,
				uint8_t *__restrict lits, unsigned int *n_lits)
{
	struct td_matcher s = { 1, 0, 1, 0, lits };

	memset(table, 0, sizeof(*table) << TD_HASH_BITS);
	td_match_fast(&s, table, src, seqs);
	td_match_to(&s, TD_LAST_END, 0, table, src, seqs);
	memcpy(s.lit, src + s.anchor, TD_PAGE - s.anchor);
	*n_lits = (unsigned int)(s.lit - lits) + TD_PAGE - s.anchor;
	return s.n;
}

TD_INLINE int td_any(td_v32 v)
{
	typedef long long v4 __attribute__((vector_size(32)));

	return !__builtin_ia32_ptestz256((v4)v, (v4)v);
}

/* 4 words at so many places are looked at, to choose the stride */
#define SAMPLES 8U
#define SAMPLE_STEP (61U * 8U)

/*
 * Text has no bytes of 0, and most of the words in tables do. So no time is
 * lost for text: the first bytes are needed at once anyway.
 */
TD_INLINE int may_have_tables(const uint8_t *page)
{
	const td_v32 *p = (const td_v32 *)page;

	return td_any((td_v32)(p[0] == 0) | (td_v32)(p[1] == 0) |
		      (td_v32)(p[2] == 0) | (td_v32)(p[3] == 0));
}

/*
 * Pages with tables of numbers or addresses that grow by the same amount have
 * few matches, but the differences of their words have many. Returns how many
 * words before is best to take away, or 0 for none. A sampled word speaks for a
 * stride with 5 if its difference is the one of the word before it, too, and is
 * not 0: then it is for free only there. It speaks against it with 2 if the two
 * are not the same. That is, 7, 2 and 0, less 2 for all of them.
 */
static TD_NOINLINE unsigned int choose_stride(const uint8_t *page)
{
	const uint8_t *from = page + 16U * TD_MAX_STRIDE;
	unsigned int best = 4U * SAMPLES * 2U + 10U, stride = 0, s, i;

	/* the samples are in no order that a CPU would see */
	for (i = 0; i < TD_PAGE; i += 64U)
		__builtin_prefetch(page + i);
	for (s = 1; s <= TD_MAX_STRIDE; s++) {
		td_words sum = { 0 };
		unsigned int votes;

#pragma GCC unroll 8
		for (i = 0; i < SAMPLES; i++) {
			const uint8_t *p = from + i * SAMPLE_STEP;
			td_words a = *(const td_words *)p;
			td_words b = *(const td_words *)(p - 8U * s);
			td_words c = *(const td_words *)(p - 16U * s);
			td_words d = a - b;

			sum += (td_words)(d == b - c) &
			       (7U ^ ((td_words)(a == b) & 5U));
		}
		votes = (unsigned int)(sum[0] + sum[1] + sum[2] + sum[3]);
		if (votes > best) {
			best = votes;
			stride = s;
		}
	}
	return stride;
}

/* the page of differences to out, and its stride, or 0 if there is none */
TD_INLINE unsigned int td_differences(const uint8_t *src, uint8_t *out)
{
	unsigned int stride, i;

	if (!may_have_tables(src))
		return 0;
	stride = choose_stride(src);
	if (!stride)
		return 0;
	memcpy(out, src, 8U * TD_MAX_STRIDE);
	for (i = stride; i < TD_MAX_STRIDE; i++)
		td_store64(out + 8U * i,
			   td_load64(src + 8U * i) -
				   td_load64(src + 8U * (i - stride)));
	for (i = 8U * TD_MAX_STRIDE; i < TD_PAGE; i += 32U)
		*(td_words *)(out + i) =
			*(const td_words *)(src + i) -
			*(const td_words *)(src + i - 8U * stride);
	return stride;
}

#endif
