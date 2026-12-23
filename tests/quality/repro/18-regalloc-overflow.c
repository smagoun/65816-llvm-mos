/* O1+: compile fails with "ran out of registers" (fuzz seed 60047, reduced). -mllvm -regalloc=basic is the workaround. */
#include <stdio.h>
static char buf[40];
static void out(unsigned long long v){sprintf(buf,"%08lx%08lx\n",(unsigned long)(v>>32),(unsigned long)v);}
static unsigned long g0=63UL;
volatile int g1=40;
static long g3=320L;
signed char a2[16]={1,2,3};
__attribute__((noinline)) static unsigned int f0(long p0,long p1){
 unsigned int v1=128U;
 for(unsigned int i3=0;i3<3;i3+=1){
  g3=((p1<10L)?(v1/g0):(g1|256));
  if(((a2[(1000UL)&15]>>((g0)&15))<(4U-2147483647L))){
  }else{
   g0=((8L!=p0)?(320>>1):((-63)|p0));
  }
 }
 g3|=((p0^0L)-(512^a2[(p1)&15]));
}
int main(void){
 out(f0((-8L),56832500L));
 out(f0(128L,(-255L)));
 out(g3); printf("PASS\n"); return 0;
}
