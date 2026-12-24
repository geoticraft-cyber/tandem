/*
 * The compressor: match the page, choose the tables, write the block.
 */
#include "format.h"
#include "match.h"
#include "tandem.h"

/* a page takes few sequences or few literals if its streams are this short */
#define SHORT_SEQS 32U
#define SHORT_LITS 256U
#define SHORT_SLOT 56U
/* codes are read in whole rounds of 40 */
#define CODE_ROOM (TD_PAGE + 48U)

/*
 * Each part takes the place of one that is not needed any more, so that all
 * of it stays in the first level cache.
 */
struct work {
	union {
		struct {
			uint16_t table[1U << TD_HASH_BITS];
			uint8_t lits[TD_LIT_ROOM];
		} match;
		/* of the literals, from the first on: none is written over */
		uint16_t codes[CODE_ROOM];
	} u;
	union {
		struct td_seqs match;
		struct {
			uint32_t raw[TD_SEQ_ROOM];
			uint32_t token[TD_SEQ_ROOM]; /* then its code */
		} out;
	} s;
	uint8_t diff[TD_PAGE]; /* the page of differences, if one is made */
};
_Static_assert(sizeof(struct work) <= TANDEM_COMPRESS_MEM, "it fits");
_Static_assert(offsetof(struct work, u.match.lits) >= TD_PAGE, "see codes");

typedef uint8_t v32u8 __attribute__((vector_size(32), aligned(1), may_alias));
typedef uint16_t v16u16 __attribute__((vector_size(32)));
typedef uint16_t v16u16u
	__attribute__((vector_size(32), aligned(2), may_alias));
typedef uint32_t td_v8u
	__attribute__((vector_size(32), aligned(4), may_alias));
typedef uint8_t v16u8 __attribute__((vector_size(16), aligned(1), may_alias));
typedef uint16_t v8u16 __attribute__((vector_size(16), aligned(2), may_alias));

/* the smaller of best and the 8 sums at p, << 8 | its number: first + i * step */
TD_INLINE unsigned int smallest(unsigned int best, const uint16_t *p,
				unsigned int first, unsigned int step)
{
	unsigned int x;
#ifdef __SSE4_1__
	typedef short v8 __attribute__((vector_size(16)));
	typedef uint32_t v4 __attribute__((vector_size(16)));
	v8 v;

	memcpy(&v, p, 16);
	/* the sum in the low 16 bits, and its number above */
	x = ((v4)__builtin_ia32_phminposuw128(v))[0];
	x = (x & 65535U) << 8 | (first + (x >> 16) * step);
	best = x < best ? x : best;
#else
	unsigned int i;

	for (i = 0; i < 8U; i++) {
		x = (unsigned int)p[i] << 8 | (first + i * step);
		best = x < best ? x : best;
	}
#endif
	return best;
}

/* the literal table with the fewest bits; about how many are returned */
TD_INLINE unsigned int choose_lit_set(const uint8_t *lits, unsigned int n,
				      unsigned int *set)
{
	/* of many literals, the first 4 of every 8 will do */
	const unsigned int step = n >= 512U ? 8U : 4U, all = 24U * step;
	v16u16 even = { 0 }, odd = { 0 };
	uint16_t sums[TD_LIT_SETS];
	unsigned int i = 0, k, best;

#define COST(x) (*(const v32u8 *)td_tables.lit_cost[lits[x]])
	/* 24 codes of at most 10 bits fit a byte; 4 sums, as each has to wait */
	for (; i + all <= n; i += all) {
		v32u8 a = { 0 }, b = { 0 }, c = { 0 }, d = { 0 };

		for (k = i; k < i + all; k += step) {
			a += COST(k);
			b += COST(k + 1U);
			c += COST(k + 2U);
			d += COST(k + 3U);
		}
		even += ((v16u16)a & 255U) + ((v16u16)b & 255U) +
			((v16u16)c & 255U) + ((v16u16)d & 255U);
		odd += ((v16u16)a >> 8) + ((v16u16)b >> 8) +
		       ((v16u16)c >> 8) + ((v16u16)d >> 8);
	}
	while (i < n && step == 4U) {
		unsigned int stop = n - i < 24U ? n : i + 24U;
		v32u8 a = { 0 };

		for (; i < stop; i++)
			a += COST(i);
		even += (v16u16)a & 255U;
		odd += (v16u16)a >> 8;
	}
#undef COST
	memcpy(sums, &even, 32);
	memcpy(sums + 16, &odd, 32);
	best = smallest(~0U, sums, 0, 2);
	best = smallest(best, sums + 8, 16, 2);
	best = smallest(best, sums + 16, 1, 2);
	best = smallest(best, sums + 24, 17, 2);
	*set = best & 255U;
	best >>= 8;
	/* i literals were gone through, and of 8 of them 4 counted */
	return step == 4U ? best : 2U * best * n / i;
}

