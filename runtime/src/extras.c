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


// strtok / strtok_r are in runtime/src/strtok.c (built at -O0 to dodge
// a backend miscompile of the str==NULL continuation path; #84).
