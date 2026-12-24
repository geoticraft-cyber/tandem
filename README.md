# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

Compared with [seqlz](https://github.com/martinus/seqlz) at level 2, on 11 sets of pages:

- **Smaller** on all 11, 11.0% on average.
- **Faster to decompress** on all 11, 23.7% on average.
- **Faster to compress** on 9, and 0.9% to 4.4% slower on JSON and logs; 7.3% faster on average over all 11.

The format can still change. No release has been made, and nothing uses it yet.

## Benchmark

tandem as the change from seqlz level 2; lower is better.

| Pages | Bytes, seqlz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 665.7 → **574.0** (-13.8%) | 4.79 → **4.43** (-7.6%) | 2.01 → **1.61** (-19.8%) |
| A compiler, awk, jq | 915.7 → **805.0** (-12.1%) | 6.42 → **6.08** (-5.4%) | 2.29 → **2.15** (-6.1%) |
| PHP, Go, gdb | 655.1 → **533.6** (-18.5%) | 4.34 → **3.91** (-9.8%) | 1.83 → **1.56** (-14.6%) |
| Python, Node | 835.1 → **672.9** (-19.4%) | 6.41 → **5.52** (-13.9%) | 2.67 → **1.87** (-30.0%) |
| Java, Ruby, Perl (trained on, see below) | 888.5 → **738.3** (-16.9%) | 5.58 → **5.14** (-8.0%) | 2.31 → **1.87** (-19.0%) |
| Mixed: memory and files | 1512.1 → **1399.9** (-7.4%) | 7.45 → **6.55** (-12.1%) | 2.83 → **2.02** (-28.6%) |
| Hard pages of Python and Node | 1841.3 → **1792.6** (-2.6%) | 10.36 → **9.85** (-4.9%) | 4.01 → **2.86** (-28.7%) |
| JSON | 1088.0 → **1012.8** (-6.9%) | 6.52 → 6.58 (+0.9%) | 3.24 → **2.31** (-28.9%) |
| Logs | 1403.4 → **1284.3** (-8.5%) | 7.45 → 7.78 (+4.4%) | 3.37 → **2.50** (-25.8%) |
| Source code | 1394.9 → **1379.8** (-1.1%) | 9.02 → **8.24** (-8.7%) | 3.65 → **2.51** (-31.2%) |
| Programs and libraries | 1834.2 → **1576.1** (-14.1%) | 8.76 → **7.45** (-15.1%) | 3.44 → **2.47** (-28.2%) |
| Mean change | -11.0% | -7.3% | -23.7% |

lz4 has 28% to 71% larger pages than seqlz. It compresses about as fast, and needs 43% less time to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seqlz are -5.6% to compress and -19% to decompress. It is faster to decompress on all 11 sets, by 7%
at least, and needs about 1% more to compress JSON and logs.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. Runs in which the clock of the
machine was much lower were repeated, here the ones of Python, Node. Nothing is measured on other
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
209 KiB of constant tables, of which a page needs 6 KiB to decompress. It needs gcc and a little endian CPU. Without AVX2 (`make ARCH=`) it writes the same blocks,
but is slow.

For one CPU only, e.g. the Skylake ones, whose microcode makes some jumps slow, this may be a bit faster. It writes the
same blocks, but is not measured on such a CPU:

```sh
make ARCH="-march=skylake -Wa,-mbranches-within-32B-boundaries"
```

## Tests

`make test` round-trips 50000 made pages in buffers of exact size, checks that builds with AVX2, without it and with
sanitizers write the same blocks, and decompresses damaged blocks for 10 seconds. `build/roundtrip` and `build/fuzz` also take
files of pages.

[docs/format.md](docs/format.md) describes the format and why it is fast.

## License

None has been chosen yet, so all rights are reserved.