typedef uint64_t v4u64 __attribute__((vector_size(32)));
typedef uint32_t v4u32 __attribute__((vector_size(16), aligned(4), may_alias));

/* elements 0 to 3 or 4 to 7 of v, of 64 bits */
TD_INLINE v4u64 half(td_v8 v, unsigned int k)
{
	v4u32 x[2];

	memcpy(x, &v, 32);
	return __builtin_convertvector(x[k], v4u64);
}

/* entries of lit_enc and the codes of 8 streams from them */
TD_INLINE td_v8 row(const uint16_t *entries)
{
	return __builtin_convertvector(*(const v8u16 *)entries, td_v8);
}

/* the 8 bytes of each odd element, last first */
TD_INLINE v4u64 swap_odd(v4u64 v)
{
	return (v4u64)__builtin_shuffle(
		(v32u8)v, (v32u8){ 0,  1,  2,  3,  4,  5,  6,  7,
				   15, 14, 13, 12, 11, 10, 9,  8,
				   16, 17, 18, 19, 20, 21, 22, 23,
				   31, 30, 29, 28, 27, 26, 25, 24 });
}

/*
 * 4 streams that are written together from the low bit, the odd ones backward.
 * Each goes to its place in the block, where the two of a pair meet: with the
 * 8 bytes of a store, one writes over the end of the other. So the last 64 bits
 * of each are kept, and written again when all are done.
 */
struct streams {
	v4u64 acc, used, last;
	uint8_t *p[4];
};

TD_INLINE void start_streams(struct streams *s, uint8_t *const *begin,
			     uint8_t *const *end)
{
	s->acc = (v4u64){ 0 };
	s->used = (v4u64){ 0 };
	s->last = (v4u64){ 0 };
	s->p[0] = begin[0];
	s->p[1] = end[0] - 8;
	s->p[2] = begin[1];
	s->p[3] = end[1] - 8;
}

/* writes the low n bits of v, 56 at most, and none above them are set */
TD_INLINE void put(struct streams *s, v4u64 v, v4u64 n)
{
	uint64_t out[4], bytes[4];
	unsigned int k;

	s->last = s->last >> n | v << 1 << (63U - n);
	s->acc |= v << s->used;
	s->used += n;
	v = swap_odd(s->acc);
	memcpy(out, &v, 32);
	s->acc >>= s->used & 56U;
	v = s->used >> 3;
	memcpy(bytes, &v, 32);
	s->used &= 7U;
#pragma GCC unroll 4
	for (k = 0; k < 4U; k++) {
		td_store64(s->p[k], out[k]);
		if (k & 1U)
			s->p[k] -= bytes[k];
		else
			s->p[k] += bytes[k];
	}
}

/* writes the last 8 bytes of each stream again; none is shorter */
TD_INLINE void end_streams(const struct streams *s)
{
	uint64_t out[4], part[4];
	v4u64 v = swap_odd(s->last >> (-s->used & 7U));
	unsigned int k;

	memcpy(out, &v, 32);
	memcpy(part, &s->used, 32);
	for (k = 0; k < 4U; k++) {
		/* the last byte, or the one after it */
		if (k & 1U)
			td_store64(s->p[k] + 8 - (part[k] != 0U), out[k]);
		else
			td_store64(s->p[k] - 8 + (part[k] != 0U), out[k]);
	}
}

