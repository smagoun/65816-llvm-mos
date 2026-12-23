#include <stdio.h>
volatile unsigned int g4=255U; int m2; static int g5=(-32767); int n5;
__attribute__((noinline)) void f1(void){
 signed char v11=4;
 for(unsigned long i13=9;i13!=0;i13--){
  switch(((g4-65535U))&7){
   case 5:
   case 7:
   v11=(g5%(-32));
   case 2:
   case 3:
   g5^=(v11>>15);
   break;
   case 0:
   m2=((31UL>=v11)?1024:65535U);
   case 1:
   v11-=3;
   break;
   case 4:
   v11=(31U*63U);
  }
 }
}
int main(void){ f1(); unsigned r = m2; printf("%s got=%u want 65535\n", r == 65535U ? "PASS" : "FAIL", r); return r != 65535U; }
