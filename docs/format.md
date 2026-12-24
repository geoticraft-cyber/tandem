# The tandem format, version 2

It has nothing in common with blocks of version 1, and there is no mark in a block that tells them apart.

A block is one page of 4096 bytes. All numbers are little endian. `src/format.h` has the same in constants.

| Part | Content |
|---|---|
| Header, 4 bytes | From the low bit: literals (12 bits), sequences (10), token table (5), literal table (5) |
| Sizes, mostly 1 to 5 bytes | How the sizes of the parts differ from what is expected, see below |
| Sequences | 2 pairs of streams. The second ends where the literals start |
| Literals | 4 pairs of streams up to the end of the block, or for literal table 31 the bytes as they are |

A page that would not be smaller than 4096 bytes has no block.

## Pages of differences

Tables of addresses or numbers that grow by the same amount have few matches, but the differences of their words have
many. So a block can be of such a page: of each 8 bytes, as a number, the ones `stride` words before are taken away, but
not from the first `stride` words. The block then has 3 more bytes in front: the stride, 1 to 8, and two of 0. No other
block starts like that, as its header would say that there are no sequences.

The compressor compares 32 words of the page with the ones before them, for each stride, and does not try both ways. Pages
without a byte of 0 in the first 128 are taken for text, and not looked at.

## Sizes

The parts of a page are mostly about as large as one would think, so only the differences are stored. A number is 1 byte
from -126 to 127, or -128 and then 2 bytes.

1. Only for coded literals: a number, the size of all literals less `literals * mean / 256`. Each literal table has a
   mean, about 1/32 bits of a literal. Raw literals have the size that the header says. The sequences have the rest of
   the block.
2. The size of the first pair of sequence streams, less half of the size of all sequences.
3. Only for coded literals: the sizes of the first 3 pairs of literal streams, each less a quarter of the size of all
   literals. The last pair has the rest.

2 and 3 are 4 values. If all are from -8 to 7 they take half a byte each, from the low bits on, plus 8. If not, all
are numbers, and a byte of -127 is in front of the first size. For raw literals, 2 always is a number.

## Pairs of streams

A pair is two streams of bits in one piece of memory. The first is read forward from its start, the second
backward from its end, byte by byte, so one size serves for two streams. Bits are taken from the low end of each
byte. There can be bytes of 0 between the two: a stream is read 8 bytes at a time, and up to 15 bytes past its end,
which have to be in the block.

Sequence `i` is in stream `i % 4`, literal `i` in stream `i % 8`.

## Sequences

A sequence is a number of literals and then a match: a length, and an offset back into the page. It is written as

1. the code of its token, at most 10 bits, from one of 32 tables;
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
- **Copies** of up to 31 literals and 31 bytes of match have no branch on the length. The parts of a match copy that are not
  needed read from a spare buffer, so they never wait for bytes that were only just written.
- **Compression** compares 32 bytes at the last offset once after each match, which tells where the next match at that
  offset starts and ends. If it starts at most 2 bytes on it is taken without a look at the hash table, and in memory
  most are like that. The next match is often in the same 32 bytes, and then does not even need another compare. After 6
  matches in a row the hash table is tried anyway, as there may be a better offset. Tokens are computed for 8 sequences at a time, and streams are written 4 at a time.

## Why it needs little memory

The compressor uses each piece of its memory for more than one step, but for the 4 KiB of a page of differences. The codes of the literals go over the hash table and
over the literals that are already looked up, and tokens and raw bits go over the sequences they come from. The streams are
written right into the block: their sizes are added up before. The two of a pair write over each other's end where they
meet, so their last 8 bytes are written again when all are done. The decompressor takes at most 256 sequences through all
steps at a time.

## Blocks that are damaged or made to do harm

- The decompressor never reads or writes outside of its buffers, whatever is in the block, and also if the block changes
  while it is read. Each step checks its input before it uses it: the sizes, the ends of the streams, the offsets, and
  that the lengths give one page.
- The compressor does not either if the page changes meanwhile. The block is then valid, but of no page there ever was.
- Neither a block nor a page ever has bytes in it that were in the scratch memory or the output buffer before.
- There is no checksum: a damaged block can give a wrong page and no error. Whoever needs to know has to store one.
- The scratch memory holds parts of the page after a call. Clear it if that matters.

## Tables

`src/tables.c` is written by `build/train` (`tools/train.cpp`), which counts what the real matcher finds in page files,
groups the pages by k-means into as many groups as there are tables, and builds the best codes of at most 10 bits for
each group. Other tables are another format.
