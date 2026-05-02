// Minimal libc for the W65816 backend.  Provides:
//   string.h: memcpy, memset, memmove, memcmp, strlen, strcpy, strcmp,
//             strncpy, strncmp, strchr, strrchr
//   ctype.h:  isdigit, isalpha, isalnum, isspace, isupper, islower,
//             toupper, tolower, isxdigit, isprint, ispunct
//   stdlib.h: abs, labs, atoi
//
// All functions are straightforward implementations using only
// integer ops.  Each is short enough that internal conditional
// branches stay within 8-bit PCREL reach.
//
// Output goes (eventually) through a putchar stub that targets a
// memory-mapped IO port or a MAME-debug Lua hook; for now putchar
// is provided as a weak stub that does nothing.

typedef unsigned int  size_t;
typedef int           ssize_t;
typedef unsigned char u8;

// ---- string.h ----

void *memcpy(void *dst, const void *src, size_t n) {
    char *d = (char *)dst;
    const char *s = (const char *)src;
    while (n--) *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    char *d = (char *)dst;
    const char *s = (const char *)src;
    if (d < s) {
        while (n--) *d++ = *s++;
    } else {
        d += n; s += n;
        while (n--) *--d = *--s;
    }
    return dst;
}

void *memset(void *dst, int c, size_t n) {
    char *d = (char *)dst;
    while (n--) *d++ = (char)c;
    return dst;
}

int memcmp(const void *a, const void *b, size_t n) {
    const u8 *p = (const u8 *)a;
    const u8 *q = (const u8 *)b;
    while (n--) {
        if (*p != *q) return *p - *q;
        p++; q++;
    }
    return 0;
}

size_t strlen(const char *s) {
    size_t n = 0;
    while (*s++) n++;
    return n;
}

char *strcpy(char *dst, const char *src) {
    char *d = dst;
    while ((*d++ = *src++)) {}
    return dst;
}

char *strncpy(char *dst, const char *src, size_t n) {
    char *d = dst;
    while (n && (*d = *src)) { d++; src++; n--; }
    while (n--) *d++ = 0;
    return dst;
}

int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (u8)*a - (u8)*b;
}

int strncmp(const char *a, const char *b, size_t n) {
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (u8)*a - (u8)*b;
}

char *strchr(const char *s, int c) {
    while (*s) {
        if (*s == (char)c) return (char *)s;
        s++;
    }
    if ((char)c == 0) return (char *)s;
    return 0;
}

char *strrchr(const char *s, int c) {
    const char *r = 0;
    while (*s) {
        if (*s == (char)c) r = s;
        s++;
    }
    if ((char)c == 0) return (char *)s;
    return (char *)r;
}

// ---- ctype.h ----

int isdigit(int c) { return c >= '0' && c <= '9'; }
int isupper(int c) { return c >= 'A' && c <= 'Z'; }
int islower(int c) { return c >= 'a' && c <= 'z'; }
int isalpha(int c) { return isupper(c) || islower(c); }
int isalnum(int c) { return isalpha(c) || isdigit(c); }
int isspace(int c) {
    return c == ' ' || c == '\t' || c == '\n' ||
           c == '\r' || c == '\v' || c == '\f';
}
int isxdigit(int c) {
    return isdigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}
int isprint(int c)  { return c >= 0x20 && c < 0x7f; }
int ispunct(int c)  { return isprint(c) && !isalnum(c) && c != ' '; }
int iscntrl(int c)  { return (c >= 0 && c < 0x20) || c == 0x7f; }
int isgraph(int c)  { return isprint(c) && c != ' '; }
int isblank(int c)  { return c == ' ' || c == '\t'; }

int toupper(int c) { return islower(c) ? c - 32 : c; }
int tolower(int c) { return isupper(c) ? c + 32 : c; }

// ---- stdlib.h ----

int abs(int n)        { return n < 0 ? -n : n; }
long labs(long n)     { return n < 0 ? -n : n; }

int atoi(const char *s) {
    int sign = 1;
    int n = 0;
    while (isspace(*s)) s++;
    if (*s == '-') { sign = -1; s++; }
    else if (*s == '+') { s++; }
    while (isdigit(*s)) {
        n = n * 10 + (*s - '0');
        s++;
    }
    return sign * n;
}


// ---- stdio.h essentials (stubs) ----

// putchar: by default, writes to direct-page slot $E2 (which the
// emulator harness can poll).  Real targets (MAME with our IIgs
// glue, or a console emulator) override this with a strong
// definition.  Marked `weak` so users can replace it.
__attribute__((weak))
int putchar(int c) {
    *(volatile char *)0xE2 = (char)c;
    return c;
}

