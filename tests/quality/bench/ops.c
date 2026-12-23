#ifdef __ORCAC__
#pragma optimize -1
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
char b[80]; volatile int i=-1234; volatile long l=12345678; volatile float f=1.7f,g=2.3f; volatile double d=1.7,e=2.3; volatile unsigned u=50000,v=7; volatile long m=77; volatile long r; volatile double rd; volatile float rf; void *volatile vp;
int main(void){int n;for(n=0;n<ITER;n++){
#if OP==0
r=i;
#elif OP==1
sprintf(b,"%d",i);
#elif OP==2
sprintf(b,"%ld",l);
#elif OP==3
sprintf(b,"hello world");
#elif OP==4
sprintf(b,"%s","hello world");
#elif OP==5
sprintf(b,"%.3f",d);
#elif OP==6
rf=f+g;
#elif OP==7
rf=f*g;
#elif OP==8
rf=f/g;
#elif OP==9
rd=d+e;
#elif OP==10
rd=d*e;
#elif OP==11
rd=d/e;
#elif OP==12
r=u/v;
#elif OP==13
r=u*v;
#elif OP==14
r=l/m;
#elif OP==15
r=l*m;
#elif OP==16
rd=sqrt(d);
#elif OP==17
rd=sin(d);
#elif OP==18
sprintf(b,"%x",i);
#elif OP==19
vp=malloc(20);free(vp);
#elif OP==20
r=i/10;
#endif
}return 0;}
