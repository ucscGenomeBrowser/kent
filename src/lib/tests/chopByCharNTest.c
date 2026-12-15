/* chopByCharNTest - check that chopByCharN gives the same result as chopByChar: the same
 * count, the same words, and the same bytes in the buffer afterwards.  The lines are random,
 * 0 to 200 bytes, with empty fields, runs of separators, no separators, NULs inside the line
 * and field limits from 0 to 40.  Each line sits in a buffer that ends at its NUL or at size,
 * so a run under ASan catches a read past the end.  refs #38955 */

#include "common.h"

static char alphabet[] = "ab\t\t\t,,x";

static int checkOne(char *line, int lineLen, int bufSize, int size, char chopper, int outSize)
/* Copy line into two buffers of bufSize bytes, chop one with each function and compare.
 * size is what chopByCharN is told it may read.  Return 1 on a difference. */
{
char *a = needLargeMem(bufSize);
char *b = needLargeMem(bufSize);
memset(a, 0, bufSize);
memcpy(a, line, lineLen);
memcpy(b, a, bufSize);
char *wordsA[64], *wordsB[64];
int countA = chopByChar(a, chopper, wordsA, outSize);
int countB = chopByCharN(b, size, chopper, wordsB, outSize);
int bad = 0;
if (countA != countB)
    bad = 1;
else
    {
    int i;
    for (i = 0; i < countA; ++i)
        if (wordsA[i] - a != wordsB[i] - b)
            bad = 1;
    }
if (memcmp(a, b, bufSize) != 0)
    bad = 1;
if (bad)
    {
    printf("DIFF len %d size %d outSize %d: counts %d %d\n", lineLen, size, outSize,
           countA, countB);
    }
freeMem(a);
freeMem(b);
return bad;
}

int main(int argc, char *argv[])
{
srand(38955);
int lines = 0, checks = 0, diffs = 0;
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
    char chopper = (rep % 4 == 0 ? ',' : '\t');
    int outSize = rand() % 41;
    /* size as lineFileNext gives it from a file (with the line end, here the NUL) and from
     * udc (the string length), and a larger buffer that holds more than the line. */
    diffs += checkOne(line, lineLen, lineLen + 1, lineLen + 1, chopper, outSize);
    diffs += checkOne(line, lineLen, lineLen + 1, lineLen, chopper, outSize);
    int bigger = lineLen + 1 + rand() % 40;
    diffs += checkOne(line, lineLen, bigger, bigger, chopper, outSize);
    checks += 3;
    }
/* A NULL output array counts the words, the way chopTabsLen does. */
char *s = cloneString("a\t\tb\t");
if (chopByCharN(s, strlen(s) + 1, '\t', NULL, 0) != chopByChar(s, '\t', NULL, 0))
    {
    printf("DIFF NULL outArray\n");
    ++diffs;
    }
freeMem(s);
printf("%d lines, %d checks, %d differences\n", lines, checks, diffs);
return diffs != 0;
}
