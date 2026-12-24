/* SPDX-License-Identifier: GPL-2.0-only OR MIT */
/*
 * tandem: a codec for single 4 KiB memory pages.
 */
#ifndef TANDEM_H
#define TANDEM_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* of the format: blocks of another version cannot be read, nor told apart */
#define TANDEM_VERSION 2

#define TANDEM_PAGE_SIZE 4096
/* no block is larger; a page that would be is not compressible */
#define TANDEM_BOUND 4096
/* bytes of scratch memory for each function, 64-byte aligned, any content */
#define TANDEM_COMPRESS_MEM 20672
#define TANDEM_DECOMPRESS_MEM 6336

/*
 * Compresses the page at src into dst, which has room for cap bytes. Returns
 * the size of the block, or 0 if it does not fit or is not below 4096 bytes.
 * src and dst must not overlap. mem holds parts of the page afterwards.
 */
size_t tandem_compress(void *mem, const void *src, void *dst, size_t cap);

/*
 * Decompresses a block of size bytes into the page at dst. Returns 0, or -1 if
 * the block is not valid. It never reads or writes outside of the buffers, but
 * what is in dst after -1 is not defined. There is no checksum: a damaged block
 * can also give a wrong page. src and dst must not overlap.
 */
int tandem_decompress(void *mem, const void *src, size_t size, void *dst);

#ifdef __cplusplus
}
#endif

#endif
