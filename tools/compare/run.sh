#!/bin/bash
# run.sh <seqlz source> : seqlz level 2 and tandem on pages that are made here
set -e
q=$1; w=$(mktemp -d); here=$(cd "$(dirname "$0")" && pwd); r=$here/../..
F="-w -march=x86-64-v3 -mtune=skylake -fPIC -shared -Wl,-Bsymbolic"; CC=${CC:-gcc}
bash $q/tools/gen-tables/gen-tables.sh $w/t.c -DSEQLZ_LEVELS=3
S="$q/src/seqlz_codes.c $q/src/seqlz_compress.c $q/src/seqlz_compress_literals.c $q/src/seqlz_decompress.c $q/src/seqlz_decompress_literals.c $q/src/seqlz_lengths.c $w/t.c"
for o in 2 3; do $CC $F -O$o -std=gnu11 -I$q/src -o $w/seqlz-O$o.so $S; done
$CC $F -O2 -I$r/src -o $w/tandem.so $here/glue.c $r/src/*.c
$CC -O2 -march=x86-64-v3 -w -o $w/pair $here/pair.c -ldl
python3 $here/dump.py $w
tar cf - /usr/include/linux /usr/include/x86_64-linux-gnu 2>/dev/null | head -c 4000000 > $w/headers.pages || true
cat $(command -v bash) $(command -v python3) $(command -v perl) | head -c 4800000 > $w/programs.pages
lscpu | grep -E 'Model name|L1d|L2|L3'; $CC --version | head -1
for f in $w/*.pages; do truncate -s $(( $(stat -c %s $f) / 4096 * 4096 )) $f; echo "$(basename $f .pages)"; $w/pair $f 2 25 $w/seqlz-O2.so $w/seqlz-O3.so $w/tandem.so | sed 's#/tmp/[^/]*/##'; done
