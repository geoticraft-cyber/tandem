/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * The tandem block format, shared by the compressor, the decompressor and the
 * table trainer. docs/format.md describes it in words.
 *
 *   header    u32: literals (12 bits), sequences (10), token table (5),
 *             literal table (5), TD_LIT_RAW if there is none
 *   sizes     only what is not as expected, see below
 *   sequences 2 pairs of streams
 *   literals  4 pairs of streams, or as they are
 *
 * A pair is a stream that is read forward from its start and one that is read
 * backward from its end. Number i of the sequences is in stream i % 4, and
 * number i of the literals in stream i % 8. The literals that no sequence takes
 * are the end of the page.
 *
 * The sizes are numbers of 1 byte, or of 3 if they do not fit in -126 to 127:
 * -128 and then 2 bytes. If the literals are coded, the first is their size less td_expected().
 * The sequences have the rest of the block. Then there is the size of the first
 * pair of sequence streams less half of all, and for coded literals, those of
 * the first 3 of the 4 pairs less a quarter of all. These 4 are half a byte
 * each, plus 8. If one does not fit that, all of them are numbers, and a byte of
 * TD_LARGE is in front of the first size.
 */
#ifndef TANDEM_FORMAT_H
#define TANDEM_FORMAT_H

#include <stdint.h>
#include <string.h>

#define TD_PAGE 4096U
#define TD_MAX_SEQS 1023U

/*
 * A sequence is so many literals and then a match, whose offset is one of the
 * bytes before or 0 for the offset of the last match. It is one token of three
 * parts and then the raw bits of the offset, the match length and the literal
 * length, in this order. The parts are the offset's class, see below, and for
 * the lengths a row: its first length, and the bits that are added to it.
 *
 *   literals  0 1 2     3     5       9    17   33
 *   bits      0         1     2       3    4    5
 *   match     4 to 11   12 14   16 20   24   32   48   80   144   272   none
 *   bits      0         1       2       3    4    5    6    7     8     0
 *
 * What is longer takes more than one sequence.
 */
#define TD_LL_MAX 64U
#define TD_ML_MAX 527U
#define TD_LL_ROWS 8U
#define TD_ML_ROWS 19U
#define TD_CLASSES 8U
#define TD_TOKENS (TD_LL_ROWS * TD_ML_ROWS * TD_CLASSES)
#define TD_TOKEN_RAW_BITS 11U /* a token without a code, behind the escape */
#define TD_TOKEN_BITS 10U
#define TD_TOKEN_SETS 32U
/* so that two sequences fit the 56 bits that a stream has at least */
#define TD_FAST_BITS 28U

#define TD_LIT_BITS 10U
#define TD_LIT_SETS 32U /* the last one is not used: it says raw literals */
#define TD_LIT_RAW 31U
#define TD_SEQ_STREAMS 4U
#define TD_PAIRS 4U
#define TD_LIT_STREAMS (2U * TD_PAIRS)
/*
 * A page of differences: from each 8 bytes the ones up to TD_MAX_STRIDE before
 * are taken away. Its block has 3 bytes in front, how many before and two of 0,
 * which no other block has, as that would be one of no sequences.
 */
#define TD_WORDS (TD_PAGE / 8U)
#define TD_MAX_STRIDE 8U
#define TD_DIFF_HEAD 3U
#define TD_LARGE 0x81U
#define TD_CODED_MIN 64U /* fewer literals are always raw */

/*
 * An offset class sends off >> shift in so many bits. Class 0 repeats the last
 * offset, and then: multiples of 8 up to 56, to 248 and all; any offset up to
 * 31, to 255 and all; multiples of 4 up to 1020.
 */
static const uint8_t td_class_bits[TD_CLASSES] = { 0, 3, 5, 9, 5, 8, 12, 8 };
static const uint8_t td_class_shift[TD_CLASSES] = { 0, 3, 3, 3, 0, 0, 0, 2 };