/* n bits of v to bit *pos of a stream, a byte at a time */
static TD_NOINLINE void put_slowly(uint8_t *begin, uint8_t *end, int backward,
				   unsigned int *pos, uint64_t v,
				   unsigned int n)
{
	while (n) {
		unsigned int at = *pos & 7U, some = 8U - at < n ? 8U - at : n;
		uint8_t *p = backward ? end - 1 - (*pos >> 3) :
					begin + (*pos >> 3);
		uint8_t bits = (uint8_t)((v & ((1U << some) - 1U)) << at);

		*p = at ? *p | bits : bits;
		v >>= some;
		n -= some;
		*pos += some;
	}
}

/* the bits of 4 sequences, and how many */
TD_INLINE v4u64 seq_bits(const uint32_t *codes, const uint32_t *raw, v4u64 *n)
{
	v4u32 e = *(const v4u32 *)codes, r = *(const v4u32 *)raw;
	v4u64 bits = __builtin_convertvector(e & 31U, v4u64);

	*n = bits + __builtin_convertvector(r & 31U, v4u64);
	return __builtin_convertvector(e >> 5, v4u64) |
	       __builtin_convertvector(r >> 5, v4u64) << bits;
}

/* is an element of v, all of which are small, above max? */
TD_INLINE int any_above(v4u64 v, long long max)
{
	typedef long long v4 __attribute__((vector_size(32)));
	v4 above = (v4)v > max;

#ifdef __AVX2__
	return !__builtin_ia32_ptestz256(above, above);
#else
	return (above[0] | above[1] | above[2] | above[3]) != 0;
#endif
}

/* tokens to codes, with their lengths in the low 5 bits; the bytes of each stream */
TD_INLINE void code_seqs(struct work *w, unsigned int n, const uint16_t *enc,
			 unsigned int *size)
{
	uint32_t *codes = w->s.out.token;
	const unsigned int escape = enc[TD_TOKENS];
	const unsigned int raw_at = 5U + (escape & 31U);
	td_v8 sum = { 0 };
	unsigned int i;

#pragma GCC unroll 4
	for (i = 0; i < n; i++) {
		unsigned int e = enc[codes[i]];

		if (td_unlikely(!e))
			e = (escape + TD_TOKEN_RAW_BITS) | codes[i] << raw_at;
		codes[i] = e;
	}
	/* sequences of no bits, to the end of the last round */
	memset(codes + n, 0, 32);
	memset(w->s.out.raw + n, 0, 32);
	for (i = 0; i < n; i += 8U)
		sum += (*(const td_v8u *)(codes + i) & 31U) +
		       (*(const td_v8u *)(w->s.out.raw + i) & 31U);
	for (i = 0; i < TD_SEQ_STREAMS; i++)
		size[i] = (sum[i] + sum[i + 4U] + 7U) >> 3;
}

/* the same for n literals, whose lengths are in the low 4 bits */
static TD_NOINLINE void code_lits(struct work *w, unsigned int n, const uint16_t *enc,
			 unsigned int *size)
{
	const uint8_t *lits = w->u.match.lits;
	uint16_t *codes = w->u.codes;
	v16u16 sum = { 0 };
	unsigned int i;

#pragma GCC unroll 8
	for (i = 0; i < n; i++)
		codes[i] = enc[lits[i]];
	memset(codes + n, 0, 40U * sizeof(*codes));
	for (i = 0; i < n; i += 16U)
		sum += *(const v16u16u *)(codes + i) & 15U;
	for (i = 0; i < TD_LIT_STREAMS; i++)
		size[i] = ((unsigned int)sum[i] + sum[i + 8U] + 7U) >> 3;
}

/* writes the sequences to 4 streams, number i to stream i % 4 */
TD_INLINE void put_seqs(const struct work *w, unsigned int n,
			uint8_t *const *begin, uint8_t *const *end)
{
	struct streams s;
	unsigned int i;

	start_streams(&s, begin, end);
	for (i = 0; i < n; i += 8U) {
		v4u64 n0, n1, v0 = seq_bits(w->s.out.token + i, w->s.out.raw + i, &n0);
		v4u64 v1 = seq_bits(w->s.out.token + i + 4U, w->s.out.raw + i + 4U, &n1);

		/* two of a stream at a time, which seldom is too much */
		if (td_likely(!any_above(n0 + n1, 56))) {
			put(&s, v0 | v1 << n0, n0 + n1);
		} else {
			put(&s, v0, n0);
			put(&s, v1, n1);
		}
	}
	end_streams(&s);
}

