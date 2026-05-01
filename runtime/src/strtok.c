// strtok / strtok_r — kept in their own translation unit so it can
// be built at -O0.  At -O2 (the default for everything else in
// runtime/build.sh) the W65816 backend miscompiles the str==NULL
// continuation path: the second call returns NULL even though the
// save pointer is correctly populated by the first call.  Per-function
// optnone wasn't enough; the whole TU has to drop to -O0.
//
// Same as the optnone-on-qsort workaround for #70 — a known LLVM-mos
// fragility on this backend that we route around for now.

static char *gStrtokSave;


char *strtok_r(char *str, const char *delim, char **saveptr) {
    unsigned char *s;
    if (str != (char *)0) {
        s = (unsigned char *)str;
    } else {
        s = (unsigned char *)(*saveptr);
    }
    if (s == (unsigned char *)0) {
        return (char *)0;
    }
    const unsigned char *du = (const unsigned char *)delim;
    // Skip leading delimiters.
    for (;;) {
        unsigned char c = *s;
        if (c == 0) {
            *saveptr = (char *)0;
            return (char *)0;
        }
        const unsigned char *d = du;
        unsigned char isDelim = 0;
        while (*d != 0) {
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
    unsigned char *tok = s;
    // Find next delimiter or NUL.
    for (;;) {
        unsigned char c = *s;
        if (c == 0) {
            *saveptr = (char *)0;
            return (char *)tok;
        }
        const unsigned char *d = du;
        unsigned char isDelim = 0;
        while (*d != 0) {
            if (c == *d) {
                isDelim = 1;
                break;
            }
            d++;
        }
        if (isDelim) {
            *s = 0;
            *saveptr = (char *)(s + 1);
            return (char *)tok;
        }
        s++;
    }
}


char *strtok(char *str, const char *delim) {
    return strtok_r(str, delim, &gStrtokSave);
}
