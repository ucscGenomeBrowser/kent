/* lineFileTest - read files with each kind of line ending through lineFile, and check every
 * line against a simple splitter written here.  The cases put line ends at the edges of
 * lineFile's 64 KB read buffer, make lines longer than the buffer, and leave out the final
 * newline.  refs #38772 */

#include "common.h"
#include "linefile.h"
#include "dystring.h"
#include "portable.h"

static char *outDir = "output/lineFile";

static char *nlTypeName(enum nlType t)
/* Name of a line-ending type, for the output. */
{
switch (t)
    {
    case nlt_undet: return "undet";
    case nlt_unix:  return "unix";
    case nlt_dos:   return "dos";
    case nlt_mac:   return "mac";
    case nlt_mixed: return "mixed";
    }
return "?";
}

struct expLine
/* One line as the splitter below sees it. */
    {
    char *text;     /* The line without its line end. */
    int size;       /* Bytes lineFileNext should report: the line and its line end. */
    };

static enum nlType firstNlType(char *data, int size)
/* The type lineFile should pick: the first line end in the data decides it. */
{
int i;
for (i = 0; i < size; ++i)
    {
    if (data[i] == '\r')
        return (i+1 < size && data[i+1] == '\n') ? nlt_dos : nlt_mac;
    if (data[i] == '\n')
        return nlt_unix;
    }
return nlt_undet;
}

static int splitLines(char *data, int size, enum nlType t, struct expLine *lines, int maxLines)
/* Split data the way lineFile should for type t, with one plain loop over the bytes.
 * Return the number of lines. */
{
int count = 0;
int start = 0;
int i = 0;
while (i < size)
    {
    char c = data[i];
    int endLen = 0;     /* Length of the line end that starts at i, 0 if none. */
    boolean stripCr = FALSE;
    if (t == nlt_unix && c == '\n')
        endLen = 1;
    else if (t == nlt_dos && c == '\n')
        {
        endLen = 1;
        stripCr = (i > start && data[i-1] == '\r');
        }
    else if (t == nlt_mac && c == '\r')
        endLen = 1;
    else if (t == nlt_mixed && (c == '\r' || c == '\n'))
        endLen = (c == '\r' && i+1 < size && data[i+1] == '\n') ? 2 : 1;
    if (endLen == 0)
        {
        ++i;
        continue;
        }
    if (count >= maxLines)
        errAbort("too many lines");
    int textLen = i - start - (stripCr ? 1 : 0);
    lines[count].text = cloneStringZ(data + start, textLen);
    lines[count].size = i + endLen - start;
    ++count;
    i += endLen;
    start = i;
    }
if (start < size)
    {
    /* The last line has no line end. */
    if (count >= maxLines)
        errAbort("too many lines");
    lines[count].text = cloneStringZ(data + start, size - start);
    lines[count].size = size - start;
    ++count;
    }
return count;
}

static void showText(char *s)
/* Print the start of a line with its control characters visible. */
{
int i;
for (i = 0; s[i] != 0 && i < 40; ++i)
    {
    if (s[i] == '\r')
        printf("\\r");
    else if (s[i] == '\n')
        printf("\\n");
    else
        putchar(s[i]);
    }
if (s[i] != 0)
    printf("...(%d bytes)", (int)strlen(s));
}

static void checkLf(char *caseName, char *how, struct lineFile *lf, char *data, int size,
                    boolean careful)
/* Read every line of lf and compare it with the splitter.  Print one result line. */
{
if (careful)
    lineFileCarefulNewlines(lf);
int maxLines = size + 1;
struct expLine *exp;
AllocArray(exp, maxLines);
enum nlType t = careful ? nlt_mixed : firstNlType(data, size);
int expCount = splitLines(data, size, t, exp, maxLines);
int n = 0;
char *line;
int lineSize;
boolean ok = TRUE;
while (lineFileNext(lf, &line, &lineSize))
    {
    if (n >= expCount)
        {
        printf("%s %s: extra line %d: ", caseName, how, n+1);
        showText(line);
        printf("\n");
        ok = FALSE;
        break;
        }
    if (lineSize != exp[n].size || !sameString(line, exp[n].text))
        {
        printf("%s %s: line %d differs: got size %d \"", caseName, how, n+1, lineSize);
        showText(line);
        printf("\", expected size %d \"", exp[n].size);
        showText(exp[n].text);
        printf("\"\n");
        ok = FALSE;
        break;
        }
    ++n;
    }
if (ok && n != expCount)
    {
    printf("%s %s: got %d lines, expected %d\n", caseName, how, n, expCount);
    ok = FALSE;
    }
if (ok)
    printf("%s %s: %s, %d lines, ok\n", caseName, how, nlTypeName(lf->nlType), n);
int i;
for (i = 0; i < expCount; ++i)
    freeMem(exp[i].text);
freeMem(exp);
}

