#define R(o,t) (*(volatile t*)(0x025000UL+(o)))
static unsigned pos;
void __putByte(char c){ ((volatile char*)0x026000UL)[pos++]=c; ((volatile char*)0x026000UL)[pos]=0; }
void prog_exit(int c){ R(0x10,int)=c; R(2,unsigned)=0xA2A2; for(;;); }
int prog_main(void);
int main(void){ ((volatile char*)0x026000UL)[0]=0; prog_exit(prog_main()); return 0; }
