#include <string.h>
#include "tandem.h"
unsigned seqlz_compress_block(void*st,const void*s,void*d,unsigned cap,unsigned lv){(void)lv;unsigned n=(unsigned)tandem_compress(st,s,d,cap);if(!n){memcpy(d,s,4096);return 4096;}return n;}
int seqlz_decompress(const void*s,unsigned n,void*d,void*w){if(n==4096){memcpy(d,s,4096);return 0;}return tandem_decompress(w,s,n,d);}