/*
 * Writes the literals to 8 streams, literal i to stream i % 8: 5 of each are
 * put together at a time, for all of them at once.
 */
static TD_NOINLINE void put_lits(const struct work *w, unsigned int n,
			uint8_t *const *begin, uint8_t *const *end)
{
	struct streams s[2];
	const uint16_t *codes = w->u.codes;
	unsigned int i, j;

	start_streams(&s[0], begin, end);
	start_streams(&s[1], begin + 2, end + 2);
	for (i = 0; i < n; i += 40U) {
		td_v8 r0 = row(codes + i), r1 = row(codes + i + 8U);
		td_v8 r2 = row(codes + i + 16U), r3 = row(codes + i + 24U);
		td_v8 r4 = row(codes + i + 32U);
		td_v8 n0 = r0 & 15U, n2 = r2 & 15U, n4 = r4 & 15U;
		td_v8 c0 = r0 >> 4 | r1 >> 4 << n0;
		td_v8 c2 = r2 >> 4 | r3 >> 4 << n2;

		n0 += r1 & 15U;
		n2 += r3 & 15U;
		r4 >>= 4;
		n2 += n0;
		n4 += n2;
#pragma GCC unroll 2
		for (j = 0; j < 2U; j++)
			put(&s[j],
			    half(c0, j) | half(c2, j) << half(n0, j) |
				    half(r4, j) << half(n2, j),
			    half(n4, j));
	}
	end_streams(&s[0]);
	end_streams(&s[1]);
}

/*
 * The same for streams of which some are shorter than 8 bytes: if there are few
 * codes in slots first, and else, which hardly ever happens, bit by bit.
 */
static TD_NOINLINE void put_short(const struct work *w, unsigned int n,
				  int lits, uint8_t *const *begin,
				  uint8_t *const *end, const unsigned int *size)
{
	const unsigned int pairs = lits ? TD_PAIRS : TD_SEQ_STREAMS / 2U;
	uint8_t slot[TD_PAIRS][2U * SHORT_SLOT];
	uint8_t *from[TD_PAIRS], *to[TD_PAIRS];
	unsigned int pos[TD_LIT_STREAMS] = { 0 }, i;

	if (n <= (lits ? SHORT_LITS : SHORT_SEQS)) {
		for (i = 0; i < pairs; i++) {
			/* 8 bytes are written even where there are fewer */
			from[i] = slot[i] + 8;
			to[i] = slot[i] + sizeof(slot[i]) - 8;
		}
		if (lits)
			put_lits(w, n, from, to);
		else
			put_seqs(w, n, from, to);
		for (i = 0; i < pairs; i++) {
			memcpy(begin[i], from[i], size[2U * i]);
			memcpy(end[i] - size[2U * i + 1U],
			       to[i] - size[2U * i + 1U], size[2U * i + 1U]);
		}
		return;
	}
	for (i = 0; i < n; i++) {
		unsigned int k = i % (2U * pairs);
		unsigned int e = lits ? w->u.codes[i] : w->s.out.token[i];

		if (lits) {
			put_slowly(begin[k / 2U], end[k / 2U], k & 1U, &pos[k],
				   e >> 4, e & 15U);
			continue;
		}
		put_slowly(begin[k / 2U], end[k / 2U], k & 1U, &pos[k], e >> 5,
			   e & 31U);
		put_slowly(begin[k / 2U], end[k / 2U], k & 1U, &pos[k],
			   w->s.out.raw[i] >> 5, w->s.out.raw[i] & 31U);
	}
}

/* is one of n sizes below 8? */
TD_INLINE int any_short(const unsigned int *size, unsigned int n)
{
	unsigned int below = 0, i;

	for (i = 0; i < n; i++)
		below |= size[i] - 8U;
	return below >> 31;
}

