# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

Compared with [seqlz](https://github.com/martinus/seqlz) at level 2, on 11 sets of pages:

- **Smaller** on all 11, 6.2% on average.
- **Faster to decompress** on all 11, 19.5% on average. With cold caches it is slower on 2 of them, see below.
- **Faster to compress** on 7, and 0.8% to 6.3% slower on the other 4; 2.5% faster on average over all 11.

The format can still change. No release has been made, and nothing uses it yet.

## Benchmark

tandem as the change from seqlz level 2; lower is better.

| Pages | Bytes, seqlz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 665.7 → **637.6** (-4.2%) | 4.79 → **4.78** (-0.2%) | 2.00 → **1.83** (-8.7%) |
| A compiler, awk, jq | 915.7 → **852.0** (-7.0%) | 6.41 → 6.49 (+1.2%) | 2.27 → **2.22** (-2.1%) |
| PHP, Go, gdb | 655.1 → **592.6** (-9.5%) | 4.32 → 4.35 (+0.8%) | 1.81 → **1.71** (-5.8%) |
| Python, Node | 835.1 → **757.6** (-9.3%) | 6.27 → **5.93** (-5.5%) | 2.59 → **2.00** (-22.9%) |
| Java, Ruby, Perl (trained on, see below) | 888.5 → **766.6** (-13.7%) | 5.42 → **5.31** (-1.9%) | 2.22 → **1.96** (-11.8%) |
| Mixed: memory and files | 1512.1 → **1449.5** (-4.1%) | 7.38 → **6.64** (-10.0%) | 2.80 → **2.08** (-25.9%) |
| Hard pages of Python and Node | 1841.3 → **1793.9** (-2.6%) | 10.24 → **9.76** (-4.6%) | 3.95 → **2.82** (-28.7%) |
| JSON | 1088.0 → **1012.8** (-6.9%) | 6.48 → 6.69 (+3.3%) | 3.18 → **2.28** (-28.5%) |
| Logs | 1403.4 → **1284.3** (-8.5%) | 7.39 → 7.85 (+6.3%) | 3.29 → **2.45** (-25.6%) |
| Source code | 1394.9 → **1379.8** (-1.1%) | 8.99 → **8.21** (-8.8%) | 3.59 → **2.49** (-30.6%) |
| Programs and libraries | 1834.2 → **1810.7** (-1.3%) | 8.59 → **7.86** (-8.6%) | 3.35 → **2.53** (-24.5%) |
| Mean change | -6.2% | -2.5% | -19.5% |

lz4 has 28% to 71% larger pages than seqlz. It compresses about as fast, and needs 43% less time to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seqlz are -1.2% to compress and -13% to decompress. The worst set is then Chromium, redis, vim,
rustc with +10% to compress and +5% to decompress. Java, Ruby, Perl needs 6% more to decompress.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. The times of PHP, Go, gdb and of programs and
libraries are from a repeated run, as the clock of the machine was lower in the first. Nothing is measured on other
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

The scratch memory is 16.2 KiB to compress and 6.2 KiB to decompress, so it fits the first level cache, on top of 209 KiB of constant tables, of which a
page needs 6 KiB to decompress. It needs gcc and a little endian CPU. Without AVX2 (`make ARCH=`) it writes the same blocks,
but is slow.

## Tests

`make test` round-trips 50000 made pages in buffers of exact size, checks that builds with AVX2, without it and with
sanitizers write the same blocks, and decompresses damaged blocks for 10 seconds. `build/roundtrip` and `build/fuzz` also take
files of pages.

[docs/format.md](docs/format.md) describes the format and why it is fast.

## License

None has been chosen yet, so all rights are reserved.
