/* utf8LabelTest - convert item labels from UTF-8 the way FreeType and PostScript text do.
 *
 * ftText and ftWidth turn a label into 16-bit Unicode with ftUtf8ToUnicode before they
 * look up glyphs.  PostScript and PDF output turn it into Windows-1252 with
 * psUtf8ToWindows1252.  A byte that is not UTF-8 (a Latin-1 letter, say), or a character
 * cut off at the end of the label, is drawn as '?'.  Skipping a byte must also shorten the
 * rest of the input, or the conversion reads one byte past the end of the label for every
 * byte it skipped.  No byte order mark may appear in the 16-bit result: with iconv's
 * "UNICODE" one came out in the middle when the label started with such a byte, and was
 * drawn.  A buffer that is too small cuts the result short.  refs #38872
 *
 * Each label is copied so that its terminating zero is the last byte before a page that
 * cannot be read or written, and the output buffer ends just before another such page,
 * sized as the callers size it.  A read past the label or a write past the buffer then
 * stops the test with a segmentation fault on every run, instead of only now and then.
 *
 * The emoji lines record what glibc's iconv does with a character that neither target
 * can hold.  The two-thread case is only a smoke check: with the lock in ftUtf8ToUnicode
 * taken out it failed once and then passed eleven runs in a row, so it cannot prove the
 * lock is there. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "../freeType.h"
#include "psGfx.h"
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>

static char *beforeGuardPage(size_t size)
/* Return size bytes that end just before a page that cannot be read or written. */
{
long pageSize = sysconf(_SC_PAGESIZE);
size_t pages = (size + pageSize - 1) / pageSize + 1;
char *base = mmap(NULL, pages * pageSize, PROT_READ | PROT_WRITE,
                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
if (base == MAP_FAILED)
    errnoAbort("mmap");
char *guard = base + (pages - 1) * pageSize;
if (mprotect(guard, pageSize, PROT_NONE) != 0)
    errnoAbort("mprotect");
return guard - size;
}

static char *guardedLabel(char *utf8)
/* A copy of utf8 whose terminating zero is the last byte before a guard page. */
{
size_t n = strlen(utf8);
char *text = beforeGuardPage(n + 1);
memcpy(text, utf8, n + 1);
return text;
}

static void ftConvert(char *label, char *utf8, size_t units)
/* Convert utf8 to 16-bit Unicode in a buffer of units units (0 for the size ftText and
 * ftWidth use) and print the units. */
{
size_t n = strlen(utf8);
if (units == 0)
    units = n + 1;
size_t bufSize = units * sizeof(unsigned short);
unsigned short *buffer = (unsigned short *)beforeGuardPage(bufSize);
size_t length = ftUtf8ToUnicode(guardedLabel(utf8), buffer, bufSize);
printf("ft %-24s %2d bytes -> %2d units:", label, (int)n, (int)length);
size_t i;
for (i = 0; i < length; i++)
    printf(" %04x", buffer[i]);
printf("\n");
}

static void psConvert(char *label, char *utf8, size_t bufSize)
/* Convert utf8 to Windows-1252 in a buffer of bufSize bytes (0 for the size
 * psTextOutEscaped uses) and print the bytes. */
{
size_t n = strlen(utf8);
if (bufSize == 0)
    bufSize = n * 4 + 1;
unsigned char *buffer = (unsigned char *)beforeGuardPage(bufSize);
size_t length = psUtf8ToWindows1252(guardedLabel(utf8), buffer, bufSize);
printf("ps %-24s %2d bytes -> %2d bytes:", label, (int)n, (int)length);
size_t i;
for (i = 0; i < length; i++)
    printf(" %02x", buffer[i]);
if (buffer[length] != 0)
    printf(" NOT ZERO-TERMINATED");
printf("\n");
}

static char *threadLabel[2] = {"\xe9\xe9\xe9\xe9" "abcdefgh", "\xce\xa8\xce\xa8\xce\xa8xyz"};
static unsigned short threadWant[2][16];
static size_t threadWantLength[2];
static int threadBad[2];

static void *threadMain(void *arg)
/* Convert one label many times and count the results that differ from the one wanted. */
{
int which = *(int *)arg;
int i;
for (i = 0; i < 20000; i++)
    {
    unsigned short buffer[16];
    size_t length = ftUtf8ToUnicode(threadLabel[which], buffer, sizeof(buffer));
    if ((length != threadWantLength[which])
        || (memcmp(buffer, threadWant[which], length * sizeof(unsigned short)) != 0))
        threadBad[which]++;
    }
return NULL;
}

static void ftThreads()
/* Convert two labels at once from two threads, as hgTracks does while it measures labels
 * in its track-load threads and draws others. */
{
int which[2] = {0, 1};
pthread_t thread[2];
int i;
for (i = 0; i < 2; i++)
    threadWantLength[i] = ftUtf8ToUnicode(threadLabel[i], threadWant[i], sizeof(threadWant[i]));
for (i = 0; i < 2; i++)
    pthread_create(&thread[i], NULL, threadMain, &which[i]);
for (i = 0; i < 2; i++)
    pthread_join(thread[i], NULL);
printf("ft two threads at once: %d and %d wrong results\n", threadBad[0], threadBad[1]);
}

int main(int argc, char *argv[])
{
ftConvert("empty", "", 0);
ftConvert("ASCII", "His2A:7", 0);
ftConvert("Greek psi", "His2A\xce\xa8:7", 0);
ftConvert("CJK", "\xe4\xb8\xad\xe6\x96\x87", 0);
ftConvert("Latin-1 bytes", "\xe9\xe9\xe9x", 0);
ftConvert("Latin-1 at the end", "Caf\xe9", 0);
ftConvert("Latin-1 only", "\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9", 0);
ftConvert("cut-off character", "ab\xce", 0);
ftConvert("cut-off 3-byte character", "ab\xe4\xb8", 0);
ftConvert("lone continuation", "a\x80" "b", 0);
ftConvert("emoji (beyond U+FFFF)", "a\xf0\x9f\x98\x80" "b", 0);
ftConvert("buffer of 3 units", "His2A:7", 3);
ftConvert("buffer of 3, Latin-1", "\xe9\xe9\xe9\xe9\xe9", 3);
ftThreads();

psConvert("empty", "", 0);
psConvert("ASCII", "His2A:7", 0);
psConvert("Latin-1 letter in UTF-8", "Caf\xc3\xa9", 0);
psConvert("Greek psi", "His2A\xce\xa8:7", 0);
psConvert("Latin-1 bytes", "\xe9\xe9\xe9x", 0);
psConvert("Latin-1 at the end", "Caf\xe9", 0);
psConvert("Latin-1 only", "\xe9\xe9\xe9\xe9\xe9\xe9\xe9\xe9", 0);
psConvert("cut-off character", "ab\xce", 0);
psConvert("lone continuation", "a\x80" "b", 0);
psConvert("emoji (beyond U+FFFF)", "a\xf0\x9f\x98\x80" "b", 0);
psConvert("buffer of 4 bytes", "His2A:7", 4);
psConvert("buffer of 4, Latin-1", "\xe9\xe9\xe9\xe9\xe9", 4);
return 0;
}
