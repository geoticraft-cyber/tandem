# tandem

A compressor for single 4 KiB pages of memory, e.g. for zram. It has its own format and its own code, and is
written for CPUs with AVX2: whatever does not have to wait for the step before it is done for 4 or 8 streams or
sequences at once.

- **Smaller** than [seflz](https://github.com/geoticraft-cyber/seflz) 4.4 on 9 of 11 sets of pages, 2.1% on average,
  and than seqlz level 2 on all 11.
- **Faster to decompress** than seflz on 8 of 11, 9% on average.
- **Slower to compress** than seflz on 8 of 11, 3% on average.

The format can still change. No release has been made, and nothing uses it yet.

## Benchmark

tandem as the change from seflz 4.4 at its default level 2; lower is better.

| Pages | Bytes, seflz → tandem | Compress, µs | Decompress, µs |
|---|---|---|---|
| Chromium, redis, vim, rustc | 646.1 → **639.4** (-1.0%) | 4.87 → 5.01 (+2.9%) | 2.05 → 2.15 (+5.1%) |
| A compiler, awk, jq | 860.7 → **854.2** (-0.8%) | 6.37 → 6.73 (+5.5%) | 2.25 → 2.40 (+6.9%) |
| PHP, Go, gdb | 618.8 → **594.0** (-4.0%) | 4.41 → 4.55 (+3.2%) | 1.78 → 1.91 (+7.5%) |
| Python, Node | 796.6 → **759.3** (-4.7%) | 6.16 → **6.14** (-0.3%) | 2.49 → **2.17** (-12.6%) |
| Java, Ruby, Perl (trained on, see below) | 807.9 → **768.8** (-4.8%) | 5.33 → 5.57 (+4.5%) | 2.19 → **2.15** (-1.6%) |
| Mixed: memory and files | 1473.9 → **1452.8** (-1.4%) | 7.05 → **7.01** (-0.5%) | 2.78 → **2.32** (-16.7%) |
| Hard pages of Python and Node | 1810.6 → **1799.3** (-0.6%) | 9.78 → 10.23 (+4.6%) | 3.92 → **3.29** (-16.0%) |
| JSON | 1054.2 → **1018.9** (-3.3%) | 6.62 → 6.85 (+3.5%) | 3.11 → **2.40** (-22.8%) |
| Logs | 1364.5 → **1290.1** (-5.5%) | 7.60 → 8.17 (+7.5%) | 3.26 → **2.57** (-21.1%) |
| Source code | 1363.1 → 1384.4 (+1.6%) | 8.19 → 8.55 (+4.3%) | 3.50 → **2.90** (-17.3%) |
| Programs and libraries | 1795.0 → 1814.9 (+1.1%) | 8.30 → **8.24** (-0.7%) | 3.43 → **2.92** (-14.6%) |
| Mean change | -2.1% | +3.1% | -9.4% |

The others, as the mean change from seflz on the same sets: seqlz level 2 has 3.9% larger pages, compresses 4%
slower and decompresses 4% slower. lz4 has 31% to 81% larger pages and takes 3% longer to compress, but 42% less time
to decompress.

With cold caches, closer to what zram sees (6 MB of other memory are read before each page, up to 1200 pages per set),
the mean changes from seflz are +3.7% to compress and -6.3% to decompress. The worst sets for decompression are then
Java, Ruby, Perl with +17.8% and Chromium, redis, vim, rustc with +12.9%.

How: a shared cloud VM, Intel Xeon (Sapphire Rapids), one core, gcc 16, `-O2 -march=x86-64-v3 -mtune=skylake`, and
for the others the flags that are best for them. All are in one process and take turns every 64 pages in random order,
and the time of a page is its fastest pass. Nothing is measured on other CPUs, on phones or in a kernel. The pages are not
in the repository, as memory dumps can hold private data. Try it on your own:

```sh
make
build/bench pages.bin
```

The tables are trained on memory of Python, Node, Java, Ruby, Perl and other programs. Of the sets above, only the
Java, Ruby, Perl one was used for that, so its numbers say less; seflz is trained on it, too. The variants that were
tried on the way were compared on all of the sets.

## Use

```c
#include "tandem.h"

_Alignas(64) unsigned char cmem[TANDEM_COMPRESS_MEM], dmem[TANDEM_DECOMPRESS_MEM];

size_t n = tandem_compress(cmem, page, block, sizeof(block)); /* 0: store the page as it is */
int bad = tandem_decompress(dmem, block, n, page);            /* 0, or -1 for a damaged block */
```

The scratch memory is 44 KiB to compress and 12.3 KiB to decompress, on top of 209 KiB of constant tables, of which a
page needs 6 KiB to decompress. It needs gcc and a little endian CPU. Without AVX2 (`make ARCH=`) it writes the same blocks,
but is slow.

## Tests

`make test` round-trips 40000 made pages in buffers of exact size, checks that builds with AVX2, without it and with
sanitizers write the same blocks, and decompresses damaged blocks for 10 seconds. `build/roundtrip` and `build/fuzz` also take
files of pages.

[docs/format.md](docs/format.md) describes the format and why it is fast.

## License

None has been chosen yet, so all rights are reserved.
