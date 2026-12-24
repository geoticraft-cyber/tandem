// SPDX-License-Identifier: GPL-2.0-only OR MIT
/*
 * The decompressor, in steps that each do one thing for the whole page: the
 * literals into the scratch memory, the sequences from their streams, their
 * lengths and offsets from that, and then the copies.
 */
#include "format.h"
#include "tandem.h"

/* literals decoded past the last one, and read by copies of 16 bytes */
#define LIT_PAD 64U
_Static_assert(TD_PAGE + LIT_PAD <= TANDEM_DECOMPRESS_MEM, "it fits");

/* codes of a stream between two loads of 56 bits */
#define ROUND (56U / TD_LIT_BITS)

/* the low n bits of v, n below 64 */
TD_INLINE uint64_t low_bits(uint64_t v, unsigned int n)
{
	return v & (((uint64_t)1 << (n & 63U)) - 1U);
}

/*
 * The 56 next bits of a stream that is at bit pos: from the byte at p, or for a
 * backward one, from the bytes before p. The top bit is a mark: the number of
 * zeros above it is later the number of bits that were taken.
 */
#define TOP_BIT ((uint64_t)1 << 63)

TD_INLINE uint64_t next_bits(const uint8_t *p, size_t pos, int backward)
{
	uint64_t v = backward ?
			     __builtin_bswap64(td_load64(p - 8 - (pos >> 3))) :
			     td_load64(p + (pos >> 3));

	return v >> (pos & 7U) | TOP_BIT;
}

TD_INLINE unsigned int taken(uint64_t bits)
{
	return (unsigned int)__builtin_clzll(bits);
}

/*
 * Decodes n literals from the 8 streams of the 4 pairs, which go from start[k]
 * to start[k + 1] in src. All in one loop: every stream waits for a table load
 * with each literal, and the others fill the time. Whole rounds are decoded, up
 * to 39 bytes more than n. Returns whether the block was long enough.
 *
 * A round takes at most ROUND * TD_LIT_BITS bits of a stream, so for the first
 * rounds, mostly for all of them, it is known that no stream can get too far.
 */
