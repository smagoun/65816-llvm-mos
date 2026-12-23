#ifdef __ORCAC__
#pragma optimize -1
#pragma lint 0
#define N
#else
#define N __attribute__((noinline))
#endif
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
typedef unsigned char u8; typedef unsigned int u16; typedef unsigned long u32;
#if K==1
#define NAME "sieve"
static u8 fl[4095]; N long run(int s){int i,k,c=0;for(i=0;i<4095;i++)fl[i]=1;for(i=0;i<4095;i++)if(fl[i]){int p=i+i+3;for(k=i+p;k<4095;k+=p)fl[k]=0;c++;}return c+s;}
#elif K==2
#define NAME "crc16-bitwise"
static u8 d[256]; N u16 crc(const u8*p,int n){u16 c=0xffff;int i;while(n--){c^=(u16)*p++<<8;for(i=0;i<8;i++)c=(c&0x8000)?(c<<1)^0x1021:c<<1;}return c;} long run(int s){int i;for(i=0;i<256;i++)d[i]=i*7+s;return crc(d,256);}
#elif K==3
#define NAME "crc32-table"
static u32 t[256]; static u8 d[512]; N u32 crc(const u8*p,int n){u32 c=0xffffffffUL;while(n--)c=t[(c^*p++)&255]^(c>>8);return ~c;} long run(int s){int i,j;if(!t[1])for(i=0;i<256;i++){u32 c=i;for(j=0;j<8;j++)c=(c&1)?0xedb88320UL^(c>>1):c>>1;t[i]=c;}for(i=0;i<512;i++)d[i]=i+s;return crc(d,512);}
#elif K==4
#define NAME "matmul-16x16"
static int a[16][16],b[16][16],c[16][16]; N void mm(void){int i,j,k;for(i=0;i<16;i++)for(j=0;j<16;j++){int s=0;for(k=0;k<16;k++)s+=a[i][k]*b[k][j];c[i][j]=s;}} long run(int s){int i,j;for(i=0;i<16;i++)for(j=0;j<16;j++){a[i][j]=i+j+s;b[i][j]=i-j;}mm();return c[3][5]+(long)c[15][15];}
#elif K==5
#define NAME "quicksort-int"
static int a[256]; N void qs(int*v,int l,int r){int i=l,j=r,p=v[(l+r)/2],t;do{while(v[i]<p)i++;while(v[j]>p)j--;if(i<=j){t=v[i];v[i]=v[j];v[j]=t;i++;j--;}}while(i<=j);if(l<j)qs(v,l,j);if(i<r)qs(v,i,r);} long run(int s){u16 x=1234+s;int i;for(i=0;i<256;i++){x=x*25173u+13849u;a[i]=(int)(x>>1);}qs(a,0,255);return a[0]+(long)a[128]+a[255];}
#elif K==6
#define NAME "string-ops-C"
static char b1[80],b2[80]; N int sl(const char*s){const char*p=s;while(*p)p++;return (int)(p-s);} N void sc(char*d,const char*s){while((*d++=*s++)!=0);} N int cmp(const char*a,const char*b){while(*a&&*a==*b){a++;b++;}return *a-*b;} N void rev(char*s){int i=0,j=sl(s)-1;while(i<j){char t=s[i];s[i++]=s[j];s[j--]=t;}} long run(int s){sc(b1,"The quick brown fox jumps over the lazy dog 0123456789");b1[3]='a'+(s&7);sc(b2,b1);rev(b2);rev(b2);return sl(b2)*10L+cmp(b1,b2)+b2[3];}
#elif K==7
#define NAME "fib-recursive"
N int fib(int n){return n<2?n:fib(n-1)+fib(n-2);} long run(int s){return fib(15)+s;}
#elif K==8
#define NAME "linked-list"
struct nd{struct nd*next;int key;long val;}; static struct nd p[200]; N long walk(struct nd*n,int k){long s=0;while(n){if(n->key!=k)s+=n->val;n=n->next;}return s;} N struct nd*revl(struct nd*n){struct nd*r=0;while(n){struct nd*t=n->next;n->next=r;r=n;n=t;}return r;} long run(int s){int i;for(i=0;i<200;i++){p[i].next=i<199?&p[i+1]:0;p[i].key=i;p[i].val=i*3L+s;}return walk(revl(p),7);}
#elif K==9
#define NAME "particles-struct"
struct P{int x,y,vx,vy;u8 on,c;}; static struct P p[64]; N void step(struct P*q,int n){int i;for(i=0;i<n;i++,q++){if(!q->on)continue;q->x+=q->vx;q->y+=q->vy;q->vy+=3;if(q->x<0||q->x>=5120)q->vx=-q->vx;if(q->y>=3200){q->y=3199;q->vy=-(q->vy>>1);}}} long run(int s){int i;long t=0;for(i=0;i<64;i++){p[i].x=i*70;p[i].y=i*20+s;p[i].vx=i-32;p[i].vy=i&7;p[i].on=i%5!=0;}for(i=0;i<8;i++)step(p,64);for(i=0;i<64;i++)t+=p[i].x+p[i].y;return t;}
#elif K==10
#define NAME "mul-div-16"
N u16 md(u16 a,u16 b){return a*b+a/b+a%b;} long run(int s){long t=0;int i;for(i=1;i<200;i++)t+=md(12345+s+i*99,i*5);return t;}
#elif K==11
#define NAME "mul-div-32"
N u32 md(u32 a,u32 b){return a*b+a/b+a%b;} long run(int s){u32 t=0;int i;for(i=1;i<100;i++)t+=md(1234567UL+s+i*9999L,i*77L);return (long)t;}
#elif K==12
#define NAME "long-arith"
N u32 xs(u32 x,int n){while(n--){x^=x<<13;x^=x>>17;x^=x<<5;}return x;} long run(int s){return (long)xs(2463534242UL+s,300);}
#elif K==13
#define NAME "blit-masked"
static u8 scr[160*20],spr[16*16],msk[16*16]; N void blit(u8*d,const u8*s,const u8*m,int w,int h){int x;while(h--){for(x=0;x<w;x++)d[x]=(d[x]&m[x])|s[x];d+=160;s+=w;m+=w;}} long run(int s){int i;for(i=0;i<256;i++){spr[i]=i;msk[i]=~i;}for(i=0;i<4;i++)blit(scr+i*30+s,spr,msk,16,16);return scr[165]+scr[2500]*3L;}
#elif K==14
#define NAME "switch-vm"
static const u8 code[]={1,10,2,3,1,5,4,3,5,6,7,8}; N int vm(int n){int a=0,b=1;while(n>0){const u8*pc=code;for(;;){switch(*pc++){case 1:b=*pc++;break;case 2:a+=b;break;case 3:a^=0x55;break;case 4:a-=b;break;case 5:a<<=1;break;case 6:a=(a>>3)&0x7ff;break;case 7:n--;break;default:goto nx;}}nx:;}return a;} long run(int s){return vm(100)+s;}
#elif K==15
#define NAME "bubble-sort"
static int a[60]; N void bs(int*v,int n){int i,j;for(i=0;i<n-1;i++)for(j=0;j<n-1-i;j++)if(v[j]>v[j+1]){int t=v[j];v[j]=v[j+1];v[j+1]=t;}} long run(int s){int i;for(i=0;i<60;i++)a[i]=(i*37+s)%101;bs(a,60);return a[0]+a[30]*100L;}
#elif K==16
#define NAME "memcpy-memset-lib"
static char a[2000],b[2000]; long run(int s){memset(a,s+1,2000);memcpy(b,a,2000);a[7]=3;return memcmp(a,b,2000)!=0;}
#elif K==17
#define NAME "float-mandel"
N int it(float cr,float ci){float x=0,y=0;int n=0;while(n<16){float x2=x*x,y2=y*y;if(x2+y2>4.0f)break;y=(x+x)*y+ci;x=x2-y2+cr;n++;}return n;} long run(int s){int i;long t=0;for(i=0;i<12;i++)t+=it(-2.0f+i*0.25f,0.4f);return t+s;}
#elif K==18
#define NAME "double-arith"
N double f(double x,int n){double s=1,t=1;int i;for(i=1;i<n;i++){t=t*x/i;s+=t;}return s;} long run(int s){return (long)(f(1.5,20)*10000)+s;}
#elif K==19
#define NAME "sprintf"
static char b[60]; long run(int s){sprintf(b,"%d %5u %lx %s %c",-1234+s,567u,0x12abcdUL,"text",'q');return strlen(b);}
#elif K==20
#define NAME "bitcount-u32"
N int pc(u32 x){int c=0;while(x){x&=x-1;c++;}return c;} long run(int s){int i;long t=0;for(i=0;i<40;i++)t+=pc(0x12345678UL*(i+1)+s);return t;}
#endif
volatile long sink; typedef long (*RF)(int); static volatile RF rp=run; int main(int argc,char**argv){int i;long r=0;for(i=0;i<ITER;i++)r+=rp(i&3);sink=r;
#ifdef CHECK
printf("%s %ld\n",NAME,r);
#endif
return 0;}
