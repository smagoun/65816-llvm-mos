/* Array loops of many shapes, run with W65_BENCH=loops.c bench.py: cycles per call of f, by K. */
#include <stdio.h>
/* Called through a pointer no pass sees through, so that arguments stay arguments. */
#define N __attribute__((noinline,used))
typedef unsigned char u8; typedef unsigned int u16; typedef unsigned long u32;
u8 a8[300], b8[300], c8[300], g8[20][32];
int a16[300], b16[300], c16[300], g16[20][20];
long a32[300], b32[300];
struct S { int x, y; u8 on; long v; };
struct S st[60];
#if K==1
#define NAME "copy bytes, pointers"
N int f(u8*d,const u8*s,int n){int i;for(i=0;i<n;i++)d[i]=s[i];return 0;}
#define CALL fp(a8,b8,200)
#elif K==2
#define NAME "copy ints, pointers"
N int f(int*d,const int*s,int n){int i;for(i=0;i<n;i++)d[i]=s[i];return 0;}
#define CALL fp(a16,b16,200)
#elif K==3
#define NAME "a[i] = b[i] + c[i], pointers"
N int f(int*d,const int*s,const int*t,int n){int i;for(i=0;i<n;i++)d[i]=s[i]+t[i];return 0;}
#define CALL fp(a16,b16,c16,200)
#elif K==4
#define NAME "a[i] = b[i] + c[i], globals"
N int f(int n){int i;for(i=0;i<n;i++)a16[i]=b16[i]+c16[i];return 0;}
#define CALL fp(200)
#elif K==5
#define NAME "dot product, pointers"
N int f(const int*s,const int*t,int n){int i,r=0;for(i=0;i<n;i++)r+=s[i]^t[i];return r;}
#define CALL fp(b16,c16,200)
#elif K==6
#define NAME "find a byte, global"
N int f(int c){int i;for(i=0;i<300;i++)if(b8[i]==c)return i;return -1;}
#define CALL fp(299)
#elif K==7
#define NAME "2-D fill, global"
N int f(int c){int i,j;for(i=0;i<20;i++)for(j=0;j<32;j++)g8[i][j]=i^j^c;return 0;}
#define CALL fp(3)
#elif K==8
#define NAME "2-D column sums, global"
N int f(int c){int i,j,s=0;for(j=0;j<20;j++)for(i=0;i<20;i++)s+=g16[i][j]^c;return s;}
#define CALL fp(3)
#elif K==9
#define NAME "neighbours b[i-1]+b[i+1], global"
N int f(int n){int i;for(i=1;i<n-1;i++)a16[i]=b16[i-1]+b16[i+1];return 0;}
#define CALL fp(200)
#elif K==10
#define NAME "reverse in place, global"
N int f(int n){int i=0,j=n-1;while(i<j){u8 t=a8[i];a8[i++]=a8[j];a8[j--]=t;}return 0;}
#define CALL fp(200)
#elif K==11
#define NAME "struct array, global"
N int f(int n){int i;for(i=0;i<n;i++)if(st[i].on)st[i].x+=st[i].y;else st[i].y++;return 0;}
#define CALL fp(60)
#elif K==12
#define NAME "long array sum, global"
N long f(int n){int i;long s=0;for(i=0;i<n;i++)s+=a32[i];return s;}
#define CALL fp(200)
#elif K==13
#define NAME "histogram, global"
N int f(int n){int i;for(i=0;i<n;i++)a16[b8[i]]++;return 0;}
#define CALL fp(200)
#elif K==14
#define NAME "step by a variable, global"
N int f(int p){int i,s=0;for(i=0;i<300;i+=p)s+=a16[i];return s;}
#define CALL fp(2)
#elif K==15
#define NAME "bytes into ints, globals"
N int f(int n){int i;for(i=0;i<n;i++)a16[i]=b8[i];return 0;}
#define CALL fp(200)
#elif K==16
#define NAME "insertion sort, global"
N int f(int n){int i,j;for(i=0;i<n;i++)a16[i]=(i*37)&63;for(i=1;i<n;i++){int v=a16[i];for(j=i;j>0&&a16[j-1]>v;j--)a16[j]=a16[j-1];a16[j]=v;}return 0;}
#define CALL fp(40)
#elif K==17
#define NAME "blend 4 arrays, pointers"
N int f(u8*d,const u8*s,const u8*m,const u8*t,int n){int i;for(i=0;i<n;i++)d[i]=(s[i]&m[i])|(t[i]&~m[i]);return 0;}
#define CALL fp(a8,b8,c8,g8[1],200)
#elif K==18
#define NAME "copy while less, pointers"
N int f(u8*d,const u8*s,u16 n){u16 i;for(i=0;i<n&&s[i]!=9;i++)d[i]=s[i];return i;}
#define CALL fp(a8,b8,200)
#elif K==19
#define NAME "copy with a call, pointers"
N int h(int x){return x+1;} N int f(int*d,const int*s,int n){int i;for(i=0;i<n;i++)d[i]=h(s[i]);return 0;}
#define CALL fp(a16,b16,200)
#elif K==20
#define NAME "long index, global"
N int f(long n){long i;int s=0;for(i=0;i<n;i++)s+=b8[i];return s;}
#define CALL fp(200)
#elif K==21
#define NAME "copy rows, pointers"
N int f(u8*d,const u8*s,int w,int n){int x;while(n--){for(x=0;x<w;x++)d[x]=s[x];d+=32;s+=32;}return 0;}
#define CALL fp(g8[0],g8[8],16,8)
#elif K==22
#define NAME "find a pair, pointers"
N int f(const int*s,const int*t,int n){int i;for(i=0;i<n;i++)if(s[i]!=t[i])return i;return -1;}
#define CALL fp(b16,b16,200)
#elif K==23
#define NAME "prefix sums, global"
N int f(int n){int i;for(i=1;i<n;i++)a16[i]+=a16[i-1];return 0;}
#define CALL fp(200)
#elif K==24
#define NAME "three arrays of three sizes, globals"
N int f(int n){int i;for(i=0;i<n;i++)a32[i]=b16[i]+(long)b8[i];return 0;}
#define CALL fp(200)
#endif
volatile long sink; volatile int iter=ITER; /* read at run time: the same code for any count */
 static __typeof__(f) *volatile fp=f;
int main(void){int i;long r=0;u16 h=0;
for(i=0;i<300;i++){a8[i]=i*3;b8[i]=i*7&15;if(b8[i]==9)b8[i]=8;c8[i]=~i;a16[i]=i*5;b16[i]=i*11;c16[i]=i^99;a32[i]=i*70001L;}
for(i=0;i<60;i++){st[i].x=i;st[i].y=i*2;st[i].on=i&1;}
for(i=0;i<iter;i++)r+=CALL;
sink=r;
#ifdef CHECK
for(i=0;i<300;i++)h=h*31+a8[i]+a16[i]+(u16)a32[i];
for(i=0;i<640;i++)h=h*31+((u8*)g8)[i];
for(i=0;i<60;i++)h=h*31+st[i].x+st[i].y;
printf("%ld %u\n",r,h);
#endif
return 0;}
