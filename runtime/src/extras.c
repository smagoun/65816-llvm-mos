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
    long n = 0;
    while (*s >= '0' && *s <= '9') {
        n = n * 10 + (*s - '0');
        s++;
    }
    return sign < 0 ? -n : n;
}


long long llabs(long long n) {
    return n < 0 ? -n : n;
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


// strtok: stateful tokenizer.  First call passes the string; subsequent
// calls pass NULL and resume from the saved cursor.  Single-threaded
// only — matches the rest of this runtime's flavour.
//
// KNOWN ISSUE: strtok currently mishandles continuation calls on this
// backend.  Several rewrites (ternary, explicit if/else, hand-rolled
// inner loops without inSet helper) all produced the same symptom:
// the second strtok(NULL, ...) call returns NULL even though the
// internal save pointer is correctly set after the first call.  The
// asm shows a misaligned LDA at the str==NULL path that loads from
// SP+0xc instead of SP+0xb, plus other local-allocation oddities.
// Single-token usage works; multi-token usage does not.  The other
// helpers in this file (strpbrk/strspn/strcspn) all work, so users
// can roll their own splitter against those for now.
static char *gStrtokSave;


// Hand-rolled inner loops (no inSet helper) — the helper-call pattern
// triggered yet another local-allocation bug; the asm did several
// misaligned reads and the str==0 path skipped delim handling.
char *strtok(char *str, const char *delim) {
    if (str) {
        gStrtokSave = str;
    }
    char *s = gStrtokSave;
    if (!s) {
        return 0;
    }
    // Skip leading delimiters.
    for (;;) {
        char c = *s;
        if (c == 0) {
            gStrtokSave = 0;
            return 0;
        }
        const char *d = delim;
        int isDelim = 0;
        while (*d) {
            if (c == *d) {
                isDelim = 1;
                break;
            }
            d++;
        }
        if (!isDelim) {
            break;
        }
        s++;
    }
    char *tok = s;
    // Walk until we hit a delim or NUL.
    for (;;) {
        char c = *s;
        if (c == 0) {
            gStrtokSave = 0;
            return tok;
        }
        const char *d = delim;
        int isDelim = 0;
        while (*d) {
            if (c == *d) {
                isDelim = 1;
                break;
            }
            d++;
        }
        if (isDelim) {
            *s = 0;
            gStrtokSave = s + 1;
            return tok;
        }
        s++;
    }
}