/* one of the sizes, see format.h */
TD_INLINE uint8_t *put_number(uint8_t *p, int v)
{
	*p = (uint8_t)v;
	if (td_likely(v >= -127 && v <= 127))
		return p + 1;
	*p = 128;
	p[1] = (uint8_t)v;
	p[2] = (uint8_t)((unsigned int)v >> 8);
	return p + 3;
}

/* streams can be read up to so many bytes past their ends */
#define PAST 15U

/* returns the size, and writes the block if it is below TD_PAGE and fits */
static TD_NOINLINE size_t compress_page(struct work *w, const uint8_t *page,
					uint8_t *dst, size_t cap)
{
	const uint8_t *lits = w->u.match.lits;
	uint8_t *out;
	unsigned int n_lits, n_seqs, lit_set = TD_LIT_RAW, tok_set, i;
	unsigned int gap0 = 0, gap1 = 0, gap2 = 0, total, seqs_size, lit_size;
	unsigned int first_pair, large = 0, n_pairs = 0, pair[TD_PAIRS];
	uint8_t sizes[16], *p = sizes;
	int diff[TD_PAIRS];
	unsigned int seq_size[TD_SEQ_STREAMS], size[TD_LIT_STREAMS];
	uint8_t *begin[TD_PAIRS], *end[TD_PAIRS];
	v16u16 cost = { 0 }, cost1 = { 0 };
	uint16_t cost_out[TD_TOKEN_SETS];
	uint32_t h;

	n_seqs = td_match(w->u.match.table, page, &w->s.match, w->u.match.lits,
			  &n_lits);
	if (!n_seqs)
		return TD_PAGE;

	for (i = 0; i < n_seqs; i += 8U) {
		td_v8 len, off, token, raw;

		memcpy(&len, w->s.match.len + i, 32);
		memcpy(&off, w->s.match.off + i, 32);
		td_tokens(len & 65535U, len >> 16, off, &token, &raw);
		memcpy(w->s.out.token + i, &token, 32);
		memcpy(w->s.out.raw + i, &raw, 32);
	}
#define COST(x)                                                             \
	__builtin_convertvector(                                            \
		*(const v16u8 *)td_tables.token_cost[w->s.out.token[x]], v16u16)
	for (i = 0; i + 1U < n_seqs; i += 2U) {
		cost += COST(i);
		cost1 += COST(i + 1U);
	}
	if (i < n_seqs)
		cost += COST(i);
#undef COST
	cost += cost1;
	memcpy(cost_out, &cost, sizeof(cost_out));
	tok_set = smallest(smallest(~0U, cost_out, 0, 1), cost_out + 8, 8, 1) &
		  255U;
	code_seqs(w, n_seqs, td_tables.token_enc[tok_set], seq_size);

	lit_size = n_lits;
	if (n_lits >= TD_CODED_MIN) {
		unsigned int set;
		unsigned int bits = choose_lit_set(lits, n_lits, &set);

		if (bits / 8U + 8U + TD_PAIRS < n_lits) {
			lit_set = set;
			n_pairs = TD_PAIRS;
			code_lits(w, n_lits, td_tables.lit_enc[set], size);
			/* so that the first of the last pair ends in time */
			if (size[7] < 8U)
				gap2 = 8U - size[7];
			lit_size = 0;
			for (i = 0; i < TD_PAIRS; i++) {
				pair[i] = size[2U * i] + size[2U * i + 1U];
				if (i == TD_PAIRS - 1U)
					pair[i] += gap2;
				lit_size += pair[i];
			}
		}
	}
	/* the sizes will take at least 3 bytes or 1 */
	i = 4U + (n_pairs ? 3U : 1U) + seq_size[0];
	if (td_unlikely(i < PAST))
		gap0 = PAST - i;
	if (td_unlikely(seq_size[3] + lit_size < PAST))
		gap1 = PAST - seq_size[3] - lit_size;
	first_pair = seq_size[0] + gap0 + seq_size[1];
	seqs_size = first_pair + seq_size[2] + gap1 + seq_size[3];

	diff[0] = (int)first_pair - (int)(seqs_size / 2U);
	if (n_pairs) {
		p = put_number(p, (int)lit_size -
				  (int)td_expected(n_lits, lit_set));
		for (i = 1; i < TD_PAIRS; i++)
			diff[i] = (int)pair[i - 1U] - (int)(lit_size / 4U);
		for (i = 0; i < TD_PAIRS; i++)
			large |= (unsigned int)(diff[i] + 8) >> 4;
		large = large != 0U;
	}
	if (n_pairs && !large) {
		*p++ = (uint8_t)((diff[0] + 8) | (diff[1] + 8) << 4);
		*p++ = (uint8_t)((diff[2] + 8) | (diff[3] + 8) << 4);
	} else {
		for (i = 0; i < (n_pairs ? TD_PAIRS : 1U); i++)
			p = put_number(p, diff[i]);
	}
	total = 4U + (unsigned int)(p - sizes) + seqs_size + lit_size;
	if (total >= TD_PAGE || total > cap)
		return total;

	h = n_lits | n_seqs << 12 | large << 22 | tok_set << 23 | lit_set << 27;
	memcpy(dst, &h, 4);
	/* the streams that are written over the rest of it have 15 bytes */
	memcpy(dst + 4, sizes, 16);
	begin[0] = dst + 4 + (p - sizes);
	end[0] = begin[1] = begin[0] + first_pair;
	end[1] = out = dst + total - lit_size;
	if (td_likely(!any_short(seq_size, TD_SEQ_STREAMS))) {
		put_seqs(w, n_seqs, begin, end);
	} else {
		put_short(w, n_seqs, 0, begin, end, seq_size);
	}
	/* where there are gaps, a pair does not meet */
	if (td_unlikely(gap0))
		memset(begin[0] + seq_size[0], 0, gap0);
	if (td_unlikely(gap1))
		memset(begin[1] + seq_size[2], 0, gap1);
	if (lit_set == TD_LIT_RAW) {
		memcpy(out, lits, n_lits);
		return total;
	}
	for (i = 0; i < TD_PAIRS; i++) {
		begin[i] = out;
		end[i] = out += pair[i];
	}
	if (td_likely(!any_short(size, TD_LIT_STREAMS)))
		put_lits(w, n_lits, begin, end);
	else
		put_short(w, n_lits, 1, begin, end, size);
	if (td_unlikely(gap2))
		memset(begin[TD_PAIRS - 1U] + size[6], 0, gap2);
	return total;
}

