# The tandem format

A block is one page of 4096 bytes. All numbers are little endian. `src/format.h` has the same in constants.

| Part | Content |
|---|---|
| Header, 4 bytes | From the low bit: literals (12 bits), sequences (10), wide sizes (1), token table (4), literal table (5) |
| Sizes | Of the first pair of sequence streams, and of the 4 pairs of literal streams if the literals are coded. 1 byte each, or 2 if "wide sizes" is set |
| Sequences | 2 pairs of streams. The second ends where the literals start |
| Literals | 4 pairs of streams up to the end of the block, or for literal table 31 the bytes as they are |

A page that would not be smaller than 4096 bytes has no block.

## Pairs of streams

A pair is two streams of bits in one piece of memory. The first is read forward from its start, the second
backward from its end, byte by byte, so one size serves for two streams. Bits are taken from the low end of each
byte. There can be bytes of 0 between the two: a stream is read 8 bytes at a time, and up to 15 bytes past its end,
which have to be in the block.

Sequence `i` is in stream `i % 4`, literal `i` in stream `i % 8`.

## Sequences

A sequence is a number of literals and then a match: a length, and an offset back into the page. It is written as

1. the code of its token, at most 10 bits, from one of 16 tables;
2. the raw bits of the offset, then those of the match length, then those of the literal length.

The token joins a row of literal lengths, a row of match lengths and an offset class: `(class * 19 + match row) * 8 +
literal row`. So with one table lookup all three are known, and how many raw bits follow.

| Literal length | 0 | 1 | 2 | 3 | 5 | 9 | 17 | 33 |
|---|---|---|---|---|---|---|---|---|
| Raw bits | 0 | 0 | 0 | 1 | 2 | 3 | 4 | 5 |

| Match length | 4 to 11 | 12, 14 | 16, 20 | 24 | 32 | 48 | 80 | 144 | 272 | none |
|---|---|---|---|---|---|---|---|---|---|---|
| Raw bits | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 | 8 | 0 |

| Offset class | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|---|
| Offsets | the last one | multiples of 8 | multiples of 8 | multiples of 8 | any | any | any | multiples of 4 |
| Raw bits | 0 | 3 | 5 | 9 | 5 | 8 | 12 | 8 |

Longer lengths take more than one sequence. A token without a code in a table is the escape code and 11 bits. The
first sequence has a literal; before it, the last offset is 1. The literals that no sequence takes are the end of
the page.

## Literals

One of 31 tables of codes with at most 10 bits, for the whole page.

## Why it is fast

- **Decompression** is split into steps, each for the whole page. Prefix codes are slow as each code has to wait for the one
  before it, so 8 streams of literals and then 4 of sequences are read in turn, and the CPU works on all at once.
  The sequence step only stores the table entry and the bits. Turning them into lengths and offsets, and checking
  them, is then done for 8 sequences at a time with AVX2.
- **Copies** of up to 16 literals and 32 bytes of match have no branch on the length. The parts of a match copy that are not
  needed read from a spare buffer, so they never wait for bytes that were only just written.
- **Compression** compares 32 bytes at the last offset once after each match, which tells where the next match at that
  offset starts and ends. If it starts at most 2 bytes on it is taken without a look at the hash table, and in memory
  most are like that. Tokens are computed for 8 sequences at a time, and streams are written 4 at a time.

## Tables

`src/tables.c` is written by `build/train` (`tools/train.cpp`), which counts what the real matcher finds in page files,
groups the pages by k-means into as many groups as there are tables, and builds the best codes of at most 10 bits for
each group. Other tables are another format.
