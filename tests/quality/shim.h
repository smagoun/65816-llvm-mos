#define extended double
#define comp long long
#define pascal
#include <ctype.h>
#include <string.h>
#define isascii(c) (((c)&~0x7f)==0)
#define iscsym(c) (isalnum(c)||(c)=='_')
#define iscsymf(c) (isalpha(c)||(c)=='_')
#define isodigit(c) ((c)>='0'&&(c)<='7')
#define toascii(c) ((c)&0x7f)
#define _tolower(c) ((c)|0x20)
#define _toupper(c) ((c)&0x5f)