TD_INLINE int td_any(td_v32 v)
{
#ifdef __AVX2__
	typedef long long v4 __attribute__((vector_size(32)));

	return !__builtin_ia32_ptestz256((v4)v, (v4)v);
#else
	td_words w = (td_words)v;

	return (w[0] | w[1] | w[2] | w[3]) != 0;
#endif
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

size_t tandem_compress(void *mem, const void *page, void *block, size_t cap)
{
	struct work *w = mem;
	const uint8_t *src = page;
	uint8_t *dst = block;
	unsigned int stride = 0, i;
	size_t size;

	if (may_have_tables(src))
		stride = choose_stride(src);
	if (stride) {
		memcpy(w->diff, src, 8U * TD_MAX_STRIDE);
		for (i = stride; i < TD_MAX_STRIDE; i++)
			td_store64(w->diff + 8U * i,
				   td_load64(src + 8U * i) -
					   td_load64(src + 8U * (i - stride)));
		for (i = 8U * TD_MAX_STRIDE; i < TD_PAGE; i += 32U)
			*(td_words *)(w->diff + i) =
				*(const td_words *)(src + i) -
				*(const td_words *)(src + i - 8U * stride);
		size = compress_page(w, w->diff, dst + TD_DIFF_HEAD,
				     cap < TD_DIFF_HEAD ? 0 : cap - TD_DIFF_HEAD);
		size += TD_DIFF_HEAD;
		if (td_likely(size < TD_PAGE)) {
			/* not the other way, or the block would depend on cap */
			if (size > cap)
				return 0;
			dst[0] = (uint8_t)stride;
			dst[1] = dst[2] = 0;
			return size;
		}
	}
	size = compress_page(w, src, dst, cap);
	return size < TD_PAGE && size <= cap ? size : 0;
}
