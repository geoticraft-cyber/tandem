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
 */
static TD_NOINLINE int get_streams(const uint8_t *restrict src, size_t size,
			  uint8_t *restrict out, unsigned int n,
			  const uint16_t *restrict dec, const size_t *start)
{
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

		if (td_unlikely(p0 > last || p2 > last || p4 > last ||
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

/*
 * The work of the decompressor: the literals, and for each sequence its entry
 * of the token table and its bits, which become lengths and offset in place.
 */
struct work {
	uint8_t none[32]; /* any bytes, see copy_short() */
	uint32_t entry[TD_MAX_SEQS + 9U]; /* then ll | ml << 16 */
	uint32_t bits[TD_MAX_SEQS + 9U]; /* then the offset */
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
 * The entries and bits of n sequences, from the streams between from, mid and
 * to. The 4 streams are read in turn, for each waits for a table load with each
 * sequence.
 */
static TD_NOINLINE int get_seqs(struct work *restrict w, const uint8_t *src,
				size_t size, size_t from, size_t mid, size_t to,
				unsigned int n, const uint32_t *restrict dec)
{
	struct stream s0 = { 0, 0, src + from }, s1 = { 0, 0, src + mid };
	struct stream s2 = { 0, 0, src + mid }, s3 = { 0, 0, src + to };
	const uint8_t *last = src + size - 8, *first = src + 8;
	uint32_t *entry = w->entry, *bits = w->bits;
	unsigned int k;

	if (size < 8U)
		return 0;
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
 * From entries and bits to lengths and offsets, 8 at a time. Returns whether
 * they are valid: they fill the page together with the n_lits literals, and no
 * offset goes back past its start. Those that repeat one do not either then, as
 * they are further on. The first one has a literal, for one that repeats
 * nothing repeats an offset of 1.
 */
TD_INLINE int unpack(struct work *w, unsigned int n, unsigned int n_lits,
		     unsigned int *used)
{
	td_v8 one = { 1, 1, 1, 1, 1, 1, 1, 1 }, bad = { 0 }, pos = { 0 };
	td_v8 lits = { 0 };
	unsigned int i, n_used = 0;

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
		n_used += lits[i];
		bad[0] |= bad[i];
	}
	*used = n_used;
	return !bad[0] && n_used <= n_lits && pos[0] + n_lits - n_used == TD_PAGE &&
	       (w->entry[0] & 0xffffU);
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
#ifdef __x86_64__
	__asm__("cmpl %3, %2\n\tcmovb %1, %0"
		: "+r"(p)
		: "r"(none), "r"(n), "ri"(min)
		: "cc");
	return p;
#else
	return n < min ? none : p;
#endif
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

typedef uint8_t copy32_t __attribute__((vector_size(32), aligned(1), may_alias));
typedef uint64_t fill64_t
	__attribute__((vector_size(32), aligned(1), may_alias));

/*
 * A match of any length and offset; up to 40 bytes past it are written where
 * they are in the page.
 */
static TD_NOINLINE void copy_match(uint8_t *d, const uint8_t *end,
				   unsigned int ml, unsigned int off)
{
	const uint8_t *stop = d + ml, *m;
	unsigned int i;

	if (td_unlikely((size_t)(end - stop) < 40U)) {
		for (; d < stop; d++)
			*d = d[-(long)off];
		return;
	}
	if (off < 8U) {
		for (i = 0; i < 8U; i++)
			d[i] = d[(long)i - (long)off];
		if (!(off & (off - 1U))) {
			/* the same 8 bytes again and again */
			uint64_t v = td_load64(d);

			for (; d < stop; d += 32)
				*(fill64_t *)d = (fill64_t){ v, v, v, v };
			return;
		}
		d += 8;
		off += more[off];
	}
	m = d - off;
	if (off >= 32U) {
		for (; d < stop; d += 32, m += 32)
			*(copy32_t *)d = *(const copy32_t *)m;
		return;
	}
	for (; d < stop; d += 32, m += 32)
		copy32(d, m);
}

/* up to here in the page, 32 bytes from the start of a match fit after its end */
#define SAFE (TD_PAGE - 32U)

int tandem_decompress(void *mem, const void *block, size_t size, void *page)
{
	struct work *w = mem;
	const uint8_t *src = block, *lit = w->lits;
	uint8_t *dst = page, *op = dst, *const end = dst + TD_PAGE;
	unsigned int n_lits, n_seqs, wide, n_sizes, last = 1, i;
	unsigned int used, left, n_fast;
	const uint32_t *dec;
	size_t first, sizes[1U + TD_PAIRS], start[TD_PAIRS + 1U];
	uint32_t h;

	if (size < 4U || size > TD_PAGE)
		return -1;
	for (i = 0; i < size; i += 64U)
		__builtin_prefetch(src + i);
	h = td_load32(src);
	n_lits = h & 4095U;
	n_seqs = h >> 12 & 1023U;
	wide = h >> 22 & 1U;
	n_sizes = h >> 27 == TD_LIT_RAW ? 1U : 1U + TD_PAIRS;
	first = 4U + (n_sizes << wide);
	if (size < first)
		return -1;
	/* the sizes, and from them the start of each pair, back from the end */
	for (i = 0; i < n_sizes; i++)
		sizes[i] = wide ? src[4U + 2U * i] | (size_t)src[5U + 2U * i] << 8 :
				  src[4U + i];
	dec = td_tables.token_dec[h >> 23 & 15U];
	/* most of it will be used, and is here once the literals are decoded */
	for (i = 0; i < 1U << TD_TOKEN_BITS; i += 64U / sizeof(*dec))
		__builtin_prefetch(dec + i);
	if (n_sizes > 1U)
		for (i = 0; i < 1U << TD_LIT_BITS; i += 32U)
			__builtin_prefetch(td_tables.lit_dec[h >> 27] + i);
	if (n_sizes > 1U) {
		start[TD_PAIRS] = size;
		for (i = TD_PAIRS; i; i--) {
			if (sizes[i] > start[i] - first)
				return -1;
			start[i - 1U] = start[i] - sizes[i];
		}
		if (size < 8U || !n_lits ||
		    !get_streams(src, size, w->lits, n_lits,
				 td_tables.lit_dec[h >> 27], start))
			return -1;
	} else {
		if (n_lits > size - first)
			return -1;
		start[0] = size - n_lits;
		memcpy(w->lits, src + start[0], n_lits);
	}
	if (!n_seqs || sizes[0] > start[0] - first ||
	    !get_seqs(w, src, size, first, first + sizes[0], start[0], n_seqs,
		      dec) ||
	    !unpack(w, n_seqs, n_lits, &used))
		return -1;

	/* the last sequences, which end where the short copies do not fit */
	for (i = n_seqs, left = TD_PAGE - (n_lits - used); i && left > SAFE; i--)
		left -= (w->entry[i - 1U] & 0xffffU) + (w->entry[i - 1U] >> 16);
	n_fast = i;

	for (i = 0; i < n_fast; i++) {
		uint32_t len = w->entry[i], off = w->bits[i];
		unsigned int ll = len & 0xffffU, ml = len >> 16;
		uint8_t *d = op + ll;

		last = off ? off : last;
		memcpy(op, lit, 16);
		op = d + ml;
		/* 16 literals or 32 bytes of match, or more */
		if (td_unlikely(len & 0xffe0fff0U || last < 8U)) {
			if (ll > 16U)
				memcpy(d - ll, lit, ll);
			copy_match(d, end, ml, last);
		} else {
			copy_short(d, d - last, ml, w->none);
		}
		lit += ll;
	}
	for (; i < n_seqs; i++) {
		uint32_t len = w->entry[i], off = w->bits[i];
		unsigned int ll = len & 0xffffU, ml = len >> 16;

		last = off ? off : last;
		memcpy(op, lit, ll);
		copy_match(op + ll, end, ml, last);
		lit += ll;
		op += ll + ml;
	}
	memcpy(op, lit, (size_t)(end - op));
	return 0;
}
