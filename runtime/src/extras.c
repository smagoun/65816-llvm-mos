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