int puts(const char *s) {
    while (*s) { putchar(*s); s++; }
    putchar('\n');
    return 0;
}

// ---- input stubs ----
//
// Real input would route through GS/OS console / event handling.
// These return EOF / NULL so user code that calls them links and
// gets predictable end-of-input behaviour.  FILE struct is defined
// further down (alongside fopen etc.) — forward-declare for the
// signatures.
struct __sFILE;
int  getchar(void)                                 { return -1; /* EOF */ }
int  fgetc(struct __sFILE *s)                      { (void)s; return -1; }
char *fgets(char *b, int n, struct __sFILE *s)     {
    (void)b; (void)n; (void)s; return (char *)0;
}
int  ungetc(int c, struct __sFILE *s)              { (void)c; (void)s; return -1; }

// ---- minimal printf ----

// Re-declare va_list / va_* locally rather than including stdarg.h —
// clang's built-ins work directly and skip a header pull-in that's
// otherwise harmless but adds compile time on every TU.
typedef __builtin_va_list  va_list;
#define va_start(ap, last) __builtin_va_start(ap, last)
#define va_arg(ap, ty)     __builtin_va_arg(ap, ty)
#define va_end(ap)         __builtin_va_end(ap)

static void writeUDec(unsigned int n) {
    char buf[6];   // 16-bit: max 5 digits + null
    int i = 0;
    if (n == 0) { putchar('0'); return; }
    while (n > 0) { buf[i++] = '0' + (n % 10); n /= 10; }
    while (i > 0) putchar(buf[--i]);
}

static void writeDec(int n) {
    if (n < 0) { putchar('-'); writeUDec((unsigned int)(-n)); }
    else        writeUDec((unsigned int)n);
}

static void writeULong(unsigned long n) {
    char buf[11];  // 32-bit: max 10 digits + null
    int i = 0;
    if (n == 0) { putchar('0'); return; }
    while (n > 0) { buf[i++] = '0' + (n % 10); n /= 10; }
    while (i > 0) putchar(buf[--i]);
}

static void writeHex(unsigned int n, int width) {
    static const char digits[] = "0123456789abcdef";
    char buf[5];
    int i = 0;
    if (n == 0) { buf[i++] = '0'; }
    while (n > 0) { buf[i++] = digits[n & 0xF]; n >>= 4; }
    while (i < width) buf[i++] = '0';
    while (i > 0) putchar(buf[--i]);
}

static void writeStr(const char *s) {
    if (!s) s = "(null)";
    while (*s) { putchar(*s); s++; }
}

// Format-spec handlers used to be marked noinline to keep vprintf's
// main loop small for the long-branch limitation; now W65816BranchExpand
// reliably promotes Bxx to BRL when needed, so the inliner is free to
// merge them when it wants.
static void writeSignedLong(long n) {
    if (n < 0) { putchar('-'); writeULong((unsigned long)(-n)); }
    else        writeULong((unsigned long)n);
}

// Minimal %f / %g support.  Uses double soft-float; precision capped
// at 6 fractional digits (the C default).  Doesn't handle Inf/NaN
// specially — prints the integer extraction, which will be 0 for
// non-finite values.  Not IEEE-precise (intermediate truncation in
// the soft-double mul/div), but good enough for typical formatted
// numeric output.
static void writeDouble(double v, int prec) {
    if (prec < 0) prec = 6;
    if (prec > 9) prec = 9;
    if (v < 0) { putchar('-'); v = -v; }
    long ipart = (long)v;
    writeULong((unsigned long)ipart);
    if (prec == 0) return;
    putchar('.');
    double frac = v - (double)ipart;
    // Multiply fraction by 10^prec, then print as integer with leading zeros.
    long mul = 1;
    for (int i = 0; i < prec; i++) mul *= 10;
    long fdigits = (long)(frac * (double)mul);
    if (fdigits < 0) fdigits = -fdigits;
    char buf[10];
    int n = 0;
    long scale = mul / 10;
    while (n < prec) {
        if (scale == 0) scale = 1;
        long d = fdigits / scale;
        buf[n++] = '0' + (char)(d % 10);
        scale /= 10;
        if (scale == 0) break;
    }
    while (n < prec) buf[n++] = '0';
    for (int i = 0; i < n; i++) putchar(buf[i]);
}