static void runCase(char *caseName, struct dyString *dy, boolean careful)
/* Write the data to a file, then read it with lineFileOpen and with lineFileOnString. */
{
char path[PATH_LEN];
safef(path, sizeof(path), "%s/%s.txt", outDir, caseName);
FILE *f = mustOpen(path, "w");
mustWrite(f, dy->string, dy->stringSize);
carefulClose(&f);

struct lineFile *lf = lineFileOpen(path, TRUE);
checkLf(caseName, "file", lf, dy->string, dy->stringSize, careful);
lineFileClose(&lf);

/* lineFileOnString writes into the string, so give it a copy. */
char *copy = cloneStringZ(dy->string, dy->stringSize);
lf = lineFileOnString(caseName, TRUE, copy);
checkLf(caseName, "string", lf, dy->string, dy->stringSize, careful);
lineFileClose(&lf);
freeMem(copy);
}

static void addRun(struct dyString *dy, int len, char start)
/* Add len letters, cycling from start, with no line end. */
{
int i;
for (i = 0; i < len; ++i)
    dyStringAppendC(dy, start + (i % 26));
}

static void addLine(struct dyString *dy, int len, char *nl)
/* Add a line of len letters and the line end nl. */
{
addRun(dy, len, 'a');
dyStringAppend(dy, nl);
}

static unsigned int rngState = 38772;

static int nextRandom(int range)
/* A small fixed random sequence, so the cases are the same on every run. */
{
rngState = rngState * 1103515245 + 12345;
return (rngState >> 16) % range;
}

static void manyLines(char *caseName, char *nl, boolean finalNl)
/* About 1 MB of lines of random length, so line ends fall at many buffer edges. */
{
struct dyString *dy = dyStringNew(0);
while (dy->stringSize < 1000000)
    {
    int r = nextRandom(100);
    int len = (r < 10) ? 0 : (r < 90 ? nextRandom(200) : nextRandom(20000));
    addLine(dy, len, nl);
    }
if (!finalNl)
    addRun(dy, 77, 'x');
runCase(caseName, dy, FALSE);
dyStringFree(&dy);
}

static void edgeCase(char *caseName, int firstLen, char *nl)
/* A short line, then a long one whose line end starts at file offset firstLen, then short
 * lines.  The first 64 KB read ends at offset 65535, so firstLen 65535 puts a one byte line
 * end in its last byte and 65536 puts it in the first byte of the next read.  The short first
 * line sets the type before the long line is read. */
{
struct dyString *dy = dyStringNew(0);
addLine(dy, 5, nl);
addLine(dy, firstLen - 5 - strlen(nl), nl);
int i;
for (i = 0; i < 10; ++i)
    addLine(dy, i, nl);
runCase(caseName, dy, FALSE);
dyStringFree(&dy);
}

static void fixedCase(char *caseName, char *text, boolean careful)
/* A case given as a string. */
{
struct dyString *dy = dyStringNew(0);
dyStringAppend(dy, text);
runCase(caseName, dy, careful);
dyStringFree(&dy);
}

static void longLines(char *caseName, char *nl)
/* Lines of 200,000 and 1,000,000 bytes, so lineFile must grow its buffer. */
{
struct dyString *dy = dyStringNew(0);
addLine(dy, 3, nl);
addLine(dy, 200000, nl);
addLine(dy, 2, nl);
addLine(dy, 1000000, nl);
addRun(dy, 300000, 'k');
runCase(caseName, dy, FALSE);
dyStringFree(&dy);
}

int main(int argc, char *argv[])
{
makeDirsOnPath(outDir);

fixedCase("unixShort", "one\ntwo\n\nfour\n", FALSE);
fixedCase("unixNoFinal", "one\ntwo\nthree", FALSE);
fixedCase("dosShort", "one\r\ntwo\r\n\r\nfour\r\n", FALSE);
fixedCase("dosNoFinal", "one\r\ntwo\r\nthree", FALSE);
fixedCase("macShort", "one\rtwo\r\rfour\r", FALSE);
fixedCase("macNoFinal", "one\rtwo\rthree", FALSE);
fixedCase("noLineEnd", "just one line", FALSE);
fixedCase("onlyNewline", "\n", FALSE);
fixedCase("empty", "", FALSE);
fixedCase("unixThenDos", "one\ntwo\r\nthree\r\n", FALSE);
fixedCase("dosThenUnix", "one\r\ntwo\nthree\n", FALSE);
fixedCase("mixedCareful", "one\ntwo\r\nthree\rfour\n\r\nsix", TRUE);

edgeCase("unixEndOfBuf", 65535, "\n");
edgeCase("unixStartOfBuf", 65536, "\n");
edgeCase("macEndOfBuf", 65535, "\r");
edgeCase("macStartOfBuf", 65536, "\r");
/* The \r is the last byte of the first read and the \n the first byte of the next. */
edgeCase("dosSplitAtBuf", 65535, "\r\n");
/* The \r\n ends in the last byte of the first read. */
edgeCase("dosEndOfBuf", 65534, "\r\n");

longLines("unixLong", "\n");
longLines("dosLong", "\r\n");
longLines("macLong", "\r");

manyLines("unixMany", "\n", TRUE);
manyLines("unixManyNoFinal", "\n", FALSE);
manyLines("dosMany", "\r\n", TRUE);
manyLines("dosManyNoFinal", "\r\n", FALSE);
manyLines("macMany", "\r", TRUE);
manyLines("macManyNoFinal", "\r", FALSE);
return 0;
}