struct td_tables {
	/*
	 * token by the next TD_TOKEN_BITS bits, see td_entry(); for a sequence
	 * of more than TD_FAST_BITS bits and for the escape, which is token
	 * TD_TOKENS, it is the token << 10 | the bits of its code << 6
	 */
	uint32_t token_dec[TD_TOKEN_SETS][1U << TD_TOKEN_BITS];
	/* literal: length (6 bits), unused (2), byte (8) */
	uint16_t lit_dec[TD_LIT_SETS][1U << TD_LIT_BITS];
	/* code << 5 | its length, 0 without a code; the escape is the last */
	uint16_t token_enc[TD_TOKEN_SETS][TD_TOKENS + 1U];
	uint8_t token_cost[TD_TOKENS][TD_TOKEN_SETS];
	uint16_t lit_enc[TD_LIT_SETS][256]; /* code << 4 | its length */
	uint8_t lit_cost[256][TD_LIT_SETS];
	uint8_t lit_mean[TD_LIT_SETS]; /* 1/32 bits of a literal, about */
};
extern const struct td_tables td_tables;

#define TD_INLINE static inline __attribute__((always_inline))
#define TD_NOINLINE __attribute__((noinline))
#define td_likely(x) __builtin_expect(!!(x), 1)
#define td_unlikely(x) __builtin_expect(!!(x), 0)

#if !defined(__x86_64__) || !defined(__AVX2__)
#error "tandem needs a 64 bit x86 CPU with AVX2, e.g. -march=x86-64-v3"
#endif

/* the bytes that n literals of a table will take, about */
TD_INLINE unsigned int td_expected(unsigned int n, unsigned int set)
{
	return n * td_tables.lit_mean[set] >> 8;
}

TD_INLINE uint64_t td_load64(const uint8_t *p)
{
	uint64_t v;

	memcpy(&v, p, 8);
	return v;
}

TD_INLINE uint32_t td_load32(const uint8_t *p)
{
	uint32_t v;

	memcpy(&v, p, 4);
	return v;
}

TD_INLINE void td_store64(uint8_t *p, uint64_t v)
{
	memcpy(p, &v, 8);
}

typedef uint32_t td_v8 __attribute__((vector_size(32)));
/* 4 words of a page */
typedef uint64_t td_words
	__attribute__((vector_size(32), aligned(1), may_alias));
typedef int32_t td_v8s __attribute__((vector_size(32)));

/*
 * How to read the bits of a token, whose code has so many bits, from the low
 * bit: bits of the whole sequence (6), of the code (4), of the offset (4), shift
 * of the offset (2), start of the match length (5), its bits (4), bits of the
 * literal length (3) and its start (4).
 */
TD_INLINE uint32_t td_entry(unsigned int token, unsigned int code)
{
	/* a start is the first length less 1 << bits, if there are bits */
	static const uint8_t ll_start[TD_LL_ROWS] = { 0, 1, 2, 1, 1, 1, 1, 1 };
	static const uint8_t ll_bits[TD_LL_ROWS] = { 0, 0, 0, 1, 2, 3, 4, 5 };
	static const uint8_t ml_start[TD_ML_ROWS] = {
		4,  5,	6,  7,	8,  9,	10, 11, 10, 12,
		12, 16, 16, 16, 16, 16, 16, 16, 0
	};
	static const uint8_t ml_bits[TD_ML_ROWS] = { 0, 0, 0, 0, 0, 0, 0,
						     0, 1, 1, 2, 2, 3, 4,
						     5, 6, 7, 8, 0 };
	unsigned int ll = token % TD_LL_ROWS;
	unsigned int ml = token / TD_LL_ROWS % TD_ML_ROWS;
	unsigned int cls = token / (TD_LL_ROWS * TD_ML_ROWS);

	return (code + td_class_bits[cls] + ml_bits[ml] + ll_bits[ll]) |
	       code << 6 | (uint32_t)td_class_bits[cls] << 10 |
	       (uint32_t)td_class_shift[cls] << 14 |
	       (uint32_t)ml_start[ml] << 16 | (uint32_t)ml_bits[ml] << 21 |
	       (uint32_t)ll_bits[ll] << 25 | (uint32_t)ll_start[ll] << 28;
}

