/* chopByWhiteNTest - check chopByWhite and chopByWhiteN against the isspace() version that
 * chopByWhite used to be: the same count, the same words, and the same bytes in the buffer
 * afterwards.  The lines are random, 0 to 200 bytes, with every kind of white space, runs of
 * it at the start, middle and end, bytes above 127, NULs inside the line and word limits from
 * 0 to 40.  Each line sits in a buffer that ends at its NUL or at size, so a run under ASan
 * catches a read past the end.  refs #39010 */

#include "common.h"

static int refChopByWhite(char *in, char *outArray[], int outSize)
/* chopByWhite as it was, with isspace(). */
{
int recordCount = 0;
char c;
for (;;)
    {
    if (outArray != NULL && recordCount >= outSize)
	break;
    while (isspace(*in)) ++in;
    if (*in == 0)
        break;
    if (outArray != NULL)
        outArray[recordCount] = in;
    recordCount += 1;
    for (;;)
        {
        if ((c = *in) == 0)
            break;
        if (isspace(c))
            break;
        ++in;
        }
    if (*in == 0)
	break;
    if (outArray != NULL)
	*in = 0;
    in += 1;
    }
return recordCount;
}

static char alphabet[] = "ab  \t\t\n\v\f\r\x1c\x08\x0e\xa0\x85\xff,x";

static int compare(char *what, char *ref, int refCount, char **refWords,
                   char *got, int gotCount, char **gotWords, int bufSize)
/* Compare one chop with the reference.  Return 1 on a difference. */
{
int bad = 0;
if (refCount != gotCount)
    bad = 1;
else
    {
    int i;
    for (i = 0; i < refCount; ++i)
        if (refWords[i] - ref != gotWords[i] - got)
            bad = 1;
    }
if (memcmp(ref, got, bufSize) != 0)
    bad = 1;
if (bad)
    printf("DIFF %s bufSize %d: counts %d %d\n", what, bufSize, refCount, gotCount);
return bad;
}

static int checkOne(char *line, int lineLen, int bufSize, int size, int outSize)
/* Copy line into three buffers of bufSize bytes, chop them with the reference, chopByWhite and
 * chopByWhiteN, and compare.  size is what chopByWhiteN is told it may read.  Return the
 * number of differences. */
{
char *a = needLargeMem(bufSize);
char *b = needLargeMem(bufSize);
char *c = needLargeMem(bufSize);
memset(a, 0, bufSize);
memcpy(a, line, lineLen);
memcpy(b, a, bufSize);
memcpy(c, a, bufSize);
char *wordsA[64], *wordsB[64], *wordsC[64];
int countA = refChopByWhite(a, wordsA, outSize);
int countB = chopByWhite(b, wordsB, outSize);
int countC = chopByWhiteN(c, size, wordsC, outSize);
int diffs = compare("chopByWhite", a, countA, wordsA, b, countB, wordsB, bufSize)
          + compare("chopByWhiteN", a, countA, wordsA, c, countC, wordsC, bufSize);
freeMem(a);
freeMem(b);
freeMem(c);
return diffs;
}

int main(int argc, char *argv[])
{
int diffs = 0;
/* Every byte value: white space exactly where isspace() says. */
int byte;
for (byte = 1; byte < 256; ++byte)
    {
    char s[4] = {'a', byte, 'b', 0};
    char *words[4];
    if (chopByWhite(s, words, 4) != (isspace((char)byte) ? 2 : 1))
        {
        printf("DIFF byte %d\n", byte);
        ++diffs;
        }
    }
srand(38955);
int lines = 0, checks = 0;
char line[256];
int rep;
for (rep = 0; rep < 200000; ++rep)
    {
    int lineLen = rand() % 201;
    int nulOdds = rand() % 10;   /* One line in ten has a NUL inside it. */
    int i;
    for (i = 0; i < lineLen; ++i)
        {
        line[i] = alphabet[rand() % (sizeof(alphabet) - 1)];
        if (nulOdds == 0 && rand() % 64 == 0)
            line[i] = 0;
        }
    line[lineLen] = 0;
    ++lines;
    int outSize = rand() % 41;
    /* size as lineFileNext gives it from a file (with the line end, here the NUL) and from
     * udc (the string length), and a larger buffer that holds more than the line. */
    diffs += checkOne(line, lineLen, lineLen + 1, lineLen + 1, outSize);
    diffs += checkOne(line, lineLen, lineLen + 1, lineLen, outSize);
    int bigger = lineLen + 1 + rand() % 40;
    diffs += checkOne(line, lineLen, bigger, bigger, outSize);
    checks += 3;
    }
/* A NULL output array counts the words, the way chopLineLen does. */
char *s = cloneString("  a\t\tb \n");
if (chopByWhiteN(s, strlen(s) + 1, NULL, 0) != refChopByWhite(s, NULL, 0))
    {
    printf("DIFF NULL outArray\n");
    ++diffs;
    }
freeMem(s);
printf("%d lines, %d checks, %d differences\n", lines, checks, diffs);
return diffs != 0;
}
