# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

Compared with [seqlz](https://github.com/martinus/seqlz) at level 2, on 11 sets of pages:

- **Smaller** on all 11, 12.1% on average.
- **Faster to decompress** on all 11, 30.9% on average.
- **Faster to compress** on 9, the same on JSON, and 4.0% slower on logs; 7.3% faster on average over all 11.

This is version 2. It cannot read blocks of version 1, and the format can still change. No release has been made, and
nothing uses it yet.

## Benchmark

tandem as the change from seqlz level 2; lower is better.

| Pages | Bytes, seqlz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 665.7 → **571.0** (-14.2%) | 4.81 → **4.47** (-7.1%) | 2.02 → **1.55** (-23.4%) |
| A compiler, awk, jq | 915.7 → **803.0** (-12.3%) | 6.23 → **5.90** (-5.2%) | 2.19 → **1.98** (-9.7%) |
| PHP, Go, gdb | 655.1 → **530.3** (-19.0%) | 4.18 → **3.77** (-9.7%) | 1.75 → **1.43** (-18.4%) |
| Python, Node | 835.1 → **661.7** (-20.8%) | 6.19 → **5.31** (-14.3%) | 2.56 → **1.69** (-34.0%) |
| Java, Ruby, Perl (trained on, see below) | 888.5 → **729.8** (-17.9%) | 5.51 → **5.08** (-7.7%) | 2.28 → **1.77** (-22.4%) |
| Mixed: memory and files | 1512.1 → **1386.9** (-8.3%) | 7.15 → **6.29** (-12.1%) | 2.70 → **1.72** (-36.4%) |
| Hard pages of Python and Node | 1841.3 → **1779.2** (-3.4%) | 9.94 → **9.45** (-5.0%) | 3.81 → **2.50** (-34.6%) |
| JSON | 1088.0 → **983.7** (-9.6%) | 6.33 → 6.33 (-0.1%) | 3.06 → **1.51** (-50.6%) |
| Logs | 1403.4 → **1253.6** (-10.7%) | 7.36 → 7.65 (+4.0%) | 3.27 → **1.95** (-40.4%) |
| Source code | 1394.9 → **1365.5** (-2.1%) | 8.95 → **8.20** (-8.4%) | 3.54 → **2.17** (-38.6%) |
| Programs and libraries | 1834.2 → **1569.0** (-14.5%) | 8.58 → **7.31** (-14.8%) | 3.26 → **2.22** (-31.8%) |
| Mean change | -12.1% | -7.3% | -30.9% |

lz4 has 28% to 71% larger pages than seqlz. It compresses about as fast, and needs 43% less time to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seqlz are -5.7% to compress and -21.9% to decompress. It is faster to decompress on all 11 sets, by 5%
at least, and faster to compress on all but logs, where it needs 2% more.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. Runs in which the clock of the
machine was much lower were repeated, here the ones of the compiler, PHP, Python and logs. Nothing is measured on other
CPUs, on phones or in a kernel. The pages are not in the repository, as memory dumps can hold private data. Try it on
your own:

```sh
make
build/bench pages.bin
```

The tables are trained on memory of Python, Node, Java, Ruby, Perl and other programs. Of the sets above, only the
Java, Ruby, Perl one was used for that, so its numbers say less. The variants that were tried on the way were compared
on all of the sets.

## Use

```c
#include "tandem.h"

_Alignas(64) unsigned char cmem[TANDEM_COMPRESS_MEM], dmem[TANDEM_DECOMPRESS_MEM];

size_t n = tandem_compress(cmem, page, block, sizeof(block)); /* 0: store the page as it is */
int bad = tandem_decompress(dmem, block, n, page);            /* 0, or -1 for a damaged block */
```

The scratch memory is 20.2 KiB to compress and 6.2 KiB to decompress, so it fits the first level cache, on top of
330 KiB of constant tables, of which a page needs 6 KiB to decompress. It needs gcc and a 64 bit x86 CPU
with AVX2, and does not compile for others.

For one CPU only, e.g. the Skylake ones, whose microcode makes some jumps slow, this may be a bit faster. It writes the
same blocks, but is not measured on such a CPU:

```sh
make ARCH="-march=skylake -Wa,-mbranches-within-32B-boundaries"
```

## Tests

`make test` round-trips 50000 made pages in buffers of exact size, checks that builds with other flags and with sanitizers
write the same blocks, and that no block or page depends on what was in memory before. Then it decompresses damaged
blocks for 10 seconds, and for 5 seconds works on pages and blocks that another thread writes to. `build/roundtrip` and
`build/fuzz` also take files of pages.

[docs/format.md](docs/format.md) describes the format and why it is fast.

## License

None has been chosen yet, so all rights are reserved.
