// Tiny string.h / stdlib.h helpers — kept out of libc.c because
// adding to that translation unit shifts vprintf's internal branch
// distances and randomly breaks BranchExpand (same precedent as
// strtol.c and snprintf.c).
//
// Functions:
//   string.h:  strcat, strncat
//   stdlib.h:  atol, llabs

typedef unsigned int  size_t;


char *strcat(char *dst, const char *src) {
    char *d = dst;
    while (*d) {
        d++;
    }
    while ((*d = *src)) {
        d++;
        src++;
    }
    return dst;
}


char *strncat(char *dst, const char *src, size_t n) {
    char *d = dst;
    while (*d) {
        d++;
    }
    while (n && *src) {
        *d = *src;
        d++;
        src++;
        n--;
    }
    *d = 0;
    return dst;
}


extern int isspace(int);


long atol(const char *s) {
    while (isspace(*s)) {
        s++;
    }
    int sign = 1;
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    // Parse magnitude as unsigned to avoid signed-overflow UB (e.g.
    // "-2147483648" — the magnitude 2147483648 doesn't fit in long).
    unsigned long u = 0;
    while (*s >= '0' && *s <= '9') {
        u = u * 10 + (unsigned long)(*s - '0');
        s++;
    }
    return sign < 0 ? (long)(0ul - u) : (long)u;
}


long long llabs(long long n) {
    return n < 0 ? -n : n;
}


// strnlen: like strlen but capped at maxlen.  Useful for safely
// measuring strings that may not be NUL-terminated within a known
// buffer size.
size_t strnlen(const char *s, size_t maxlen) {
    size_t n = 0;
    while (n < maxlen && s[n]) {
        n++;
    }
    return n;
}


static int toLowerByte(int c) {
    if (c >= 'A' && c <= 'Z') {
        return c - 'A' + 'a';
    }
    return c;
}


int strcasecmp(const char *a, const char *b) {
    while (*a && *b) {
        int da = toLowerByte((unsigned char)*a);
        int db = toLowerByte((unsigned char)*b);
        if (da != db) {
            return da - db;
        }
        a++;
        b++;
    }
    return toLowerByte((unsigned char)*a) - toLowerByte((unsigned char)*b);
}


int strncasecmp(const char *a, const char *b, size_t n) {
    while (n && *a && *b) {
        int da = toLowerByte((unsigned char)*a);
        int db = toLowerByte((unsigned char)*b);
        if (da != db) {
            return da - db;
        }
        a++;
        b++;
        n--;
    }
    if (!n) return 0;
    return toLowerByte((unsigned char)*a) - toLowerByte((unsigned char)*b);
}


// Linear congruential generator — Numerical Recipes constants.
// Returns 15-bit values (RAND_MAX = 0x7FFF) per C standard convention.
static unsigned long randSeed = 1;

void srand(unsigned int seed) {
    randSeed = seed;
}

int rand(void) {
    randSeed = randSeed * 1103515245UL + 12345UL;
    return (int)((randSeed >> 16) & 0x7FFF);
}


// ----- additional string.h ----------------------------------------------

static int inSet(char c, const char *set) {
    while (*set) {
        if (c == *set) {
            return 1;
        }
        set++;
    }
    return 0;
}


char *strpbrk(const char *s, const char *accept) {
    while (*s) {
        if (inSet(*s, accept)) {
            return (char *)s;
        }
        s++;
    }
    return 0;
}


size_t strspn(const char *s, const char *accept) {
    size_t n = 0;
    while (s[n] && inSet(s[n], accept)) {
        n++;
    }
    return n;
}


size_t strcspn(const char *s, const char *reject) {
    size_t n = 0;
    while (s[n] && !inSet(s[n], reject)) {
        n++;
    }
    return n;
}


// strtok / strtok_r are in runtime/src/strtok.c.

// ---- wchar.h ----
// wchar_t is 16-bit on this target.  The wcs* functions mirror the
// str* family.  mbtowc / wctomb use the trivial 1:1 byte<->wide-char
// mapping (essentially Latin-1) — no real multi-byte / locale support.

typedef unsigned short wchar_t;

size_t wcslen(const wchar_t *s) {
    size_t n = 0;
    while (*s++) n++;
    return n;
}

int wcscmp(const wchar_t *a, const wchar_t *b) {
    while (*a && *a == *b) { a++; b++; }
    return (int)((short)*a - (short)*b);
}

int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n) {
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (!n) return 0;
    return (int)((short)*a - (short)*b);
}

wchar_t *wcscpy(wchar_t *dst, const wchar_t *src) {
    wchar_t *d = dst;
    while ((*d++ = *src++)) {}
    return dst;
}

wchar_t *wcsncpy(wchar_t *dst, const wchar_t *src, size_t n) {
    wchar_t *d = dst;
    while (n && (*d = *src)) { d++; src++; n--; }
    while (n--) *d++ = 0;
    return dst;
}

wchar_t *wcscat(wchar_t *dst, const wchar_t *src) {
    wchar_t *d = dst;
    while (*d) d++;
    while ((*d++ = *src++)) {}
    return dst;
}

wchar_t *wcschr(const wchar_t *s, wchar_t c) {
    while (*s) {
        if (*s == c) return (wchar_t *)s;
        s++;
    }
    return (c == 0) ? (wchar_t *)s : (wchar_t *)0;
}

wchar_t *wcsrchr(const wchar_t *s, wchar_t c) {
    const wchar_t *last = (const wchar_t *)0;
    while (*s) {
        if (*s == c) last = s;
        s++;
    }
    if (c == 0) return (wchar_t *)s;
    return (wchar_t *)last;
}

int mbtowc(wchar_t *pwc, const char *s, size_t n) {
    if (!s) return 0;            // no shift state
    if (n == 0) return -1;
    unsigned char c = (unsigned char)*s;
    if (pwc) *pwc = (wchar_t)c;
    return c ? 1 : 0;
}

int wctomb(char *s, wchar_t wc) {
    if (!s) return 0;            // no shift state
    if (wc > 0xFF) return -1;
    *s = (char)wc;
    return 1;
}

size_t mbstowcs(wchar_t *pwcs, const char *s, size_t n) {
    size_t i = 0;
    while (i < n && s[i]) {
        if (pwcs) pwcs[i] = (wchar_t)(unsigned char)s[i];
        i++;
    }
    if (pwcs && i < n) pwcs[i] = 0;
    return i;
}

size_t wcstombs(char *s, const wchar_t *pwcs, size_t n) {
    size_t i = 0;
    while (i < n && pwcs[i]) {
        if (pwcs[i] > 0xFF) return (size_t)-1;
        if (s) s[i] = (char)pwcs[i];
        i++;
    }
    if (s && i < n) s[i] = 0;
    return i;
}

int mblen(const char *s, size_t n) {
    if (!s) return 0;
    if (n == 0) return -1;
    return *s ? 1 : 0;
}
