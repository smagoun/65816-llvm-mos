// Minimal inttypes.h for the W65816 runtime.  Pulls in stdint.h's
// fixed-width types and adds the printf/scanf format-string macros
// for those types.  Standalone (does not include the host clang's
// inttypes.h, which pulls in glibc headers and breaks the build).

#ifndef _INTTYPES_H
#define _INTTYPES_H

#include <stdint.h>

// (strtoimax / strtoumax not implemented — runtime has strtol /
// strtoul for the 32-bit forms which cover the common needs.)

// PRIxN format macros.  `int` is 16-bit on W65816, `long` is 32,
// `long long` is 64.

#define PRId8  "d"
#define PRIi8  "i"
#define PRIo8  "o"
#define PRIu8  "u"
#define PRIx8  "x"
#define PRIX8  "X"

#define PRId16 "d"
#define PRIi16 "i"
#define PRIo16 "o"
#define PRIu16 "u"
#define PRIx16 "x"
#define PRIX16 "X"

#define PRId32 "ld"
#define PRIi32 "li"
#define PRIo32 "lo"
#define PRIu32 "lu"
#define PRIx32 "lx"
#define PRIX32 "lX"

#define PRId64 "lld"
#define PRIi64 "lli"
#define PRIo64 "llo"
#define PRIu64 "llu"
#define PRIx64 "llx"
#define PRIX64 "llX"

#define PRIdMAX  PRId64
#define PRIuMAX  PRIu64
#define PRIxMAX  PRIx64

#define PRIdPTR  PRId16
#define PRIiPTR  PRIi16
#define PRIuPTR  PRIu16
#define PRIxPTR  PRIx16

#endif