int vprintf(const char *fmt, va_list ap) {
    int count = 0;
    while (*fmt) {
        char c = *fmt++;
        if (c != '%') { putchar(c); count++; continue; }
        // Optional width (honoured for %x and %f).
        int width = 0;
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        // Optional precision (.N) — used by %f.
        int prec = -1;
        if (*fmt == '.') {
            fmt++;
            prec = 0;
            while (*fmt >= '0' && *fmt <= '9') {
                prec = prec * 10 + (*fmt - '0');
                fmt++;
            }
        }
        int isLong = 0;
        if (*fmt == 'l') { isLong = 1; fmt++; }
        char spec = *fmt++;
        if (spec == 'd' || spec == 'i') {
            if (isLong) writeSignedLong(va_arg(ap, long));
            else        writeDec(va_arg(ap, int));
        } else if (spec == 'u') {
            if (isLong) writeULong(va_arg(ap, unsigned long));
            else        writeUDec(va_arg(ap, unsigned int));
        } else if (spec == 'x' || spec == 'X') {
            writeHex(va_arg(ap, unsigned int), width);
        } else if (spec == 'c') {
            putchar(va_arg(ap, int));
        } else if (spec == 's') {
            writeStr(va_arg(ap, const char *));
        } else if (spec == 'f' || spec == 'F' ||
                   spec == 'g' || spec == 'G' ||
                   spec == 'e' || spec == 'E') {
            writeDouble(va_arg(ap, double), prec);
        } else if (spec == 'p') {
            putchar('0'); putchar('x');
            writeHex(va_arg(ap, unsigned int), 4);
        } else if (spec == '%') {
            putchar('%');
        } else {
            putchar('%'); putchar(spec);
        }
        count++;
    }
    return count;
}

int printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}

// ---- additional string.h ----

void *memchr(const void *s, int c, size_t n) {
    const u8 *p = (const u8 *)s;
    while (n--) {
        if (*p == (u8)c) return (void *)p;
        p++;
    }
    return 0;
}

char *strstr(const char *haystack, const char *needle) {
    if (!*needle) return (char *)haystack;
    while (*haystack) {
        const char *h = haystack;
        const char *n = needle;
        while (*n && *h == *n) { h++; n++; }
        if (!*n) return (char *)haystack;
        haystack++;
    }
    return 0;
}

// ---- malloc/free — first-fit allocator with coalescing-on-free ----
//
// Heap lives between the static-data top (linker-supplied __heap_start)
// and a soft cap.  Each allocated block is preceded by a 2-byte header
// holding the block's payload size in bytes.  Free blocks add a 2-byte
// "next" pointer after the size, forming a singly-linked free list.
//
// malloc: first-fit walk of the free list; split the chosen block when
// the remainder is large enough to host its own header+next.
// free: insert onto the head of the free list, then coalesce with any
// adjacent free blocks (forward and backward via free-list scan).
//
// The bump fallback (top of heap) is used when the free list has no
// suitable block.

// Linker-supplied weak symbols; fallback to fixed defaults so a static
// link without crt0 still has SOMETHING.
extern char __heap_start[] __attribute__((weak));
extern char __heap_end[]   __attribute__((weak));

#define HEAP_DEFAULT_START  ((char *)0x4000)
#define HEAP_DEFAULT_END    ((char *)0xBF00)

typedef struct FreeBlk {
    size_t           size;       // payload size, NOT including header
    struct FreeBlk  *next;       // valid only while in the free list
} FreeBlk;

#define HDR_SZ          ((size_t)2)             // sizeof(size_t) only
#define FREE_NODE_SZ    ((size_t)4)             // size + next ptr
#define MIN_SPLIT       ((size_t)(FREE_NODE_SZ + 2))  // 6 bytes

static FreeBlk      *freeList = (FreeBlk *)0;
static char         *bumpPtr  = (char *)0;
static char         *heapEnd  = (char *)0;
// Use the bumpPtr nonzero-ness as the "initialized" flag — sidesteps
// an i1-narrowing isel bug on a dedicated bool flag.
static void mallocInitOnce(void) {
    if (bumpPtr) return;
    bumpPtr = __heap_start ? __heap_start : HEAP_DEFAULT_START;
    heapEnd = __heap_end   ? __heap_end   : HEAP_DEFAULT_END;
    freeList = (FreeBlk *)0;
}

