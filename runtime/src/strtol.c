// strtol / strtoul — kept in their own translation unit because adding
// them to libc.c bumped the libc.s layout enough that vprintf's branch
// distances exceeded our BranchExpand threshold (caught by printf("%d
// ok") segfaulting).  Their own .o keeps them out of the way.

extern int isspace(int);

static int charDigit(char c, int base) {
    int d = -1;
    if (c >= '0' && c <= '9') d = c - '0';
    else if (c >= 'a' && c <= 'z') d = 10 + c - 'a';
    else if (c >= 'A' && c <= 'Z') d = 10 + c - 'A';
    if (d < 0 || d >= base) return -1;
    return d;
}

unsigned long strtoul(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (isspace(*s)) s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    if ((base == 0 || base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X') && charDigit(s[2], 16) >= 0) {
        base = 16;
        s += 2;
    } else if (base == 0 && *s == '0') {
        base = 8;
        s++;
    } else if (base == 0) {
        base = 10;
    }
    unsigned long n = 0;
    int saw_digit = 0;
    for (;;) {
        int d = charDigit(*s, base);
        if (d < 0) break;
        n = n * (unsigned long)base + (unsigned long)d;
        saw_digit = 1;
        s++;
    }
    if (endptr) *endptr = (char *)(saw_digit ? s : nptr);
    // Negate in unsigned arithmetic to avoid signed-overflow UB.
    return neg ? (0ul - n) : n;
}

long strtol(const char *nptr, char **endptr, int base) {
    const char *s = nptr;
    while (isspace(*s)) s++;
    int neg = (*s == '-');
    if (*s == '+' || *s == '-') s++;
    char *ep = 0;
    unsigned long n = strtoul(s, &ep, base);
    if (ep == s) {
        if (endptr) *endptr = (char *)nptr;
        return 0;
    }
    if (endptr) *endptr = ep;
    // Negate as unsigned to avoid signed-overflow UB on LONG_MIN
    // ("-2147483648" — the magnitude doesn't fit in long).
    return neg ? (long)(0ul - n) : (long)n;
}
