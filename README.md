# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

Compared with [seqlz](https://github.com/martinus/seqlz) at level 2, on 11 sets of pages:

- **Smaller** on all 11, 12.0% on average.
- **Faster to decompress** on all 11, 30.5% on average.
- **Faster to compress** on all 11, 8.5% on average, but only 1% to 2% on JSON and logs.

This is version 2. It cannot read blocks of version 1, and the format can still change. No release has been made, and
nothing uses it yet.

## Benchmark

tandem as the change from seqlz level 2; lower is better.

| Pages | Bytes, seqlz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 665.7 → **571.9** (-14.1%) | 4.84 → **4.48** (-7.4%) | 2.04 → **1.59** (-22.2%) |
| A compiler, awk, jq | 915.7 → **804.2** (-12.2%) | 6.44 → **6.03** (-6.3%) | 2.30 → **2.08** (-9.5%) |
| PHP, Go, gdb | 655.1 → **530.8** (-19.0%) | 4.29 → **3.82** (-11.0%) | 1.80 → **1.48** (-17.8%) |
| Python, Node | 835.1 → **661.9** (-20.7%) | 6.45 → **5.50** (-14.7%) | 2.69 → **1.83** (-31.8%) |
| Java, Ruby, Perl (trained on, see below) | 888.5 → **731.5** (-17.7%) | 5.53 → **5.00** (-9.6%) | 2.28 → **1.77** (-22.4%) |
| Mixed: memory and files | 1512.1 → **1387.0** (-8.3%) | 7.46 → **6.49** (-13.1%) | 2.89 → **1.83** (-36.7%) |
| Hard pages of Python and Node | 1841.3 → **1779.6** (-3.4%) | 10.13 → **9.63** (-4.9%) | 3.90 → **2.56** (-34.4%) |
| JSON | 1088.0 → **979.7** (-10.0%) | 6.42 → **6.36** (-1.1%) | 3.15 → **1.57** (-50.3%) |
| Logs | 1403.4 → **1257.6** (-10.4%) | 7.29 → **7.16** (-1.8%) | 3.26 → **1.95** (-40.3%) |
| Source code | 1394.9 → **1364.7** (-2.2%) | 8.96 → **8.17** (-8.8%) | 3.61 → **2.22** (-38.5%) |
| Programs and libraries | 1834.2 → **1570.1** (-14.4%) | 8.65 → **7.35** (-15.0%) | 3.37 → **2.31** (-31.3%) |
| Mean change | -12.0% | -8.5% | -30.5% |

lz4 has 28% to 71% larger pages than seqlz. It compresses about as fast, and needs 43% less time to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seqlz are -6.6% to compress and -21.0% to decompress. It is faster on all 11 sets, by 3% at
least to compress and 8% to decompress.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. Runs in which the clock of the
machine was much lower were repeated. Nothing is measured on other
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
blocks for 10 seconds, and for 5 seconds each works on pages and blocks that another thread writes to, and on pages that
change at the worst times. `build/roundtrip` and `build/fuzz` also take files of pages.

[docs/format.md](docs/format.md) describes the format and why it is fast.

## License and authors

[GPL-2.0-only](LICENSE-GPL-2.0) or [MIT](LICENSE-MIT), whichever you prefer: the first is the license of the Linux
kernel, and with the second it can be part of about everything else.

The lead developer is the owner of this repository. Claude Opus 5.6, an AI model by Anthropic, is co-developer and wrote
much of the code.
