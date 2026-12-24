/*
 * The compressor: match the page, choose the tables, write the block.
 */
#include "format.h"
#include "match.h"
#include "tandem.h"

/* a stream's bytes at most: every 8th literal in 10 bits, and 8 bytes more */
#define LIT_SLOT (TD_PAGE / TD_LIT_STREAMS * TD_LIT_BITS / 8U + 16U)
/* a sequence takes at most 23 bits and 25 raw ones */
#define SEQ_SLOT ((TD_MAX_SEQS + 1U) / TD_SEQ_STREAMS * 6U + 16U)

struct work {
	uint16_t table[1U << TD_HASH_BITS];
	struct td_seqs seqs;
	uint32_t token[TD_MAX_SEQS + 9U];
	uint32_t raw[TD_MAX_SEQS + 9U];
	uint8_t lits[TD_LIT_ROOM];
	uint8_t seq[TD_SEQ_STREAMS][SEQ_SLOT];
	uint16_t codes[TD_PAGE + 48U];
	uint8_t slot[TD_LIT_STREAMS][LIT_SLOT];
	uint8_t after[32]; /* read, but not used */
};
_Static_assert(sizeof(struct work) <= TANDEM_COMPRESS_MEM, "it fits");

typedef uint8_t v32u8 __attribute__((vector_size(32), aligned(1), may_alias));
typedef uint16_t v16u16 __attribute__((vector_size(32)));
typedef uint8_t v16u8 __attribute__((vector_size(16), aligned(1), may_alias));
typedef uint16_t v8u16 __attribute__((vector_size(16), aligned(2), may_alias));

/* the smallest of n sums, its number in *at */
TD_INLINE unsigned int smallest(const uint16_t *sums, unsigned int n,
				unsigned int *at)
{
	unsigned int best = ~0U, i;

	for (i = 0; i < n; i++) {
		unsigned int x = (unsigned int)sums[i] << 8 | i;

		best = x < best ? x : best;
	}
	*at = best & 255U;
	return best >> 8;
}

/* the literal table with the fewest bits; about how many are returned */
TD_INLINE unsigned int choose_lit_set(const uint8_t *lits, unsigned int n,
				      unsigned int *set)
{
	/* of many literals, the first 4 of every 8 will do */
	const unsigned int step = n >= 512U ? 8U : 4U, all = 24U * step;
	v16u16 even = { 0 }, odd = { 0 };
	uint16_t sums[TD_LIT_SETS];
	unsigned int i = 0, k;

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
	for (k = 0; k < TD_LIT_SETS / 2U; k++) {
		sums[2U * k] = even[k];
		sums[2U * k + 1U] = odd[k];
	}
	return smallest(sums, TD_LIT_SETS, set) * (step / 4U);
}