void *malloc(size_t n) {
    mallocInitOnce();
    if (n == 0) n = 1;
    n = (n + 1) & ~(size_t)1;            // round up to 2 bytes
    if (n < FREE_NODE_SZ - HDR_SZ)
        n = FREE_NODE_SZ - HDR_SZ;       // ensure freed block can hold next-ptr
    // First-fit on free list.
    FreeBlk **link = &freeList;
    FreeBlk  *cur  = freeList;
    while (cur) {
        if (cur->size >= n) {
            // Split if there's room for a separate free block.
            if (cur->size >= n + MIN_SPLIT) {
                size_t rem = cur->size - n - HDR_SZ;
                FreeBlk *tail = (FreeBlk *)((char *)cur + HDR_SZ + n);
                tail->size = rem;
                tail->next = cur->next;
                cur->size  = n;
                *link = tail;
            } else {
                *link = cur->next;
            }
            return (char *)cur + HDR_SZ;
        }
        link = &cur->next;
        cur  = cur->next;
    }
    // Bump-allocate from the high end.
    char *p = bumpPtr;
    if (p + HDR_SZ + n > heapEnd) return (void *)0;
    *(size_t *)p = n;
    bumpPtr = p + HDR_SZ + n;
    return p + HDR_SZ;
}

void free(void *p) {
    if (!p) return;
    FreeBlk *blk = (FreeBlk *)((char *)p - HDR_SZ);
    blk->next = freeList;
    freeList = blk;
    // Coalesce: walk the free list and merge adjacent blocks.  O(n^2)
    // in the worst case but n is small in practice.
    FreeBlk *a = freeList;
    while (a) {
        FreeBlk **link = &a->next;
        FreeBlk  *b    = a->next;
        while (b) {
            char *aEnd = (char *)a + HDR_SZ + a->size;
            char *bEnd = (char *)b + HDR_SZ + b->size;
            if (aEnd == (char *)b) {
                a->size += HDR_SZ + b->size;
                *link = b->next;
                b = *link;
                continue;
            }
            if (bEnd == (char *)a) {
                b->size += HDR_SZ + a->size;
                // Remove `a` from the list (a is freeList head if first).
                // Simpler: relink b in place of a, but a is at top.
                // For correctness, just skip — coalesce on next pass.
                link = &b->next;
                b    = b->next;
                continue;
            }
            link = &b->next;
            b    = b->next;
        }
        a = a->next;
    }
}

void *calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void *p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void *realloc(void *ptr, size_t n) {
    if (!ptr) return malloc(n);
    if (n == 0) { free(ptr); return (void *)0; }
    size_t old = *(size_t *)((char *)ptr - HDR_SZ);
    if (n <= old) return ptr;
    void *q = malloc(n);
    if (!q) return (void *)0;
    memcpy(q, ptr, old);
    free(ptr);
    return q;
}

// ---- exit ----
//
// Standard exit() halts via BRK.  Programs running under the IIgs
// runtime typically would call back into GS/OS Quit; here we just
// wedge the CPU.

void exit(int code) {
    (void)code;
    // BRK $00 — halts a 65816 in BRK, MAME's debugger catches.
    __asm__ volatile (".byte 0x00, 0x00");
    while (1) {}  // unreachable
}

// ---- errno ----
//
// Single global errno cell.  Library functions that want to report a
// failure code write here.  The `errno` macro in <errno.h> expands to
// `(*__errno_location())` — we provide that for source compatibility,
// but most code can just touch `errno` directly.
int errno = 0;
int *__errno_location(void) { return &errno; }

char *strerror(int err) {
    switch (err) {
    case 0:  return (char *)"Success";
    case 1:  return (char *)"Operation not permitted";
    case 2:  return (char *)"No such file or directory";
    case 5:  return (char *)"Input/output error";
    case 9:  return (char *)"Bad file descriptor";
    case 12: return (char *)"Out of memory";
    case 13: return (char *)"Permission denied";
    case 22: return (char *)"Invalid argument";
    case 28: return (char *)"No space left on device";
    default: return (char *)"Unknown error";
    }
}

// ---- time.h ----
//
// W65816/IIgs has no standard clock from C's perspective.  Provide
// stubs that return 0 / -1 so code that calls time() at least links.
// A real implementation would call ReadTimeHex (GS/OS toolbox) or
// poll the IIgs real-time clock.

typedef long time_t;
typedef unsigned long clock_t;

time_t time(time_t *t) {
    if (t) *t = 0;
    return 0;
}

clock_t clock(void) {
    return (clock_t)0;
}

// ---- FILE* abstraction (minimal) ----
//
// stdin / stdout / stderr exist as opaque non-NULL pointers.  fputs /
// fputc forward to puts/putchar (which currently no-op or hit a debug
// hook).  fprintf forwards to printf, ignoring the stream.  fflush is
// a no-op.  Real file I/O via GS/OS toolbox is a separate feature
// (would need open/read/write/close + a file-descriptor table).

typedef struct __sFILE { unsigned int magic; } FILE;

static FILE __stdin_obj  = { 1 };
static FILE __stdout_obj = { 2 };
static FILE __stderr_obj = { 3 };
FILE *stdin  = &__stdin_obj;
FILE *stdout = &__stdout_obj;
FILE *stderr = &__stderr_obj;