/* table[i] for each element of i, which are below 16 */
TD_INLINE td_v8 td_lookup(const uint8_t *table, td_v8 i)
{
	typedef long long v2 __attribute__((vector_size(16)));
	typedef char v32 __attribute__((vector_size(32)));
	v2 t;

	memcpy(&t, table, 16);
	/* the upper 3 bytes of each element get table[0], and lose it */
	return (td_v8)__builtin_ia32_pshufb256(
		       (v32)__builtin_ia32_vbroadcastsi256(t), (v32)i) &
	       255U;
}

/* the number of the highest bit; 1 for 0 */
TD_INLINE td_v8 td_log2(td_v8 v)
{
	typedef float v8f __attribute__((vector_size(32)));

	return (((td_v8)__builtin_convertvector((td_v8s)v, v8f) >> 23) + 1U) &
	       15U;
}

/* 8 sequences to tokens and their raw bits: how many in 5 bits, then they */
TD_INLINE void td_tokens(td_v8 ll, td_v8 ml, td_v8 off, td_v8 *token,
			 td_v8 *raw)
{
	/* the bits of a match length below 32 by it / 4 */
	static const uint8_t ml_bits[16] = { 0, 0, 0, 1, 2, 2, 3, 3 };
	/* the rows before the ones with so many bits, less those that the
	 * length without its low bits counts */
	static const uint8_t ml_row[16] = { 4, 10, 14, 17, 20, 21, 22, 23, 24 };
	/* the class by the highest bit: any offset, and multiples of 4 and 8,
	 * where a bit of 1 stands for the offset 0 */
	static const uint8_t any[16] = { 4, 4, 4, 4, 4, 5, 5, 5, 6, 6, 6, 6 };
	static const uint8_t of4[16] = { 4, 4, 4, 4, 4, 5, 5, 5, 7, 7, 6, 6 };
	static const uint8_t of8[16] = { 0, 0, 0, 1, 1, 1, 2, 2, 3, 3, 3, 3 };
	static const uint8_t bits[16] = { 0, 3, 5, 9, 5, 8, 12, 8 };
	static const uint8_t shift[16] = { 0, 3, 3, 3, 0, 0, 0, 2 };
	const td_v8 one = { 1, 1, 1, 1, 1, 1, 1, 1 };
	td_v8 is8 = (td_v8)((off & 7U) == 0U);
	td_v8 is4 = (td_v8)((off & 3U) == 0U);
	td_v8 high = td_log2(off), cls, b, lb, mb, row, big, l;

	cls = (td_lookup(of8, high) & is8) | (td_lookup(of4, high) & is4 & ~is8) |
	      (td_lookup(any, high) & ~is4);
	b = td_lookup(bits, cls);
	/* less 1, the lengths of the rows of literals are powers of 2 */
	big = (td_v8)((td_v8s)ll > 2);
	lb = td_log2(ll - 1U) & big;
	l = (ll & ~big) | ((lb + 2U) & big);
	/* and match lengths from 32 on are, less 16 */
	big = (td_v8)((td_v8s)ml > 31);
	mb = (td_lookup(ml_bits, ml >> 2 & 7U) & ~big) |
	     (td_log2(ml - 16U) & big);
	ml -= 16U & big;
	/* no match is 0, which would be 4 less than the first row: 18 */
	row = td_lookup(ml_row, mb) - 8U + (ml >> mb) +
	      (22U & (td_v8)(ml == 0U));
	row += cls * TD_ML_ROWS;
	*token = row * TD_LL_ROWS + l;
	*raw = (b + mb + lb) |
	       ((off >> td_lookup(shift, cls)) |
		(ml & ((one << mb) - 1U)) << b |
		((ll - 1U) & ((one << lb) - 1U)) << (b + mb))
		       << 5;
}

#endif