static TD_NOINLINE int get_streams(const uint8_t *restrict src, size_t size,
			  uint8_t *restrict out, unsigned int n,
			  const uint16_t *restrict dec, const size_t *start)
{
	/* the least that a stream can go on, for the first or the last one */
	size_t room = start[1] < size - start[3] ? start[1] : size - start[3];
	unsigned int sure = room < 8U ? 0U : (unsigned int)
		((room - 8U) * 8U / (ROUND * TD_LIT_BITS) + 1U);
	/* a stream's next bit in src, and a backward one's from the end */
	size_t p0 = start[0] * 8U, p2 = start[1] * 8U, p4 = start[2] * 8U;
	size_t p6 = start[3] * 8U, p1 = 0, p3 = 0, p5 = 0, p7 = 0;
	const uint8_t *e1 = src + start[1], *e3 = src + start[2];
	const uint8_t *e5 = src + start[3], *e7 = src + start[4];
	size_t last = (size - 8U) * 8U + 7U;
	uint8_t *stop = out + n;

	do {
		uint64_t a0, a1, a2, a3, a4, a5, a6, a7;
		uint32_t e;
		unsigned int i;

		if (sure) {
			sure--;
		} else if (td_unlikely(p0 > last || p2 > last || p4 > last ||
				p6 > last ||
				(p1 >> 3) + 8U > start[1] ||
				(p3 >> 3) + 8U > start[2] ||
				(p5 >> 3) + 8U > start[3] ||
				(p7 >> 3) + 8U > start[4]))
			return 0;
		a0 = next_bits(src, p0, 0);
		a1 = next_bits(e1, p1, 1);
		a2 = next_bits(src, p2, 0);
		a3 = next_bits(e3, p3, 1);
		a4 = next_bits(src, p4, 0);
		a5 = next_bits(e5, p5, 1);
		a6 = next_bits(src, p6, 0);
		a7 = next_bits(e7, p7, 1);
#define GET(k)                                              \
	do {                                                \
		e = dec[a##k & ((1U << TD_LIT_BITS) - 1U)]; \
		a##k >>= e & 63U;                           \
		out[k] = (uint8_t)(e >> 8);                 \
	} while (0)
#pragma GCC unroll 5
		for (i = 0; i < ROUND; i++) {
			GET(0);
			GET(1);
			GET(2);
			GET(3);
			GET(4);
			GET(5);
			GET(6);
			GET(7);
			out += TD_LIT_STREAMS;
		}
#undef GET
		p0 += taken(a0);
		p1 += taken(a1);
		p2 += taken(a2);
		p3 += taken(a3);
		p4 += taken(a4);
		p5 += taken(a5);
		p6 += taken(a6);
		p7 += taken(a7);
	} while (out < stop);
	return 1;
}

/*
 * A stream of sequences: bits not taken yet and how many of them are counted,
 * and where to load from next. p does not wait for the bits taken since the
 * last load, so the load is done by the time its bits are needed.
 */
struct stream {
	uint64_t bits;
	uint64_t n;
	const uint8_t *p;
};

/* makes n 56 or more, in its low 6 bits; the 8 bytes from p, or before it, are in the block */
TD_INLINE void refill(struct stream *s, int backward)
{
	uint64_t v = backward ? __builtin_bswap64(td_load64(s->p - 8)) :
				td_load64(s->p);

	s->bits |= v << (s->n & 63U);
	if (backward)
		s->p -= (s->n ^ 63U) >> 3 & 7U;
	else
		s->p += (s->n ^ 63U) >> 3 & 7U;
	s->n |= 56U;
}

/* can it be refilled? limit is the last p, or for a backward stream the first */
TD_INLINE int is_short(const struct stream *s, const uint8_t *limit,
		       int backward)
{
	return backward ? s->p < limit : s->p > limit;
}

/* sequences go through all steps in parts of so many, few pages have more */
#define PART 256U

/*
 * The work of the decompressor: the literals, and for each sequence its entry
 * of the token table and its bits, which become lengths and offset in place.
 */
struct work {
	uint8_t none[32]; /* any bytes, see copy_short() */
	uint32_t entry[PART + 8U]; /* then ll | ml << 16 */
	uint32_t bits[PART + 8U]; /* then the offset */
	uint8_t lits[TD_PAGE + LIT_PAD];
};
_Static_assert(sizeof(struct work) <= TANDEM_DECOMPRESS_MEM, "it fits");

/* a sequence of more than TD_FAST_BITS bits, or with the escape. s is refilled
 * after it. Returns whether the block was long enough. */
static TD_NOINLINE int get_long(struct stream *s, const uint8_t *limit,
				uint32_t e, uint32_t *entry, uint32_t *bits,
				int backward)
{
	unsigned int token = e >> 10, n = e >> 6 & 15U;

	if (is_short(s, limit, backward))
		return 0;
	refill(s, backward);
	s->bits >>= n;
	s->n -= n;
	if (token == TD_TOKENS) {
		token = (unsigned int)low_bits(s->bits, TD_TOKEN_RAW_BITS);
		s->bits >>= TD_TOKEN_RAW_BITS;
		s->n -= TD_TOKEN_RAW_BITS;
		/* there are fewer than it can say */
		token = token < TD_TOKENS ? token : 0U;
	}
	/* 56 less 22 bits are left, and its raw ones are at most 25 */
	*entry = td_entry(token, 0);
	*bits = (uint32_t)s->bits;
	n = *entry & 63U;
	s->bits >>= n;
	s->n -= n;
	if (is_short(s, limit, backward))
		return 0;
	refill(s, backward);
	return 1;
}

/* one sequence from stream s to number k; e is not changed if it fails */
TD_INLINE int get_one(uint32_t *restrict entry, uint32_t *restrict bits,
		      unsigned int k, struct stream *s, const uint8_t *limit,
		      const uint32_t *restrict dec, int backward)
{
	uint32_t e = dec[s->bits & ((1U << TD_TOKEN_BITS) - 1U)];
	struct stream t;

	if (td_likely(e & 63U)) {
		entry[k] = e;
		bits[k] = (uint32_t)s->bits;
		s->bits >>= e & 63U;
		s->n -= e;
		return 1;
	}
	/* a copy, for s stays in registers then */
	t = *s;
	if (!get_long(&t, limit, e, &entry[k], &bits[k], backward))
		return 0;
	*s = t;
	return 1;
}

/*
 * The entries and bits of the next n sequences, a multiple of 8 but for the
 * last ones, from the 4 streams at s. They are read in turn, for each waits for
 * a table load with each sequence.
 */
static TD_NOINLINE int get_seqs(struct work *restrict w, const uint8_t *src,
				size_t size, struct stream *restrict s,
				unsigned int n, const uint32_t *restrict dec)
{
	struct stream s0 = s[0], s1 = s[1], s2 = s[2], s3 = s[3];
	const uint8_t *last = src + size - 8, *first = src + 8;
	uint32_t *entry = w->entry, *bits = w->bits;
	unsigned int k;

	for (; n >= 8U; n -= 8U) {
		if (td_unlikely(is_short(&s0, last, 0) ||
				is_short(&s1, first, 1) ||
				is_short(&s2, last, 0) ||
				is_short(&s3, first, 1)))
			return 0;
		refill(&s0, 0);
		refill(&s1, 1);
		refill(&s2, 0);
		refill(&s3, 1);
#pragma GCC unroll 2
		for (k = 0; k < 8U; k += 4U) {
			if (!get_one(entry, bits, k, &s0, last, dec, 0) ||
			    !get_one(entry, bits, k + 1U, &s1, first, dec, 1) ||
			    !get_one(entry, bits, k + 2U, &s2, last, dec, 0) ||
			    !get_one(entry, bits, k + 3U, &s3, first, dec, 1))
				return 0;
		}
		entry += 8;
		bits += 8;
	}
	s[0] = s0;
	s[1] = s1;
	s[2] = s2;
	s[3] = s3;
	/* not one more: it may need more bytes than there are */
#define LAST(k, s, limit, backward)                                        \
	do {                                                               \
		if (n > (k)) {                                             \
			if (is_short(&s, limit, backward))                 \
				return 0;                                  \
			refill(&s, backward);                              \
			if (!get_one(entry, bits, k, &s, limit, dec,       \
				     backward))                            \
				return 0;                                  \
		}                                                          \
	} while (0)
	LAST(0U, s0, last, 0);
	LAST(1U, s1, first, 1);
	LAST(2U, s2, last, 0);
	LAST(3U, s3, first, 1);
	LAST(4U, s0, last, 0);
	LAST(5U, s1, first, 1);
	LAST(6U, s2, last, 0);
#undef LAST
	return 1;
}

/*
 * From n entries and bits to lengths and offsets, 8 at a time. *at is how much
 * of the page is done before and after them, and *used how many literals.
 * Returns whether no offset goes back past the start of the page. Those that
 * repeat one do not either then, as they are further on.
 */
TD_INLINE int unpack(struct work *w, unsigned int n, unsigned int *at,
		     unsigned int *used)
{
	td_v8 one = { 1, 1, 1, 1, 1, 1, 1, 1 }, bad = { 0 }, pos = one * *at;
	td_v8 lits = { 0 };
	unsigned int i;

	/* the last vector is filled up with sequences of nothing */
	memset(w->entry + n, 0, 32);
	memset(w->bits + n, 0, 32);
	for (i = 0; i < n; i += 8U) {
		td_v8 e, x, off, ml, ll, bit, sum;

		memcpy(&e, w->entry + i, 32);
		memcpy(&x, w->bits + i, 32);
		x >>= e >> 6 & 15U;
		bit = one << (e >> 10 & 15U);
		off = (x & (bit - 1U)) << (e >> 14 & 3U);
		x >>= e >> 10 & 15U;
		bit = one << (e >> 21 & 15U);
		ml = (e >> 16 & 31U) + (x & (bit - 1U)) + (bit & ~1U);
		x >>= e >> 21 & 15U;
		bit = one << (e >> 25 & 7U);
		ll = (e >> 28) + (x & (bit - 1U)) + (bit & ~1U);
		lits += ll;
		/* sum: the bytes of this one and the ones before it */
		sum = ll + ml;
		sum += __builtin_shuffle(sum, (td_v8){ 0 },
					 (td_v8){ 8, 0, 1, 2, 8, 4, 5, 6 });
		sum += __builtin_shuffle(sum, (td_v8){ 0 },
					 (td_v8){ 8, 8, 0, 1, 8, 8, 4, 5 });
		sum += __builtin_shuffle(sum, (td_v8){ 0 },
					 (td_v8){ 8, 8, 8, 8, 3, 3, 3, 3 });
		sum += pos;
		bad |= (td_v8)((td_v8s)off > (td_v8s)(sum - ml));
		pos = __builtin_shuffle(sum,
					(td_v8){ 7, 7, 7, 7, 7, 7, 7, 7 });
		ll |= ml << 16;
		memcpy(w->entry + i, &ll, 32);
		memcpy(w->bits + i, &off, 32);
	}
	for (i = 0; i < 8U; i++) {
		*used += lits[i];
		bad[0] |= bad[i];
	}
	*at = pos[0];
	return !bad[0];
}

/*
 * 32 bytes from m to d, which is at least 8 bytes on. In steps of 8: what a
 * match copies was often written just before, and a load is only fast then if
 * one store wrote all of it.
 */
TD_INLINE void copy32(uint8_t *d, const uint8_t *m)
{
	memcpy(d, m, 8);
	memcpy(d + 8, m + 8, 8);
	memcpy(d + 16, m + 16, 8);
	memcpy(d + 24, m + 24, 8);
}

/* p, or none if n is below min; without a branch, which would be mispredicted */
TD_INLINE const uint8_t *from(const uint8_t *p, const uint8_t *none,
			      unsigned int n, unsigned int min)
{
	__asm__("cmpl %3, %2\n\tcmovb %1, %0"
		: "+r"(p)
		: "r"(none), "r"(n), "ri"(min)
		: "cc");
	return p;
}

/*
 * A match of up to 32 bytes. The steps of 8 past its end write what later
 * sequences write over, but they do not read the page: there, the load would
 * often wait for two stores that were just done, and the next match for it.
 */
TD_INLINE void copy_short(uint8_t *d, const uint8_t *m, unsigned int ml,
			  const uint8_t *none)
{
	const uint8_t *m8 = from(m + 8, none, ml, 9);
	const uint8_t *m16 = from(m + 16, none, ml, 17);

	memcpy(d, m, 8);
	memcpy(d + 8, m8, 8);
	memcpy(d + 16, m16, 8);
	memcpy(d + 24, m16 + 8, 8);
}

/* what to add to an offset below 8 for a multiple of it that is at least 8 */
static const uint8_t more[8] = { 0, 7, 6, 6, 4, 5, 6, 7 };
/* and what repeats so many bytes, the lowest ones of a product, up to 8 */
static const uint64_t repeat[8] = {
	0, 0x0101010101010101, 0x0001000100010001, 0x0001000001000001,
	0x0000000100000001, 0x0000010000000001, 0x0001000000000001,
	0x0100000000000001,
};

typedef uint8_t copy32_t __attribute__((vector_size(32), aligned(1), may_alias));
typedef uint64_t fill64_t
	__attribute__((vector_size(32), aligned(1), may_alias));

/* the 8 bytes after d of a match with an offset below 8; reads as far */
TD_INLINE uint64_t repeated(const uint8_t *d, unsigned int off)
{
	return (td_load64(d - off) & ((1ULL << 8U * off) - 1U)) * repeat[off];
}

/*
 * A match of any length and offset. Up to 64 bytes from its start and 32 past
 * its end are written.
 */
static TD_NOINLINE void copy_match(uint8_t *d, unsigned int ml,
				   unsigned int off)
{
	const uint8_t *stop = d + ml, *m = d - off, *far;

	if (off >= 32U) {
		/* most are not longer than this */
		*(copy32_t *)d = *(const copy32_t *)m;
		*(copy32_t *)(d + 32) = *(const copy32_t *)(m + 32);
		if (td_likely(ml <= 64U))
			return;
		far = d + 3U * off;
		for (d += 64, m += 64; d < stop && d < far; d += 32, m += 32)
			*(copy32_t *)d = *(const copy32_t *)m;
	} else {
		if (off <= 8U) {
			uint64_t v = off < 8U ? repeated(d, off) : td_load64(m);

			if (!(off & (off - 1U))) {
				/* the same 8 bytes again and again */
				fill64_t fill = { v, v, v, v };

				*(fill64_t *)d = fill;
				for (d += 32; d < stop; d += 32)
					*(fill64_t *)d = fill;
				return;
			}
			td_store64(d, v);
			d += 8;
			off += more[off];
			m = d - off;
		}
		far = d + 3U * off;
		for (; d < stop && d < far; d += 32, m += 32)
			copy32(d, m);
	}
	/*
	 * What is 4 offsets before is the same. For offsets that are multiples
	 * of 8, one store wrote all of each load, and for others it is longer
	 * ago: a load of parts of two recent stores has to wait for both.
	 */
	for (m = d - 4U * (size_t)off; d < stop; d += 32, m += 32)
		*(copy32_t *)d = *(const copy32_t *)m;
}

/* the same, but nothing past the end of the match is written: it may be the end
 * of the page */
static TD_NOINLINE void copy_exact(uint8_t *d, unsigned int ml,
				   unsigned int off)
{
	if (ml >= 64U) {
		copy_match(d, ml - 40U, off);
		d += ml - 40U;
		ml = 40;
	}
	if (off < 8U && ml >= 8U) {
		td_store64(d, repeated(d, off));
		d += 8;
		ml -= 8U;
		off += more[off];
	}
	for (; ml >= 8U; ml -= 8U, d += 8)
		td_store64(d, td_load64(d - off));
	for (; ml; ml--, d++)
		*d = d[-(long)off];
}

/* a sequence that ends up to here can write 32 bytes past its end */
#define SAFE (TD_PAGE - 32U)

/* where the copies are: the page, the literals, and the last offset */
struct copy {
	uint8_t *op;
	const uint8_t *lit;
	unsigned int last;
};

/* n sequences, up to at in the page, which are known to be valid */
TD_INLINE void copy_seqs(struct work *restrict w, struct copy *c,
			 const uint8_t *end, unsigned int n, unsigned int at)
{
	const uint8_t *lit = c->lit;
	unsigned int last = c->last, n_fast, i;
	uint8_t *op = c->op;

	/* the last sequences, which end where the fast copies do not fit */
	for (i = n; i && at > SAFE; i--)
		at -= (w->entry[i - 1U] & 0xffffU) + (w->entry[i - 1U] >> 16);
	n_fast = i;

	for (i = 0; i < n_fast; i++) {
		uint32_t len = w->entry[i], off = w->bits[i];
		unsigned int ll = len & 0xffffU, ml = len >> 16;
		uint8_t *d = op + ll;

		last = off ? off : last;
		memcpy(op, lit, 32);
		op = d + ml;
		/* 32 literals or bytes of match, or more */
		if (td_unlikely(len & 0xffe0ffe0U || last < 8U)) {
			if (td_likely((size_t)(end - d) >= 64U)) {
				/* there are never more than 64 */
				memcpy(d - ll + 32, lit + 32, 32);
				copy_match(d, ml, last);
			} else {
				memcpy(d - ll, lit, ll);
				copy_exact(d, ml, last);
			}
		} else {
			copy_short(d, d - last, ml, w->none);
		}
		lit += ll;
	}
	for (; i < n; i++) {
		uint32_t len = w->entry[i], off = w->bits[i];
		unsigned int ll = len & 0xffffU, ml = len >> 16;

		last = off ? off : last;
		memcpy(op, lit, ll);
		copy_exact(op + ll, ml, last);
		lit += ll;
		op += ll + ml;
	}
	c->op = op;
	c->lit = lit;
	c->last = last;
}

/* one of the sizes, see format.h; returns whether there can be one at *at */
TD_INLINE int get_number(const uint8_t *src, size_t size, size_t *at, long *v)
{
	if (*at + 3U > size)
		return 0;
	*v = (int8_t)src[*at];
	*at += 1U;
	if (td_unlikely(*v == -128)) {
		*v = (int16_t)(src[*at] | src[*at + 1U] << 8);
		*at += 2U;
	}
	return 1;
}

/* a page of differences to the page */
static TD_NOINLINE void add_up(uint8_t *page, unsigned int stride)
{
	typedef uint64_t v2 __attribute__((vector_size(16), aligned(1), may_alias));
	uint8_t *p = page, *end = page + TD_PAGE;

	/* what a load would have to wait for is kept, where it is easy */
	if (stride == 1U) {
		uint64_t a = 0;

		for (; p < end; p += 8)
			td_store64(p, a += td_load64(p));
	} else if (stride == 2U) {
		v2 a = { 0 };

		for (; p < end; p += 16)
			*(v2 *)p = a += *(v2 *)p;
	} else if (stride == 3U) {
		uint64_t a = 0, b = 0, c = 0;

		for (; p < end - 16; p += 24) {
			td_store64(p, a += td_load64(p));
			td_store64(p + 8, b += td_load64(p + 8));
			td_store64(p + 16, c += td_load64(p + 16));
		}
		td_store64(p, a + td_load64(p));
		td_store64(p + 8, b + td_load64(p + 8));
	} else if (stride == 4U) {
		td_words a = { 0 };

		for (; p < end; p += 32)
			*(td_words *)p = a += *(td_words *)p;
	} else if (stride == 8U) {
		td_words a = { 0 }, b = { 0 };

		for (; p < end; p += 64) {
			*(td_words *)p = a += *(td_words *)p;
			*(td_words *)(p + 32) = b += *(td_words *)(p + 32);
		}
	} else {
		for (p += 8U * stride; p < end; p += 8)
			td_store64(p, td_load64(p) + td_load64(p - 8U * stride));
	}
}

static int decompress_page(struct work *w, const uint8_t *src, size_t size,
			   uint8_t *page)
{
	const uint8_t *end = page + TD_PAGE;
	struct copy c = { page, w->lits, 1 };
	unsigned int n_lits, n_seqs, set, i, at = 0, used = 0, large = 0;
	long lit_size, seqs_size, diff[TD_PAIRS], pair;
	struct stream s[TD_SEQ_STREAMS];
	const uint32_t *dec;
	size_t first = 4, start[TD_PAIRS + 1U];
	uint32_t h;

	/* the least is the header, a size, and the 15 bytes after them */
	if (size < 20U || size > TD_PAGE)
		return -1;
	/* the sizes need it, and nothing can start before them */
	__builtin_prefetch(td_tables.lit_mean);
	for (i = 0; i < size; i += 64U)
		__builtin_prefetch(src + i);
	h = td_load32(src);
	n_lits = h & 4095U;
	n_seqs = h >> 12 & 1023U;
	set = h >> 27;
	dec = td_tables.token_dec[h >> 22 & 31U];
	/* most of it will be used, and is here once the literals are decoded */
	for (i = 0; i < 1U << TD_TOKEN_BITS; i += 64U / sizeof(*dec))
		__builtin_prefetch(dec + i);
	if (set != TD_LIT_RAW)
		for (i = 0; i < 1U << TD_LIT_BITS; i += 32U)
			__builtin_prefetch(td_tables.lit_dec[set] + i);

	lit_size = (long)n_lits;
	if (set != TD_LIT_RAW) {
		large = src[first] == TD_LARGE;
		first += large;
		if (!get_number(src, size, &first, &lit_size))
			return -1;
		lit_size += (long)td_expected(n_lits, set);
	}
	if (set != TD_LIT_RAW && !large) {
		for (i = 0; i < TD_PAIRS; i++)
			diff[i] = (long)(src[first + i / 2U] >> i % 2U * 4U &
					 15U) - 8;
		first += 2U;
	} else {
		for (i = 0; i < (set != TD_LIT_RAW ? TD_PAIRS : 1U); i++)
			if (!get_number(src, size, &first, &diff[i]))
				return -1;
	}
	seqs_size = (long)size - (long)first - lit_size;
	if (lit_size < 0 || seqs_size < 0)
		return -1;
	start[0] = size - (size_t)lit_size;
	if (set != TD_LIT_RAW) {
		for (i = 1; i < TD_PAIRS; i++) {
			pair = lit_size / 4 + diff[i];
			if (pair < 0 || (size_t)pair > size - start[i - 1U])
				return -1;
			start[i] = start[i - 1U] + (size_t)pair;
		}
		start[TD_PAIRS] = size;
		if (!n_lits || !get_streams(src, size, w->lits, n_lits,
					    td_tables.lit_dec[set], start))
			return -1;
	} else {
		memcpy(w->lits, src + start[0], n_lits);
	}
	pair = seqs_size / 2 + diff[0];
	if (!n_seqs || pair < 0 || pair > seqs_size)
		return -1;
	s[0] = (struct stream){ 0, 0, src + first };
	s[1] = s[2] = (struct stream){ 0, 0, src + first + pair };
	s[3] = (struct stream){ 0, 0, src + start[0] };
	for (i = 0; i < n_seqs; i += PART) {
		unsigned int n = n_seqs - i < PART ? n_seqs - i : PART;

		if (!get_seqs(w, src, size, s, n, dec) ||
		    !unpack(w, n, &at, &used) || at > TD_PAGE || used > n_lits)
			return -1;
		/* or the first could repeat the offset of 1 */
		if (!i && !(w->entry[0] & 0xffffU))
			return -1;
		copy_seqs(w, &c, end, n, at);
	}
	/* the rest of the literals is the end of the page */
	if (at + n_lits - used != TD_PAGE)
		return -1;
	memcpy(c.op, c.lit, TD_PAGE - at);
	return 0;
}

int tandem_decompress(void *mem, const void *block, size_t size, void *page)
{
	const uint8_t *src = block;
	unsigned int stride;

	if (size < 4U || td_load32(src) << 10 >> 22)
		return decompress_page(mem, src, size, page);
	stride = src[0];
	if (!stride || stride > TD_MAX_STRIDE || src[1] || src[2] ||
	    decompress_page(mem, src + TD_DIFF_HEAD, size - TD_DIFF_HEAD, page))
		return -1;
	add_up(page, stride);
	return 0;
}
