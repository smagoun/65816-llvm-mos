// sprintf to buffers outside bank 0.  A GS/OS program, built and linked as
// farData.c (there).  Prints "ok" or the checks that failed.
//
// Before: sprintf's "no limit" was the pointer $00FFFF, below any buffer in
// another bank, so it wrote nothing (and returned the right length).
#include <stdio.h>
#include <string.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

static char nearBuf[16];
__attribute__((section(".bss.far.farBuf"))) static char farBuf[16];

int main(void) {
    char stackBuf[16];
    int bad = 0;
    if (sprintf(nearBuf, "%d-%s", 12, "ab") != 5 || strcmp(nearBuf, "12-ab")) { printf("near\n"); bad++; }
    if (sprintf(farBuf, "%d-%s", 12, "ab") != 5 || strcmp(farBuf, "12-ab")) { printf("far\n"); bad++; }
    if (sprintf(stackBuf, "%d-%s", 12, "ab") != 5 || strcmp(stackBuf, "12-ab")) { printf("stack\n"); bad++; }
    if (!bad) printf("ok\n");
    return bad;
}
