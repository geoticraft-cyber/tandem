# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

Compared with [seqlz](https://github.com/martinus/seqlz) at level 2, on 11 sets of pages:

- **Smaller** on all 11, 6.2% on average.
- **Faster to decompress** on 8, and 0.3% to 2% slower on the other 3; 15.7% faster on average over all 11.
- **Faster to compress** on 7, and 0.7% to 6.3% slower on the other 4; 2.4% faster on average over all 11.

The format can still change. No release has been made, and nothing uses it yet.

## Benchmark

tandem as the change from seqlz level 2; lower is better.

| Pages | Bytes, seqlz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 665.7 → **637.7** (-4.2%) | 4.94 → **4.93** (-0.1%) | 2.09 → 2.11 (+1.1%) |
| A compiler, awk, jq | 915.7 → **852.0** (-7.0%) | 6.60 → 6.64 (+0.7%) | 2.35 → 2.39 (+2.0%) |
| PHP, Go, gdb | 655.1 → **592.6** (-9.5%) | 4.44 → 4.50 (+1.4%) | 1.88 → 1.88 (+0.3%) |
| Python, Node | 835.1 → **757.6** (-9.3%) | 6.43 → **6.07** (-5.6%) | 2.68 → **2.15** (-19.9%) |
| Java, Ruby, Perl (trained on, see below) | 888.5 → **766.6** (-13.7%) | 5.64 → **5.48** (-3.0%) | 2.32 → **2.14** (-8.0%) |
| Mixed: memory and files | 1512.1 → **1449.5** (-4.1%) | 7.53 → **6.82** (-9.4%) | 2.91 → **2.23** (-23.3%) |
| Hard pages of Python and Node | 1841.3 → **1793.9** (-2.6%) | 10.38 → **9.91** (-4.5%) | 4.03 → **3.01** (-25.3%) |
| JSON | 1088.0 → **1012.8** (-6.9%) | 6.55 → 6.80 (+3.9%) | 3.26 → **2.37** (-27.4%) |
| Logs | 1403.4 → **1284.3** (-8.5%) | 7.51 → 7.98 (+6.3%) | 3.38 → **2.54** (-24.7%) |
| Source code | 1394.9 → **1379.8** (-1.1%) | 9.06 → **8.35** (-7.9%) | 3.68 → **2.68** (-27.2%) |
| Programs and libraries | 1834.2 → **1810.7** (-1.3%) | 8.73 → **8.00** (-8.4%) | 3.42 → **2.71** (-20.7%) |
| Mean change | -6.2% | -2.4% | -15.7% |

lz4 has 28% to 71% larger pages than seqlz. It compresses about as fast, and needs 43% less time to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seqlz are -1.5% to compress and -11% to decompress. The worst set is then Chromium, redis, vim,
rustc with +8.5% to compress and +6% to decompress.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. The times of JSON are from a second run, as
other work on the machine disturbed the first. Nothing is measured on other CPUs, on phones or in a kernel. The pages are not
in the repository, as memory dumps can hold private data. Try it on your own:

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
