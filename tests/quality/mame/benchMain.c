#define main unused_main
#define ITER 0
#include "../bench/bench.c"
#undef main
#define R(o,t) (*(volatile t*)(0x025000UL+(o)))
int main(void){ long r;
#ifdef FAST
 *(volatile unsigned char*)0xC036UL |= 0x80;
#endif
 R(0,unsigned)=0xA1A1; r=rp(0); R(2,unsigned)=0xA2A2; R(0x10,long)=r; R(0x14,unsigned)=0xBEEF; for(;;); }