/* 8 of the 16-bit numbers at p */
TD_INLINE td_v8 widen(const uint16_t *p)
{
	return __builtin_convertvector(*(const v8u16 *)p, td_v8);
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
 * 4 streams that are written together from the low bit, the odd ones backward
 * from the end of their slots.
 */
struct streams {
	v4u64 acc, used;
	uint8_t *p[4];
};

TD_INLINE void start_streams(struct streams *s, uint8_t *slots,
			     unsigned int slot_size)
{
	unsigned int k;

	s->acc = (v4u64){ 0 };
	s->used = (v4u64){ 0 };
	for (k = 0; k < 4U; k++)
		s->p[k] = slots + k * slot_size + (k & 1U ? slot_size - 8U : 0U);
}

/* writes the low n bits of v, 56 at most, and none above them are set */
TD_INLINE void put(struct streams *s, v4u64 v, v4u64 n)
{
	uint64_t out[4], bytes[4];
	unsigned int k;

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

/* the sizes; the bits of an unfinished byte were written, too */
TD_INLINE void end_streams(const struct streams *s, const uint8_t *slots,
			   unsigned int slot_size, uint16_t *size)
{
	unsigned int k;

	for (k = 0; k < 4U; k++) {
		const uint8_t *slot = slots + k * slot_size;
		size_t done = k & 1U ? (size_t)(slot + slot_size - 8U - s->p[k]) :
				       (size_t)(s->p[k] - slot);

		size[k] = (uint16_t)(done + (s->used[k] != 0U));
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

/* writes the sequences to 4 streams, number i to stream i % 4 */
TD_INLINE void put_seqs(struct work *w, unsigned int n, const uint16_t *enc,
			uint16_t *size)
{
	struct streams s;
	uint32_t *codes = w->token;
	const unsigned int escape = enc[TD_TOKENS];
	const unsigned int raw_at = 5U + (escape & 31U);
	unsigned int i;

	/* tokens to codes, with their lengths in the low 5 bits */
	for (i = 0; i < n; i++) {
		unsigned int e = enc[codes[i]];

		if (td_unlikely(!e))
			e = (escape + TD_TOKEN_RAW_BITS) | codes[i] << raw_at;
		codes[i] = e;
	}
	/* sequences of no bits, to the end of the last round */
	memset(codes + n, 0, 32);
	memset(w->raw + n, 0, 32);

	start_streams(&s, w->seq[0], SEQ_SLOT);
	for (i = 0; i < n; i += 8U) {
		v4u64 n0, n1, v0 = seq_bits(codes + i, w->raw + i, &n0);
		v4u64 v1 = seq_bits(codes + i + 4U, w->raw + i + 4U, &n1);

		/* two of a stream at a time, which seldom is too much */
		if (td_likely(!any_above(n0 + n1, 56))) {
			put(&s, v0 | v1 << n0, n0 + n1);
		} else {
			put(&s, v0, n0);
			put(&s, v1, n1);
		}
	}
	end_streams(&s, w->seq[0], SEQ_SLOT, size);
}

/*
 * Writes the literals to 8 streams, literal i to stream i % 8. First all codes
 * are looked up, and then 5 of each stream are put together at a time, for all
 * of them at once.
 */
TD_INLINE void put_literals(struct work *w, unsigned int n, const uint16_t *enc,
			    uint16_t *size)
{
	struct streams s[2];
	uint16_t *codes = w->codes;
	unsigned int i, j;

	for (i = 0; i < n; i++)
		codes[i] = enc[w->lits[i]];
	/* codes of no bits, to the end of the last round */
	memset(codes + n, 0, 40U * sizeof(*codes));

	start_streams(&s[0], w->slot[0], LIT_SLOT);
	start_streams(&s[1], w->slot[4], LIT_SLOT);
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
	end_streams(&s[0], w->slot[0], LIT_SLOT, size);
	end_streams(&s[1], w->slot[4], LIT_SLOT, size + 4);
}

/* n bytes, and more where there is room before end; returns the end of the n */
TD_INLINE uint8_t *append(uint8_t *out, const uint8_t *end, const uint8_t *from,
			  unsigned int n)
{
	unsigned int i;

	if (td_unlikely((size_t)(end - out) < n + 32U)) {
		memcpy(out, from, n);
		return out + n;
	}
	for (i = 0; i < n; i += 32U)
		memcpy(out + i, from + i, 32);
	return out + n;
}

/* a pair of streams to out, with bytes of 0 between them; returns their end */
TD_INLINE uint8_t *put_pair(uint8_t *out, const uint8_t *end,
			    const uint8_t *slots, unsigned int slot_size,
			    const uint16_t *size, unsigned int gap)
{
	out = append(out, end, slots, size[0]);
	if (td_unlikely(gap)) {
		memset(out, 0, gap);
		out += gap;
	}
	return append(out, end, slots + 2U * slot_size - size[1], size[1]);
}

/* streams can be read up to so many bytes past their ends */
#define PAST 15U

size_t tandem_compress(void *mem, const void *page, void *block, size_t cap)
{
	struct work *w = mem;
	const uint8_t *src = page;
	uint8_t *dst = block, *out;
	unsigned int n_lits, n_seqs, lit_set = 0, tok_set = 0, coded = 0, i;
	unsigned int gap0 = 0, gap1 = 0, gap2 = 0, lit_size, total, n_sizes;
	unsigned int sizes[1U + TD_PAIRS], wide = 0;
	uint16_t seq_size[TD_SEQ_STREAMS], size[TD_LIT_STREAMS];
	v16u16 cost = { 0 }, cost1 = { 0 };
	uint16_t cost_out[TD_TOKEN_SETS];
	const uint16_t *enc;

	n_seqs = td_match(w->table, src, &w->seqs, w->lits, &n_lits);
	if (!n_seqs)
		return 0;

	for (i = 0; i < n_seqs; i += 8U) {
		td_v8 token, raw;

		td_tokens(widen(w->seqs.ll + i), widen(w->seqs.ml + i),
			  widen(w->seqs.off + i), &token, &raw);
		memcpy(w->token + i, &token, 32);
		memcpy(w->raw + i, &raw, 32);
	}
#define COST(x)                                                             \
	__builtin_convertvector(                                            \
		*(const v16u8 *)td_tables.token_cost[w->token[x]], v16u16)
	for (i = 0; i + 1U < n_seqs; i += 2U) {
		cost += COST(i);
		cost1 += COST(i + 1U);
	}
	if (i < n_seqs)
		cost += COST(i);
#undef COST
	cost += cost1;
	memcpy(cost_out, &cost, sizeof(cost_out));
	smallest(cost_out, TD_TOKEN_SETS, &tok_set);

	enc = td_tables.token_enc[tok_set];
	put_seqs(w, n_seqs, enc, seq_size);

	lit_size = n_lits;
	n_sizes = 1;
	if (n_lits >= TD_CODED_MIN) {
		unsigned int bits = choose_lit_set(w->lits, n_lits, &lit_set);

		if (bits / 8U + 8U + TD_PAIRS < n_lits) {
			coded = 1;
			enc = td_tables.lit_enc[lit_set];
			put_literals(w, n_lits, enc, size);
			/* so that the first of the last pair ends in time */
			if (size[7] < 8U)
				gap2 = 8U - size[7];
			lit_size = gap2;
			for (i = 0; i < TD_LIT_STREAMS; i++)
				lit_size += size[i];
			for (i = 1; i <= TD_PAIRS; i++)
				sizes[i] = size[2U * i - 2U] + size[2U * i - 1U];
			sizes[TD_PAIRS] += gap2;
			n_sizes += TD_PAIRS;
		}
	}
	if (td_unlikely(4U + n_sizes + seq_size[0] < PAST))
		gap0 = PAST - 4U - n_sizes - seq_size[0];
	if (td_unlikely(seq_size[3] + lit_size < PAST))
		gap1 = PAST - seq_size[3] - lit_size;
	sizes[0] = seq_size[0] + gap0 + seq_size[1];
	for (i = 0; i < n_sizes; i++)
		wide |= sizes[i] >> 8;
	wide = wide != 0U;
	total = 4U + (n_sizes << wide) + sizes[0] + seq_size[2] + gap1 +
		seq_size[3] + lit_size;
	if (total >= TD_PAGE || total > cap)
		return 0;

	{
		uint32_t h = n_lits | n_seqs << 12 | wide << 22 |
			     tok_set << 23 |
			     (coded ? lit_set : TD_LIT_RAW) << 27;

		memcpy(dst, &h, 4);
	}
	out = dst + 4;
	for (i = 0; i < n_sizes; i++) {
		*out++ = (uint8_t)sizes[i];
		if (wide)
			*out++ = (uint8_t)(sizes[i] >> 8);
	}
	out = put_pair(out, dst + cap, w->seq[0], SEQ_SLOT, seq_size, gap0);
	out = put_pair(out, dst + cap, w->seq[2], SEQ_SLOT, seq_size + 2, gap1);
	if (!coded) {
		append(out, dst + cap, w->lits, n_lits);
		return total;
	}
	for (i = 0; i < TD_LIT_STREAMS; i += 2U)
		out = put_pair(out, dst + cap, w->slot[i], LIT_SLOT, size + i,
			       i == 6U ? gap2 : 0U);
	return total;
}
