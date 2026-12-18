// fgetc, fgets, fread, fseek, ftell and ungetc of a GS/OS file, whose reads
// go through a buffer (libc.c's GSOS_READ_AHEAD).  A GS/OS program, built
// and linked as farData.c (there); it makes the file "ahead.tmp" beside
// itself.  Prints "ok" or the lines of the checks that failed.
#include <stdio.h>
#include <string.h>
#include <iigs/toolbox.h>
void __putByte(char c) { WriteChar(c == '\n' ? '\r' : (unsigned char)c); }

#define SIZE 1000
static int bad;
#define CHECK(x) do { if (!(x)) { printf("line %d\n", __LINE__); bad++; } } while (0)

static int at(int i) { return 'a' + i % 23; }       // (no '\n': Golden Gate would change it)

int main(void) {
    static char data[SIZE], got[SIZE + 10];
    FILE *f, *more[6];
    int i, same;

    for (i = 0; i < SIZE; i++) data[i] = (char)at(i);
    f = fopen("ahead.tmp", "wb");
    CHECK(f != NULL);
    if (f == NULL) return 1;
    CHECK(fwrite(data, 1, SIZE, f) == SIZE);
    fclose(f);

    f = fopen("ahead.tmp", "rb");
    for (same = 1, i = 0; i < SIZE; i++) {          // across the buffer's ends
        if (fgetc(f) != at(i)) same = 0;
        if (i % 50 == 0 && ftell(f) != i + 1) same = 0;
    }
    CHECK(same);
    CHECK(!feof(f));
    CHECK(fgetc(f) == EOF && feof(f) && !ferror(f));
    CHECK(fgetc(f) == EOF && ftell(f) == SIZE);

    CHECK(fseek(f, 300, SEEK_SET) == 0 && !feof(f));
    CHECK(fgets(got, 101, f) != NULL && strlen(got) == 100 && memcmp(got, data + 300, 100) == 0);
    CHECK(ftell(f) == 400);
    CHECK(fseek(f, -50, SEEK_CUR) == 0 && ftell(f) == 350 && fgetc(f) == at(350));
    CHECK(ungetc('#', f) == '#' && ftell(f) == 350);
    CHECK(fread(got, 1, 600, f) == 600 && got[0] == '#' && memcmp(got + 1, data + 351, 599) == 0);
    CHECK(ftell(f) == 950);
    CHECK(fread(got, 1, 100, f) == 50 && memcmp(got, data + 950, 50) == 0 && feof(f));
    CHECK(fseek(f, -1, SEEK_END) == 0 && fgetc(f) == at(SIZE - 1) && fgetc(f) == EOF);
    CHECK(fseek(f, 10, SEEK_SET) == 0 && fread(got, 7, 50, f) == 50 && memcmp(got, data + 10, 350) == 0);
    CHECK(fseek(f, 0, SEEK_SET) == 0 && fgetc(f) == at(0));
    CHECK(fread(got, 1, SIZE + 5, f) == SIZE - 1 && memcmp(got, data + 1, SIZE - 1) == 0 && feof(f));

    for (i = 0; i < 6; i++) {                       // more than have a buffer
        more[i] = fopen("ahead.tmp", "rb");
        CHECK(more[i] != NULL);
        if (more[i] != NULL) CHECK(fseek(more[i], i * 10, SEEK_SET) == 0);
    }
    for (same = 1; i < 606; i++)
        if (more[i % 6] != NULL && fgetc(more[i % 6]) != at(i % 6 * 10 + i / 6 - 1)) same = 0;
    CHECK(same);
    for (i = 0; i < 6; i++) if (more[i] != NULL) fclose(more[i]);
    fclose(f);

    f = fopen("ahead.tmp", "r+b");                  // reads and writes mixed
    CHECK(f != NULL && fgetc(f) == at(0) && fseek(f, 0, SEEK_CUR) == 0 && fputc('!', f) == '!');
    CHECK(fseek(f, 0, SEEK_CUR) == 0 && fgetc(f) == at(2) && fseek(f, 0, SEEK_SET) == 0);
    CHECK(fgetc(f) == at(0) && fgetc(f) == '!' && fgetc(f) == at(2));
    fclose(f);
    remove("ahead.tmp");
    if (!bad) printf("ok\n");
    return bad;
}
