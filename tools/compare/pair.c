#define _GNU_SOURCE
#include <dlfcn.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <x86intrin.h>
typedef unsigned (*cf)(void*,const void*,void*,unsigned,unsigned);typedef int(*df)(const void*,unsigned,void*,void*);
int main(int c,char**v){/* pages level passes so... */cpu_set_t s;CPU_ZERO(&s);CPU_SET(2,&s);sched_setaffinity(0,sizeof s,&s);
int nv=c-4;int lv=atoi(v[2]),ps=atoi(v[3]);cf C[16];df D[16];for(int i=0;i<nv;i++){void*h=dlopen(v[4+i],RTLD_NOW|RTLD_LOCAL);if(!h){puts(dlerror());return 1;}C[i]=(cf)dlsym(h,"seqlz_compress_block");D[i]=(df)dlsym(h,"seqlz_decompress");}
FILE*f=fopen(v[1],"rb");fseek(f,0,SEEK_END);int n=ftell(f)/4096;rewind(f);uint8_t*p=malloc(n*4096L);if(fread(p,4096,n,f)!=n)return 1;
uint8_t*z=malloc((long)nv*n*4200);unsigned*l=malloc(nv*n*4L);uint64_t*mc=malloc(nv*n*8L),*md=malloc(nv*n*8L);memset(mc,255,nv*n*8L);memset(md,255,nv*n*8L);
static _Alignas(64) uint8_t st[131072],w[32768],d[8192],o[4096];unsigned a;
for(int i=0;i<n;i++)for(int k=0;k<nv;k++){unsigned m=l[k*n+i]=C[k](st,p+i*4096L,d,8192,lv);if(m>4200)return 2;memcpy(z+(long)(k*(long)n+i)*4200,d,m);if(D[k](d,m,o,w)||memcmp(o,p+i*4096L,4096)){printf("BAD %d %d\n",k,i);return 1;}}
/* blocks of 64 pages per version, so each version's predictors and caches are its own */
uint64_t rs=0x9e3779b97f4a7c15ULL;int nb=(n+63)/64;for(int r=0;r<ps;r++)for(int bb=0;bb<nb;bb++){int o_[16];for(int q=0;q<nv;q++)o_[q]=q;for(int q=nv-1;q>0;q--){rs=rs*6364136223846793005ULL+1442695040888963407ULL;int j=(int)((rs>>33)%(q+1)),t=o_[q];o_[q]=o_[j];o_[j]=t;}for(int q=0;q<nv;q++){int k=o_[q],b=(int)((bb+(long)k*nb/nv+k)%nb)*64,e=b+64<n?b+64:n;
for(int i=b;i<e;i++){uint64_t t=__rdtscp(&a);C[k](st,p+i*4096L,d,8192,lv);t=__rdtscp(&a)-t;if(t<mc[k*n+i])mc[k*n+i]=t;}
for(int i=b;i<e;i++){uint64_t t=__rdtscp(&a);D[k](z+(long)(k*(long)n+i)*4200,l[k*n+i],o,w);t=__rdtscp(&a)-t;if(t<md[k*n+i])md[k*n+i]=t;}}}
double b0=0,b1=0,b2=0;for(int k=0;k<nv;k++){double x=0,y=0,q=0;for(int i=0;i<n;i++)x+=mc[k*n+i]/2100.,y+=md[k*n+i]/2100.,q+=l[k*n+i];x/=n;y/=n;q/=n;if(!k)b0=q,b1=x,b2=y;printf("  %-34s %7.1f B %+5.1f%%  comp %.3f %+5.1f%%  dec %.3f %+5.1f%%\n",v[4+k],q,100*q/b0-100,x,100*x/b1-100,y,100*y/b2-100);}}