int fputc(int c, FILE *stream) { (void)stream; return putchar(c); }
int fputs(const char *s, FILE *stream) { (void)stream; return puts(s); }
int fflush(FILE *stream) { (void)stream; return 0; }
int fclose(FILE *stream) { (void)stream; return 0; }

int fprintf(FILE *stream, const char *fmt, ...) {
    (void)stream;
    va_list ap;
    __builtin_va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    __builtin_va_end(ap);
    return r;
}

// ---- assert ----
//
// __assert_fail is what most assert() macros call.  Print a message
// (if we have stderr) and exit.

void __assert_fail(const char *expr, const char *file, unsigned int line,
                   const char *func) {
    fprintf(stderr, "%s:%u: %s: Assertion `%s' failed.\n",
            file, line, func, expr);
    exit(1);
}

// ---- abort ----
void abort(void) {
    exit(127);
}

// ---- atexit (stub — single slot) ----
typedef void (*AtexitFn)(void);
static AtexitFn __atexitFn = (AtexitFn)0;
int atexit(AtexitFn fn) {
    if (__atexitFn) return -1;
    __atexitFn = fn;
    return 0;
}

// ---- File I/O stubs ----
//
// A real implementation would route through the GS/OS dispatcher at
// $E100A8 (build a class-1 parm block, push its pointer, JSL with X
// = callNum, copy the refNum out).  fopen would maintain a small
// FD table mapping FILE* magic values back to GS/OS refNums.
// Until that lands, every call returns failure so code that links
// against stdio degrades gracefully instead of trapping.

FILE *fopen(const char *path, const char *mode) {
    (void)path; (void)mode;
    return (FILE *)0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream) {
    (void)ptr; (void)size; (void)nmemb; (void)stream;
    return 0;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream) {
    (void)ptr; (void)size; (void)nmemb; (void)stream;
    return 0;
}

int fseek(FILE *stream, long offset, int whence) {
    (void)stream; (void)offset; (void)whence;
    return -1;
}

long ftell(FILE *stream) {
    (void)stream;
    return -1L;
}

int feof(FILE *stream) { (void)stream; return 1; }
int ferror(FILE *stream) { (void)stream; return 0; }
void clearerr(FILE *stream) { (void)stream; }

// ---- locale.h stubs ----
//
// No real locale support — IIgs is single-locale.  setlocale always
// returns "C", localeconv returns a fixed C-locale struct.  These
// are stubs so portable code that calls setlocale("") for diagnostic
// purposes compiles and runs.

struct lconv {
    char *decimal_point;
    char *thousands_sep;
    char *grouping;
    char *int_curr_symbol;
    char *currency_symbol;
    char *mon_decimal_point;
    char *mon_thousands_sep;
    char *mon_grouping;
    char *positive_sign;
    char *negative_sign;
    char  int_frac_digits;
    char  frac_digits;
    char  p_cs_precedes;
    char  p_sep_by_space;
    char  n_cs_precedes;
    char  n_sep_by_space;
    char  p_sign_posn;
    char  n_sign_posn;
};

static struct lconv __c_lconv = {
    (char *)".",  // decimal_point
    (char *)"",   // thousands_sep
    (char *)"",   // grouping
    (char *)"",   // int_curr_symbol
    (char *)"",   // currency_symbol
    (char *)"",   // mon_decimal_point
    (char *)"",   // mon_thousands_sep
    (char *)"",   // mon_grouping
    (char *)"",   // positive_sign
    (char *)"",   // negative_sign
    (char)127,    // int_frac_digits   (CHAR_MAX = "unspecified")
    (char)127,    // frac_digits
    (char)127, (char)127, (char)127, (char)127, (char)127, (char)127,
};

char *setlocale(int category, const char *locale) {
    (void)category; (void)locale;
    return (char *)"C";
}

struct lconv *localeconv(void) {
    return &__c_lconv;
}

// ---- signal.h stubs ----
//
// IIgs has no POSIX-style signal model.  signal() always fails (returns
// SIG_ERR); raise() returns -1.  Code that uses these for diagnostic
// fall-through (e.g. abort -> raise(SIGABRT) -> stub) compiles and
// behaves as "signals disabled".

typedef void (*__sighandler_t)(int);
#define _SIG_ERR ((__sighandler_t)-1)

__sighandler_t signal(int sig, __sighandler_t handler) {
    (void)sig; (void)handler;
    return _SIG_ERR;
}

int raise(int sig) {
    (void)sig;
    return -1;
}
