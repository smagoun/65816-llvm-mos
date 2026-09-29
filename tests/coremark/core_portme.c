// CoreMark porting layer for W65816.  See core_portme.h for config.
#include "coremark.h"
#include "core_portme.h"
#include <stdio.h>

#if VALIDATION_RUN
volatile ee_s32 seed1_volatile = 0x3415;
volatile ee_s32 seed2_volatile = 0x3415;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PERFORMANCE_RUN
volatile ee_s32 seed1_volatile = 0x0;
volatile ee_s32 seed2_volatile = 0x0;
volatile ee_s32 seed3_volatile = 0x66;
#endif
#if PROFILE_RUN
volatile ee_s32 seed1_volatile = 0x8;
volatile ee_s32 seed2_volatile = 0x8;
volatile ee_s32 seed3_volatile = 0x8;
#endif
volatile ee_s32 seed4_volatile = ITERATIONS;
volatile ee_s32 seed5_volatile = 0;

// The harness (runCoreMark.sh) owns these addresses.  Bank 2 is clear of
// the program (bank 0 and banks 4+) and of its static data (bank 0).
//   CM_TICK_ADDR  u32 emulated milliseconds, rewritten by the harness every
//                 video frame.  libc's clock() reads the ROM's VBL counter,
//                 which never moves here: bare metal runs with IRQs off.
//   CM_OUT_ADDR   CM_OUT_BYTES of captured console output, NUL-terminated;
//                 the harness checks the CRCs CoreMark prints.
#define CM_TICK_ADDR               0x025010UL
#define CM_OUT_ADDR                0x026000UL
#define CM_OUT_BYTES               0x1000u
#define GETMYTIME(_t)              (*_t = harnessTicks())
#define MYTIMEDIFF(fin, ini)       ((fin) - (ini))
#define TIMER_RES_DIVIDER          1
#define SAMPLE_TIME_IMPLEMENTATION 1
#define EE_TICKS_PER_SEC           (1000u / TIMER_RES_DIVIDER)

static CORETIMETYPE harnessTicks(void);
void                __putByte(char c);

static CORETIMETYPE start_time_val;
static CORETIMETYPE stop_time_val;
static ee_u16       outPos;


// The two 16-bit halves are read separately, so a frame boundary between
// them could pair an old low half with a new high half; re-read until the
// high half is stable.
static CORETIMETYPE harnessTicks(void) {
    volatile ee_u16 *tick = (volatile ee_u16 *)CM_TICK_ADDR;
    ee_u16           hi;
    ee_u16           lo;

    do {
        hi = tick[1];
        lo = tick[0];
    } while (hi != tick[1]);
    return ((CORETIMETYPE)hi << 16) | lo;
}


// Overrides libc's weak console hook (putchar), keeping one byte free for
// the terminating NUL the harness stops at.
void __putByte(char c) {
    volatile char *out = (volatile char *)CM_OUT_ADDR;

    if (outPos < CM_OUT_BYTES - 1u) {
        out[outPos] = c;
        outPos++;
        out[outPos] = 0;
    }
}


void start_time(void) {
    GETMYTIME(&start_time_val);
}


void stop_time(void) {
    GETMYTIME(&stop_time_val);
}


CORE_TICKS get_time(void) {
    return (CORE_TICKS)MYTIMEDIFF(stop_time_val, start_time_val);
}


secs_ret time_in_secs(CORE_TICKS ticks) {
    return ((secs_ret)ticks) / (secs_ret)EE_TICKS_PER_SEC;
}


ee_u32 default_num_contexts = 1;


void portable_init(core_portable *p, int *argc, char *argv[]) {
    (void)argc;
    (void)argv;
    // Sentinel BEFORE benchmark: 0xBEEF.  MAME can confirm we got here
    // even if CoreMark hangs mid-iteration.
    *(volatile unsigned short *)0x025000 = 0xBEEF;
    p->portable_id = 1;
}


void portable_fini(core_portable *p) {
    p->portable_id = 0;
    // Final sentinel + elapsed-tick snapshot.  CoreMark called
    // stop_time() then computed total_time before printing — we
    // pick up its captured stop_time_val.
    CORE_TICKS elapsed = get_time();
    *(volatile unsigned short *)0x025002 = (unsigned short)(elapsed & 0xFFFF);
    *(volatile unsigned short *)0x025004 = (unsigned short)((elapsed >> 16) & 0xFFFF);
    // 0xC0DE = "CoreMark completed without aborting".
    *(volatile unsigned short *)0x025000 = 0xC0DE;
}


// ee_printf is referenced from core_main.c; bridge to printf.
int ee_printf(const char *fmt, ...) {
    extern int vprintf(const char *, __builtin_va_list);
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    __builtin_va_end(ap);
    return r;
}
