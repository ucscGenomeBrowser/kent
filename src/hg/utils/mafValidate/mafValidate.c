/* mafValidate - report obvious problems in a MAF file. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include "common.h"
#include "linefile.h"
#include "hash.h"
#include "options.h"
#include "dystring.h"
#include "pthreadWrap.h"
#include "portable.h"
#include "chromSizes.h"
#include "errCatch.h"
#include "bigBed.h"
#include "bPlusTree.h"
#include "cirTree.h"
#include "udc.h"
#include <zlib.h>

void usage()
/* Explain usage and exit. */
{
errAbort(
"mafValidate - report obvious problems in a MAF file\n"
"usage:\n"
"   mafValidate in.maf\n"
"in.maf may also be a bigMaf file; see below.\n"
"The file may be compressed, stdin, or a pipe.  It is read one line at a time, so memory\n"
"use does not grow with the size of the file or of a block.  It grows with the number of\n"
"species, the longest line and the number of threads.  Each problem is printed on one\n"
"line to stdout, in file order.  The exit status is 1 if any problem was found, 0\n"
"otherwise.  Lines that start with # are comments, and r (region) lines are not checked.\n"
"A carriage return at the end of a line is ignored, as kent readers do.  Other control\n"
"characters in a field are printed as '?'.\n"
"The species of a sequence name is split off as lib/maf.c does it: before a |, before\n"
"the second dot of a GCA_ or GCF_ accession, or else before the first dot.\n"
"Problems reported:\n"
"   - a first line that is not a '##maf version=1' header\n"
"   - a line with a NUL byte, such as a region of zeros left by a failed copy.  The rest\n"
"     of that line is not checked.\n"
"   - an 'a' line field that is not name=value, a name other than score or pass, or a\n"
"     value that is not a number\n"
"   - an 'a' line with no blank line before it, which other readers take as part of\n"
"     the block before\n"
"   - an s, e, i or q line outside a block, or a line of an unknown type\n"
"   - a block with no s line\n"
"   - a species with more than one s or e line in a block, unless -allowDuplicates\n"
"   - an s or e line with the wrong number of fields, a start, size or sequence size\n"
"     that is not a number, a strand other than + or -, or a sequence name longer than\n"
"     1,000,000 characters\n"
"   - an s line whose end is past the sequence size\n"
"   - an s line whose size is not the number of letters in its text ('.' counts as a\n"
"     letter), or whose text length differs from the other rows of the block, or has a\n"
"     character that is not a letter, '-' or '.'\n"
"   - an e line whose status is not one of C I M n T\n"
"   - an i or q line that does not follow an s line for the same sequence, or that\n"
"     repeats\n"
"   - an i line with the wrong number of fields, a status not one of C I N n M T, or a\n"
"     count that is not a number\n"
"   - a q line whose length differs from the text of its s line, or with a character\n"
"     other than 0-9, F or '-'\n"
"   - a block whose first row is on the - strand, or that starts before the block just\n"
"     before it, when that block's first row is on the same sequence\n"
"   - with -sizes, an s or e line whose sequence size differs from the sizes file, or\n"
"     whose sequence is not in it\n"
"A bigMaf file, a bigBed file whose items are MAF blocks, is read item by item, as\n"
"bigMafToMaf reads it.  Line numbers are those of the MAF text that bigMafToMaf writes\n"
"for the whole file, and each problem also gives the position of its item.  Each item\n"
"should hold one block.  Two more checks are made on a bigMaf file:\n"
"   - the first s line of an item must cover the item's chrom, start and end\n"
"   - its sequence size must be the size the bigMaf file gives for that chrom\n"
"For a bigMaf file, memory also holds a list of the file's data blocks, 16 bytes for\n"
"each (about 60 MB for a 6 GB file), and each thread holds the longest item.\n"
"options:\n"
"   -threads=N - check an uncompressed file with N threads, each reading its own part\n"
"      of the file (default 1, at most 256).  A compressed file, stdin or a pipe is\n"
"      read with one thread.  A bigMaf file is split by its data blocks, so threads\n"
"      help even for a single chromosome.\n"
"   -sizes=species=file - check the sequence sizes of one species against file, which\n"
"      may be a chrom.sizes file, a 2bit file or a bigBed file, local or a URL.  species is the species\n"
"      part of the sequence name, such as hg38 in hg38.chr1.  May be given more than\n"
"      once, for different species.  A bigBed file lists only the sequences\n"
"      that have items, so a sequence with none is reported as not in it.\n"
"   -allowDuplicates - accept more than one s or e line for a species in a block.\n"
"      Cactus alignments have these rows for paralogs.\n"
"   -maxProblems=N - stop after printing the first N problems (default 0, no limit).\n"
"      The exit status is then 1.\n"
"Speed: one thread checks about 600 MB a second, so for a large file use -threads and\n"
"keep the file on a fast drive that can serve several readers at once.  Each thread\n"
"reads its own part of the file, so 16 threads on a drive that keeps up are about 16\n"
"times faster.  A gzip file is read by one thread at about 260 MB a second, so\n"
"uncompress a large file to a fast drive first.  A bigMaf file is compressed, and one\n"
"thread checks 30 to 50 MB of it a second; threads speed it up as for a MAF file.\n"
);
}

static struct optionSpec options[] = {
    {"threads", OPTION_INT},
    {"sizes", OPTION_STRING|OPTION_MULTI},
    {"maxBuffered", OPTION_LONG_LONG},
    {"maxProblems", OPTION_LONG_LONG},
    {"allowDuplicates", OPTION_BOOLEAN},
    {"bigMafRead", OPTION_LONG_LONG},
    {NULL, 0},
};

/* Accept more than one row for a species in a block, from -allowDuplicates. */
static boolean allowDuplicates = FALSE;

/* The file being read, for the problem lines. */
static char *fileName;

/* A problem message holds this character where the line number of another line goes,
 * because a thread does not know its line numbers until the threads before it are done. */
#define REF_LINE "\001"

/* A thread that has buffered this much output waits for its turn to print.  The
 * undocumented option -maxBuffered changes it, for the tests. */
static long long maxBuffered = 64LL * 1024 * 1024;

/* The most bytes of a bigMaf file read at once, and the first size of the buffer for its
 * uncompressed items.  The undocumented option -bigMafRead changes it, for the tests. */
static long long bigMafRead = 1024 * 1024;

struct sizesFile
/* The sequence sizes of one species, from -sizes. */
    {
    char *fileName;             /* The file they came from. */
    struct hash *sizes;         /* Sequence name without the species to long long size. */
    };

/* Species name to struct sizesFile, from -sizes.  Read only once the threads start. */
static struct hash *sizesBySpecies;

struct speciesInfo
/* What we keep about one species, the species part of a sequence name (see splitSrc).
 * There is one of these per species per thread, not one per block. */
    {
    long long block;            /* Last block this species had a row in. */
    long long line;             /* Line of that row. */
    struct dyString *src;       /* Sequence name of that row. */
    struct sizesFile *sizes;    /* Its -sizes file, or NULL. */
    };

struct reader
/* Reads lines from a file descriptor, from a byte range of a file or from a stream. */
    {
    int fd;                     /* File descriptor. */
    boolean seekable;           /* Read with pread from pos up to end. */
    off_t pos;                  /* File offset of the next read. */
    off_t end;                  /* Where to stop, if seekable. */
    char *buf;                  /* Buffer. */
    size_t size;                /* Allocated size of buf. */
    size_t start;               /* Start of unread data in buf. */
    size_t used;                /* End of data in buf. */
    size_t scanned;             /* Bytes after start already searched for a newline. */
    boolean eof;                /* Nothing more to read. */
    };

struct worker
/* One thread's part of the file and everything it keeps while checking it. */
    {
    int ix;                     /* Index of the thread, which is its order in the file. */
    struct reader reader;       /* Where its lines come from. */
    boolean lastPart;           /* Its part runs to the end of the file. */
    pthread_t thread;           /* The thread. */

    long long lineNum;          /* Line number in this part, from 1. */
    long long lineBase;         /* Lines before this part, once known. */
    long long blockCount;       /* Blocks in this part. */
    long long problemCount;     /* Problems in this part. */
    boolean direct;             /* Print problems at once rather than buffer them. */
    boolean silent;             /* Discard problems: an earlier part stopped on an error. */
    char *errMessage;           /* Error this part stopped on, or NULL. */
    boolean stoppedEarly;       /* Stopped before its end, for -maxProblems. */
    struct dyString *out;       /* Buffered problems, see addRecord. */
    struct dyString *msg;       /* The problem being formatted. */

    struct hash *speciesHash;   /* Species name to struct speciesInfo. */

    /* The block being read.  The rows themselves are not kept. */
    boolean blockOpen;          /* TRUE between an 'a' line and the blank line after. */
    long long blockLine;        /* Line of the 'a' line. */
    long long sCount;           /* Number of s lines so far. */
    long long textSize;         /* Text length of the first s line, -1 before it. */
    long long textSizeLine;     /* Line of that s line. */
    char lastRow;               /* 's' or 'e' for the last row line, 0 before one. */
    char *lastSrc;              /* Sequence name of the last s line: its species' src, or
                                 * dupSrc when the species had a row before it. */
    struct dyString *dupSrc;    /* Copy of a sequence name, see lastSrc. */
    long long rowIx;            /* Number of s and e lines so far in this block. */
    struct speciesInfo **rowSpecies;  /* Species of each row of the blocks before, by row
                                       * number.  MAF rows mostly keep their order. */
    long long rowSpeciesSize;   /* Allocated size of rowSpecies. */
    boolean lastHasI;           /* An i line followed the last s line. */
    boolean lastHasQ;           /* A q line followed the last s line. */
    long long lastTextSize;     /* Text length of the last s line, -1 if it had none. */

    /* The first s line of the last block, to check that blocks are in order. */
    struct dyString *refSrc;
    long long refStart;         /* -1 before the first block with a good start. */
    long long refLine;

    /* The first block of a part after the first is checked against the last block of
     * the part before once that is known.  Its problem goes at this place in out. */
    boolean firstBlockSeen;     /* A block with a good start was seen in this part. */
    boolean firstRefPending;
    struct dyString *firstRefSrc;
    long long firstRefStart, firstRefLine;
    size_t firstRefOutPos;
    struct dyString *firstRefLabel;  /* itemLabel of that block, for a bigMaf file. */

    /* For a bigMaf file: this part's data blocks, and the item being read. */
    struct bbiFile *bbi;        /* Its own handle on the file, or NULL for a MAF file. */
    long long firstDataBlock;   /* Index in bmBlocks of the first data block of the part. */
    long long endDataBlock;     /* Index in bmBlocks after its last data block. */
    struct dyString *itemLabel; /* chrom:start-end of the item, put before each problem. */
    bits32 itemChromId, itemStart, itemEnd;
    boolean itemRangePending;   /* The item's first s line is not checked yet. */
    bits32 blockChromId;        /* The chrom whose items are checked in this data block. */
    int itemsSincePoll;         /* Items since stopRequested was last looked at. */
    z_stream zs;                /* Uncompresses one data block at a time, a piece at a time. */
    boolean zsInit;             /* zs is set up. */
    char *items;                /* Uncompressed items not checked yet. */
    size_t itemsSize;           /* Allocated size of items. */
    size_t itemsUsed;           /* Bytes in items. */
    size_t itemsScanned;        /* Bytes of the first item already searched for its end. */
    };

/* The threads print in file order.  printTurn is the thread allowed to print now; all
 * threads before it are done.  printedLines and the last block reference are theirs. */
static pthread_mutex_t printMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t printCond = PTHREAD_COND_INITIALIZER;
static int printTurn = 0;
static long long printedLines = 0;
static struct dyString *printedRefSrc;
static long long printedRefStart = -1;
static long long printedRefLine = 0;

/* With -maxProblems, the most problems to print, and the number printed so far.  Only the
 * thread whose turn it is prints, so printedProblems needs no lock.  stopRequested is set,
 * under printMutex, once the last one is printed; the threads look at it now and then and
 * stop. */
static long long maxProblems = 0;
static long long printedProblems = 0;
static boolean stopRequested = FALSE;

/* Set by the first thread, in file order, that stopped on an error.  Threads after it
 * print nothing, since their line numbers would be wrong. */
static char *failMessage = NULL;

struct dataBlock
/* A data block of a bigMaf file, for the items of one chrom in it. */
    {
    bits64 offset;              /* Where it starts in the file. */
    bits32 size;                /* Its size in the file. */
    bits32 chromId;             /* Check only the items of this chrom in it. */
    };

/* For a bigMaf file: its data blocks in the order bigMafToMaf reads them, and its chroms
 * by id. */
static struct dataBlock *bmBlocks;
static long long bmBlockCount;
static char **bmChromNames;
static bits32 *bmChromSizes;
static bits32 bmChromCount;

/* Character classes for the text of an s line, for a fast single pass over it. */
enum textClass {tcEnd = 0, tcBase, tcDash, tcBad};
static unsigned char textClass[256];

static void initTextClass()
/* Fill in textClass. */
{
int c;
for (c = 0; c < 256; c++)
    textClass[c] = tcBad;
for (c = 'a'; c <= 'z'; c++)
    textClass[c] = tcBase;
for (c = 'A'; c <= 'Z'; c++)
    textClass[c] = tcBase;
textClass['.'] = tcBase;
textClass['-'] = tcDash;
textClass[0] = tcEnd;
textClass[' '] = tcEnd;
textClass['\t'] = tcEnd;
}

static void printProblem(long long line, long long refLine, char *msg)
/* Print one problem line, with refLine in place of the REF_LINE character.  One printf
 * for the line: with threads, stdio takes a lock for each call. */
{
if (maxProblems > 0 && printedProblems >= maxProblems)
    return;
char *mark = strchr(msg, REF_LINE[0]);
if (mark == NULL)
    printf("%s line %lld: %s\n", fileName, line, msg);
else
    printf("%s line %lld: %.*s%lld%s\n", fileName, line, (int)(mark - msg), msg, refLine,
        mark + 1);
if (++printedProblems == maxProblems)
    {
    pthreadMutexLock(&printMutex);
    stopRequested = TRUE;
    pthreadMutexUnlock(&printMutex);
    }
}

static void flushOut(struct worker *w, size_t from, size_t to)
/* Print the buffered problems in w->out between from and to.  Each one is the line, the
 * other line, both relative to the part, then the message and its terminating zero. */
{
char *s = w->out->string + from;
char *end = w->out->string + to;
while (s < end)
    {
    long long line, refLine;
    memcpy(&line, s, sizeof line);
    s += sizeof line;
    memcpy(&refLine, s, sizeof refLine);
    s += sizeof refLine;
    printProblem(w->lineBase + line, w->lineBase + refLine, s);
    s += strlen(s) + 1;
    }
}

static void problem(struct worker *w, long long line, long long refLine, char *format, ...)
/* Report one problem at line.  A REF_LINE in the message is replaced by refLine.  Both lines
 * are numbered within the part. */
#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
;

static void reportOrder(struct worker *w, long long line, char *src, long long start,
    char *prevSrc, long long prevStart, long long prevLine)
/* Report the block whose first s line is line if it starts before the block before it,
 * when both are on one sequence.  Lines are numbered within this part; prevLine may be
 * before it. */
{
if (prevStart >= 0 && sameString(prevSrc, src) && start < prevStart)
    problem(w, line, prevLine,
        "block starts at %s:%lld, before the block on line " REF_LINE " at %lld",
        src, start, prevStart);
}

static void waitForTurn(struct worker *w)
/* Wait until the threads before this one are done, then print what it has buffered and
 * print the rest as it comes. */
{
pthreadMutexLock(&printMutex);
while (printTurn != w->ix)
    pthreadCondWait(&printCond, &printMutex);
pthreadMutexUnlock(&printMutex);
if (failMessage != NULL)
    {
    w->silent = TRUE;
    w->direct = TRUE;
    w->firstRefPending = FALSE;
    dyStringClear(w->out);
    return;
    }
w->lineBase = printedLines;
if (w->firstRefPending)
    {
    flushOut(w, 0, w->firstRefOutPos);
    w->firstRefPending = FALSE;
    w->direct = TRUE;
    /* The problem belongs to that block's item, not to the item being read now. */
    struct dyString *label = w->itemLabel;
    w->itemLabel = w->firstRefLabel;
    reportOrder(w, w->firstRefLine, w->firstRefSrc->string, w->firstRefStart,
        printedRefSrc->string, printedRefStart, printedRefLine - w->lineBase);
    w->itemLabel = label;
    flushOut(w, w->firstRefOutPos, w->out->stringSize);
    }
else
    flushOut(w, 0, w->out->stringSize);
dyStringClear(w->out);
w->direct = TRUE;
}

static void problem(struct worker *w, long long line, long long refLine, char *format, ...)
/* Report one problem at line.  A REF_LINE in the message is replaced by refLine.  Both lines
 * are numbered within the part. */
{
if (w->silent)
    return;
va_list args;
va_start(args, format);
dyStringClear(w->msg);
if (w->itemLabel != NULL && w->itemLabel->stringSize > 0)
    dyStringPrintf(w->msg, "%s: ", w->itemLabel->string);
dyStringVaPrintf(w->msg, format, args);
va_end(args);
char *msg = w->msg->string;
w->problemCount++;
if (w->direct)
    {
    printProblem(w->lineBase + line, w->lineBase + refLine, msg);
    return;
    }
dyStringAppendN(w->out, (char *)&line, sizeof line);
dyStringAppendN(w->out, (char *)&refLine, sizeof refLine);
dyStringAppendN(w->out, msg, w->msg->stringSize + 1);
if (w->out->stringSize > maxBuffered)
    waitForTurn(w);
}

/* A sequence name longer than this is not one. */
#define MAX_NAME 1000000

/* A line longer than this is not a MAF line. */
#define MAX_LINE (4LL * 1024 * 1024 * 1024)

static boolean readerNext(struct reader *r, char **retLine, size_t *retSize)
/* Return the next line and its length, without its newline.  Return FALSE at the end. */
{
for (;;)
    {
    char *data = r->buf + r->start;
    size_t avail = r->used - r->start;
    /* Search only the bytes not searched before, so a long line read in small pieces
     * from a pipe is not searched again for each piece. */
    char *nl = memchr(data + r->scanned, '\n', avail - r->scanned);
    if (nl != NULL)
        {
        *nl = 0;
        *retLine = data;
        *retSize = nl - data;
        r->start += nl - data + 1;
        r->scanned = 0;
        return TRUE;
        }
    r->scanned = avail;
    if (r->eof && avail == 0)
        return FALSE;
    /* Move the partial line to the start of the buffer, making room. */
    if (r->start > 0)
        {
        memmove(r->buf, data, avail);
        r->start = 0;
        r->used = avail;
        }
    if (r->used + 1 >= r->size)
        {
        if (r->size >= MAX_LINE)
            errAbort("%s has a line longer than %lld bytes near byte %lld; is it a MAF file?",
                fileName, MAX_LINE, (long long)r->pos);
        r->buf = needLargeMemResize(r->buf, r->size * 2);
        r->size *= 2;
        }
    if (r->eof)
        {
        /* A last line with no newline. */
        r->buf[r->used] = 0;
        *retLine = r->buf;
        *retSize = r->used;
        r->start = r->used;
        r->scanned = 0;
        return TRUE;
        }
    size_t want = r->size - r->used - 1;
    ssize_t got;
    if (r->seekable)
        {
        if ((off_t)want > r->end - r->pos)
            want = r->end - r->pos;
        got = (want == 0) ? 0 : pread(r->fd, r->buf + r->used, want, r->pos);
        }
    else
        got = read(r->fd, r->buf + r->used, want);
    if (got < 0)
        errnoAbort("Can't read %s", fileName);
    if (got == 0)
        r->eof = TRUE;
    r->pos += got;
    r->used += got;
    }
}

static boolean parseCount(char *s, long long *ret)
/* Parse a number that may not be negative.  Return FALSE if s is not one.  At most 15
 * digits: a start plus a size must still fit a long long, and no MAF number is larger. */
{
long long val = 0;
int digits = 0;
if (s == NULL)
    return FALSE;
for (; *s != 0; s++)
    {
    if (*s < '0' || *s > '9' || ++digits > 15)
        return FALSE;
    val = val * 10 + (*s - '0');
    }
*ret = val;
return digits > 0;
}

static char *nextField(char **pLine)
/* Return the next field of a line split on spaces and tabs, or NULL if there is none. */
{
char *s = *pLine;
char *start;
while (*s == ' ' || *s == '\t')
    s++;
if (*s == 0)
    {
    *pLine = s;
    return NULL;
    }
start = s;
while (*s != 0 && *s != ' ' && *s != '\t')
    {
    /* A control character is printed as '?', so that it cannot change the output. */
    if ((unsigned char)*s < ' ' || *s == 0x7f)
        *s = '?';
    s++;
    }
if (*s != 0)
    *s++ = 0;
*pLine = s;
return start;
}

static boolean isNumber(char *s)
/* Return TRUE if all of s is a decimal number, as a score is written: an optional sign,
 * digits with an optional point, and an optional exponent.  Unlike strtod, this does not
 * take nan, inf or hexadecimal. */
{
int digits = 0;
if (*s == '+' || *s == '-')
    s++;
for (; isdigit((unsigned char)*s); s++)
    digits++;
if (*s == '.')
    for (s++; isdigit((unsigned char)*s); s++)
        digits++;
if (digits == 0)
    return FALSE;
if (*s == 'e' || *s == 'E')
    {
    s++;
    if (*s == '+' || *s == '-')
        s++;
    if (!isdigit((unsigned char)*s))
        return FALSE;
    while (isdigit((unsigned char)*s))
        s++;
    }
return *s == 0;
}

static boolean isBlank(char *line)
/* Return TRUE if line is empty or only white space. */
{
return *skipLeadingSpaces(line) == 0;
}

static void endBlock(struct worker *w)
/* Check what can only be checked once the block is over. */
{
if (w->blockOpen && w->sCount == 0)
    problem(w, w->blockLine, 0, "block has no s line");
w->blockOpen = FALSE;
}

static void startBlock(struct worker *w, char *line)
/* Check an 'a' line and start a block.  line is past the "a". */
{
char *word;
if (w->blockOpen)
    {
    problem(w, w->lineNum, 0, "'a' line with no blank line before it");
    endBlock(w);
    }
w->blockCount++;
w->blockOpen = TRUE;
w->blockLine = w->lineNum;
w->sCount = 0;
w->rowIx = 0;
w->textSize = -1;
w->lastRow = 0;
while ((word = nextField(&line)) != NULL)
    {
    char *val = strchr(word, '=');
    if (val == NULL)
        {
        problem(w, w->lineNum, 0, "'a' line field '%s' is not name=value", word);
        continue;
        }
    *val++ = 0;
    if (sameString(word, "score"))
        {
        if (!isNumber(val))
            problem(w, w->lineNum, 0, "score '%s' is not a number", val);
        }
    else if (sameString(word, "pass"))
        {
        long long pass;
        if (!parseCount(val, &pass))
            problem(w, w->lineNum, 0, "pass '%s' is not a number", val);
        }
    else
        problem(w, w->lineNum, 0, "'a' line field '%s' is not score or pass", word);
    }
}

static char *splitSrc(char *src, size_t *retDbSize)
/* Find the species (database) and sequence parts of a sequence name, by the rules of
 * mafSplitSrcGetChrom in lib/maf.c, without changing src: a | always separates them; a
 * GCA_ or GCF_ accession ends at the second dot; otherwise the first dot separates them.
 * With no separator, both are the whole name.  Return the sequence part and put the
 * length of the species part in *retDbSize. */
{
char *pipe = strchr(src, '|');
if (pipe != NULL)
    {
    *retDbSize = pipe - src;
    return pipe + 1;
    }
char *dot = strchr(src, '.');
if (dot == NULL)
    {
    *retDbSize = strlen(src);
    return src;
    }
if (startsWith("GCA_", src) || startsWith("GCF_", src))
    {
    char *dot2 = strchr(dot + 1, '.');
    if (dot2 != NULL)
        dot = dot2;
    }
*retDbSize = dot - src;
return dot + 1;
}

static struct speciesInfo *checkSpecies(struct worker *w, char *src, char **retName)
/* Report a species that already has a row in this block, and record this row.  Return
 * what is kept about the species, and put in *retName a copy of src that lasts until the
 * next s or e line. */
{
long long ix = w->rowIx++;
struct speciesInfo *si;

/* Most rows have the same sequence name as the row at the same place in the block
 * before.  Then the species is known with no hash lookup and no copy of the name. */
if (ix < w->rowSpeciesSize && (si = w->rowSpecies[ix]) != NULL
    && si->block != w->blockCount && sameString(si->src->string, src))
    {
    si->block = w->blockCount;
    si->line = w->lineNum;
    *retName = si->src->string;
    return si;
    }

size_t dbSize;
struct hashEl *hel;
splitSrc(src, &dbSize);
char saved = src[dbSize];
src[dbSize] = 0;
hel = hashLookup(w->speciesHash, src);
if (hel == NULL)
    {
    AllocVar(si);
    si->src = dyStringNew(64);
    si->block = -1;
    if (sizesBySpecies != NULL)
        si->sizes = hashFindVal(sizesBySpecies, src);
    hel = hashAdd(w->speciesHash, src, si);
    }
src[dbSize] = saved;
si = hel->val;
if (si->block == w->blockCount)
    {
    if (allowDuplicates)
        ;
    else if (sameString(si->src->string, src))
        problem(w, w->lineNum, si->line,
            "%s has a second row in this block, the first is line " REF_LINE, src);
    else
        problem(w, w->lineNum, si->line, "species %s has a second row in this block: %s, "
            "the first is %s on line " REF_LINE, hel->name, src, si->src->string);
    dyStringClear(w->dupSrc);
    dyStringAppend(w->dupSrc, src);
    *retName = w->dupSrc->string;
    return si;
    }
si->block = w->blockCount;
si->line = w->lineNum;
dyStringClear(si->src);
dyStringAppend(si->src, src);
*retName = si->src->string;
if (ix >= w->rowSpeciesSize)
    {
    long long newSize = max(64, 2 * ix);
    w->rowSpecies = needMoreMem(w->rowSpecies, w->rowSpeciesSize * sizeof w->rowSpecies[0],
        newSize * sizeof w->rowSpecies[0]);
    w->rowSpeciesSize = newSize;
    }
w->rowSpecies[ix] = si;
return si;
}

static void checkSize(struct worker *w, struct speciesInfo *si, char *type, char *src,
    long long srcSize)
/* Check a sequence size against the species' -sizes file, if it has one. */
{
if (si->sizes == NULL || srcSize < 0)
    return;
size_t dbSize;
char *seq = splitSrc(src, &dbSize);
long long size = chromSizesFind(si->sizes->sizes, seq);
if (size < 0)
    problem(w, w->lineNum, 0, "%s line sequence %s is not in %s", type, src,
        si->sizes->fileName);
else if (size != srcSize)
    problem(w, w->lineNum, 0, "%s line sequence size of %s is %lld, %s says %lld", type,
        src, srcSize, si->sizes->fileName, size);
}

static boolean parseRowStart(struct worker *w, char *type, char **pLine, char **retSrc,
    long long *retStart, long long *retSize, char *retStrand, long long *retSrcSize)
/* Parse the five fields after the type that s and e lines share: src, start, size,
 * strand and source size.  Report what is wrong and return FALSE if a field is
 * missing.  Return TRUE otherwise, even when a number is bad, in which case it is
 * set to -1. */
{
char *src = nextField(pLine);
char *start = nextField(pLine);
char *size = nextField(pLine);
char *strand = nextField(pLine);
char *srcSize = nextField(pLine);
if (srcSize == NULL)
    {
    problem(w, w->lineNum, 0, "%s line has too few fields", type);
    return FALSE;
    }
/* A name this long is not a sequence name, and it would overflow the int lengths that
 * the hash and string code keep. */
size_t srcLen = strlen(src);
if (srcLen > MAX_NAME)
    {
    problem(w, w->lineNum, 0, "%s line sequence name is %lld characters long, more than %d",
        type, (long long)srcLen, MAX_NAME);
    return FALSE;
    }
*retSrc = src;
if (!parseCount(start, retStart) || !parseCount(size, retSize) ||
    !parseCount(srcSize, retSrcSize))
    {
    problem(w, w->lineNum, 0, "%s line start, size or sequence size is not a number", type);
    *retStart = *retSize = *retSrcSize = -1;
    }
if ((strand[0] != '+' && strand[0] != '-') || strand[1] != 0)
    problem(w, w->lineNum, 0, "%s line strand is '%s', expecting + or -", type, strand);
*retStrand = strand[0];
/* Only an s line's end is checked.  On an e line the size is the gap that the i line
 * before it gives, which multiz writes larger than the sequence; UCSC's own MAFs have
 * tens of thousands of those per chromosome. */
if (type[0] == 's' && *retStart >= 0 && *retStart + *retSize > *retSrcSize)
    problem(w, w->lineNum, 0, "%s line end %lld is past the end of %s (size %lld)", type,
        *retStart + *retSize, src, *retSrcSize);
return TRUE;
}

static void checkOrder(struct worker *w, char *src, long long start, char strand)
/* Check the first s line of a block: its strand, and its start against the first s line
 * of the block before. */
{
if (strand == '-')
    problem(w, w->lineNum, 0, "first row of the block is on the - strand");
if (start < 0)
    return;
if (w->refStart >= 0)
    reportOrder(w, w->lineNum, src, start, w->refSrc->string, w->refStart, w->refLine);
else if (w->ix > 0 && !w->firstBlockSeen)
    {
    /* The first block of a later part: the block before it is in the part before. */
    w->firstBlockSeen = TRUE;
    if (w->direct)
        {
        /* Printing directly already, so the part before is done. */
        reportOrder(w, w->lineNum, src, start, printedRefSrc->string, printedRefStart,
            printedRefLine - w->lineBase);
        }
    else
        {
        /* Checked in waitForTurn, once the part before is done.  Its problem goes at
         * this place in the buffered output. */
        w->firstRefPending = TRUE;
        dyStringAppend(w->firstRefSrc, src);
        w->firstRefStart = start;
        w->firstRefLine = w->lineNum;
        w->firstRefOutPos = w->out->stringSize;
        if (w->itemLabel != NULL)
            dyStringAppend(w->firstRefLabel, w->itemLabel->string);
        }
    }
dyStringClear(w->refSrc);
dyStringAppend(w->refSrc, src);
w->refStart = start;
w->refLine = w->blockLine;
}

static void checkItemRange(struct worker *w, char *src, long long start, long long size,
    long long srcSize)
/* Check the first s line of a bigMaf item against the item's chrom, start and end, and
 * against the size of the chrom in the bigMaf file. */
{
w->itemRangePending = FALSE;
if (start < 0)
    return;
size_t dbSize;
char *seq = splitSrc(src, &dbSize);
char *chrom = bmChromNames[w->itemChromId];
if (!sameString(seq, chrom) || start != w->itemStart || start + size != w->itemEnd)
    problem(w, w->lineNum, 0, "first s line is %s %lld to %lld, the bigMaf item is %s %u "
        "to %u", src, start, start + size, chrom, w->itemStart, w->itemEnd);
else if (srcSize != bmChromSizes[w->itemChromId])
    problem(w, w->lineNum, 0, "first s line sequence size is %lld, the bigMaf file gives "
        "%s a size of %u", srcSize, chrom, bmChromSizes[w->itemChromId]);
}

static void checkSLine(struct worker *w, char *line)
/* Check an s line.  line is past the "s". */
{
char *src, strand;
long long start, size, srcSize;
if (!parseRowStart(w, "s", &line, &src, &start, &size, &strand, &srcSize))
    {
    w->lastRow = 0;     /* So an i or q line after it is not taken for the row before. */
    return;
    }
char *name;
checkSize(w, checkSpecies(w, src, &name), "s", src, srcSize);
if (w->itemRangePending)
    checkItemRange(w, src, start, size, srcSize);
if (w->sCount == 0)
    checkOrder(w, src, start, strand);
w->sCount++;
w->lastRow = 's';
w->lastSrc = name;
w->lastHasI = w->lastHasQ = FALSE;
w->lastTextSize = -1;

/* One pass over the text: count the dashes, note the first bad character, and find
 * the end of the field. */
char *text = line;
while (*text == ' ' || *text == '\t')
    text++;
char *s = text;
char *firstBad = NULL;
long long dashes = 0;
for (;;)
    {
    enum textClass tc = textClass[(unsigned char)*s];
    if (tc == tcBase)
        ;
    else if (tc == tcDash)
        dashes++;
    else if (tc == tcBad)
        {
        if (firstBad == NULL)
            firstBad = s;
        }
    else
        break;
    s++;
    }
long long textSize = s - text;
if (textSize == 0)
    {
    problem(w, w->lineNum, 0, "s line has too few fields");
    return;
    }
if (*skipLeadingSpaces(s) != 0)
    problem(w, w->lineNum, 0, "s line has more than 7 fields");
if (firstBad != NULL)
    problem(w, w->lineNum, 0, "s line text has character 0x%02x at column %lld",
        (unsigned char)*firstBad, (long long)(firstBad - text) + 1);
if (size >= 0 && size != textSize - dashes)
    problem(w, w->lineNum, 0, "s line size is %lld, its text has %lld letters", size,
        textSize - dashes);
w->lastTextSize = textSize;
if (w->textSize < 0)
    {
    w->textSize = textSize;
    w->textSizeLine = w->lineNum;
    }
else if (textSize != w->textSize)
    problem(w, w->lineNum, w->textSizeLine, "s line text is %lld long, line " REF_LINE
        " is %lld long", textSize, w->textSize);
}

static void checkELine(struct worker *w, char *line)
/* Check an e line.  line is past the "e". */
{
char *src, strand;
long long start, size, srcSize;
if (!parseRowStart(w, "e", &line, &src, &start, &size, &strand, &srcSize))
    {
    w->lastRow = 0;
    return;
    }
char *name;
checkSize(w, checkSpecies(w, src, &name), "e", src, srcSize);
w->lastRow = 'e';
char *status = nextField(&line);
if (status == NULL)
    {
    problem(w, w->lineNum, 0, "e line has too few fields");
    return;
    }
if (nextField(&line) != NULL)
    problem(w, w->lineNum, 0, "e line has more than 7 fields");
if (status[1] != 0 || strchr("CIMnT", status[0]) == NULL)
    problem(w, w->lineNum, 0, "e line status is '%s', expecting one of C I M n T", status);
}

static boolean followsS(struct worker *w, char *type, char *src)
/* Check that an i or q line comes after an s line for the same sequence. */
{
if (w->lastRow != 's')
    {
    problem(w, w->lineNum, 0, "%s line does not follow an s line", type);
    return FALSE;
    }
if (!sameString(src, w->lastSrc))
    {
    problem(w, w->lineNum, 0, "%s line is for %s, the s line before it is for %s", type,
        src, w->lastSrc);
    return FALSE;
    }
return TRUE;
}

static boolean isIStatus(char *s)
/* Return TRUE if s is a status an i line may have. */
{
return s[0] != 0 && s[1] == 0 && strchr("CINnMT", s[0]) != NULL;
}

static int splitFields(char *line, char **row, int maxCount)
/* Split line into at most maxCount fields.  Return the number of fields, which is
 * maxCount + 1 if there are more. */
{
int count = 0;
char *field;
while ((field = nextField(&line)) != NULL)
    {
    if (count == maxCount)
        return maxCount + 1;
    row[count++] = field;
    }
return count;
}

static void checkILine(struct worker *w, char *line)
/* Check an i line.  line is past the "i". */
{
char *row[5];
long long count;
int fieldCount = splitFields(line, row, ArraySize(row));
if (fieldCount != 5)
    {
    if (fieldCount > 5)
        problem(w, w->lineNum, 0, "i line has more than 6 fields");
    else
        problem(w, w->lineNum, 0, "i line has %d fields, expecting 6", fieldCount + 1);
    return;
    }
if (!followsS(w, "i", row[0]))
    return;
if (w->lastHasI)
    problem(w, w->lineNum, 0, "second i line for %s", row[0]);
w->lastHasI = TRUE;
if (!isIStatus(row[1]) || !isIStatus(row[3]))
    problem(w, w->lineNum, 0, "i line status is not one of C I N n M T");
if (!parseCount(row[2], &count) || !parseCount(row[4], &count))
    problem(w, w->lineNum, 0, "i line count is not a number");
}

static void checkQLine(struct worker *w, char *line)
/* Check a q line.  line is past the "q". */
{
char *row[2];
int fieldCount = splitFields(line, row, ArraySize(row));
if (fieldCount != 2)
    {
    if (fieldCount > 2)
        problem(w, w->lineNum, 0, "q line has more than 3 fields");
    else
        problem(w, w->lineNum, 0, "q line has %d fields, expecting 3", fieldCount + 1);
    return;
    }
if (!followsS(w, "q", row[0]))
    return;
if (w->lastHasQ)
    problem(w, w->lineNum, 0, "second q line for %s", row[0]);
w->lastHasQ = TRUE;
char *q = row[1];
long long qSize = strlen(q);
if (w->lastTextSize >= 0 && qSize != w->lastTextSize)
    problem(w, w->lineNum, 0, "q line is %lld long, the text of its s line is %lld long",
        qSize, w->lastTextSize);
for (; *q != 0; q++)
    {
    if (!isdigit((unsigned char)*q) && *q != 'F' && *q != '-')
        {
        problem(w, w->lineNum, 0, "q line has character 0x%02x", (unsigned char)*q);
        break;
        }
    }
}

static boolean checkHeader(struct worker *w, char *line)
/* Check the first line.  Return FALSE if it is not a header, so that it is checked as
 * an ordinary line. */
{
char *word;
if (!startsWith("##maf", line) || (line[5] != 0 && line[5] != ' ' && line[5] != '\t'))
    {
    problem(w, w->lineNum, 0, "first line is not a ##maf header");
    return FALSE;
    }
line += strlen("##maf");
while ((word = nextField(&line)) != NULL)
    {
    if (startsWith("version=", word))
        {
        if (!sameString(word, "version=1"))
            problem(w, w->lineNum, 0, "header has %s, expecting version=1", word);
        return TRUE;
        }
    }
problem(w, w->lineNum, 0, "header has no version");
return TRUE;
}

static void checkLine(struct worker *w, char *line, size_t size)
/* Check one line of size bytes. */
{
char *nul = memchr(line, 0, size);
if (nul != NULL)
    {
    problem(w, w->lineNum, 0, "line has a NUL byte at column %lld",
        (long long)(nul - line) + 1);
    return;
    }
if (size > 0 && line[size-1] == '\r')
    line[size-1] = 0;
char type = line[0];
if (w->ix == 0 && w->lineNum == 1 && checkHeader(w, line))
    return;
if ((type == 0 || type == ' ' || type == '\t') && isBlank(line))
    {
    endBlock(w);
    return;
    }
if (type == '#')
    return;
boolean typeAlone = (type != 0 && (line[1] == 0 || line[1] == ' ' || line[1] == '\t'));
if (typeAlone && type == 'a')
    startBlock(w, line + 1);
else if (typeAlone && type == 'r' && w->blockOpen)
    ;   /* A region line, which lib/maf.c reads.  Not checked. */
else if (typeAlone && (type == 's' || type == 'e' || type == 'i' || type == 'q'))
    {
    if (!w->blockOpen)
        problem(w, w->lineNum, 0, "%c line outside a block", type);
    else if (type == 's')
        checkSLine(w, line + 1);
    else if (type == 'e')
        checkELine(w, line + 1);
    else if (type == 'i')
        checkILine(w, line + 1);
    else
        checkQLine(w, line + 1);
    }
else
    {
    char start[21];
    char *s;
    safencpy(start, sizeof start, line, min(strlen(line), sizeof start - 1));
    for (s = start; *s != 0; s++)
        if (!isprint((unsigned char)*s))
            *s = '?';
    problem(w, w->lineNum, 0, "line of unknown type '%s'", start);
    }
}

static boolean isStopRequested()
/* Return TRUE once -maxProblems problems have been printed. */
{
pthreadMutexLock(&printMutex);
boolean stop = stopRequested;
pthreadMutexUnlock(&printMutex);
return stop;
}

static void checkPart(struct worker *w)
/* Check all the lines of one part. */
{
char *line;
size_t size;
while (readerNext(&w->reader, &line, &size))
    {
    w->lineNum++;
    checkLine(w, line, size);
    if (maxProblems > 0 && (w->lineNum & 0xffff) == 0 && isStopRequested())
        {
        w->stoppedEarly = TRUE;
        return;
        }
    }
/* The next part starts with an 'a' line.  If this block is still open, there is no
 * blank line before it. */
if (w->blockOpen && !w->lastPart)
    problem(w, w->lineNum + 1, 0, "'a' line with no blank line before it");
endBlock(w);
}

static void checkBigMafItem(struct worker *w, bits32 chromId, bits32 start, bits32 end,
    char *text)
/* Check one bigMaf item: its MAF text, with ';' in place of each newline. */
{
if (chromId >= bmChromCount)
    errAbort("%s has an item with chrom id %u, but only %u chroms; the file is damaged",
        fileName, chromId, bmChromCount);
dyStringClear(w->itemLabel);
dyStringPrintf(w->itemLabel, "%s:%lld-%u", bmChromNames[chromId], (long long)start + 1, end);
w->itemChromId = chromId;
w->itemStart = start;
w->itemEnd = end;
w->itemRangePending = TRUE;
if (*text == 0)
    {
    /* bigMafToMaf writes an empty line for it. */
    w->lineNum++;
    problem(w, w->lineNum, 0, "bigMaf item has no MAF text");
    }
else
    {
    /* Each piece between separators is one line of the MAF text, as bigMafToMaf writes
     * it.  A ';' at the end gives the blank line that ends the block. */
    char *line = text;
    for (;;)
        {
        size_t size = strcspn(line, ";\n");
        boolean last = (line[size] == 0);
        line[size] = 0;
        w->lineNum++;
        checkLine(w, line, size);
        if (last)
            break;
        line += size + 1;
        }
    }
/* An item is one block, with or without the blank line. */
endBlock(w);
w->itemRangePending = FALSE;
}

static size_t checkBigMafItems(struct worker *w, char *data, size_t size, bits64 offset,
    size_t *pScanned)
/* Check the whole items at the start of size bytes of uncompressed data from the data
 * block at offset.  Return the number of bytes they take.  *pScanned is the number of
 * bytes of the first item already searched for its end; it is updated for the item left
 * over. */
{
boolean isSwapped = w->bbi->isSwapped;
size_t used = 0;
size_t scanned = *pScanned;
for (;;)
    {
    char *item = data + used;
    size_t left = size - used;
    if (left < 12)
        break;
    size_t from = max(scanned, 12);
    char *nul = (from < left) ? memchr(item + from, 0, left - from) : NULL;
    if (nul == NULL)
        {
        scanned = left;
        break;
        }
    char *p = item;
    bits32 chromId = memReadBits32(&p, isSwapped);
    bits32 start = memReadBits32(&p, isSwapped);
    bits32 end = memReadBits32(&p, isSwapped);
    /* A data block can hold items of two chroms.  Like bigMafToMaf, check each item
     * with its own chrom. */
    if (chromId == w->blockChromId)
        checkBigMafItem(w, chromId, start, end, p);
    else if (chromId >= bmChromCount)
        errAbort("%s has an item with chrom id %u, but only %u chroms; the file is damaged",
            fileName, chromId, bmChromCount);
    used = nul + 1 - data;
    scanned = 0;
    if (maxProblems > 0 && ++w->itemsSincePoll >= 1000)
        {
        w->itemsSincePoll = 0;
        if (isStopRequested())
            {
            w->stoppedEarly = TRUE;
            break;
            }
        }
    }
*pScanned = scanned;
return used;
}

static void damagedBlock(bits64 offset)
/* Stop on a data block that can not be read. */
{
errAbort("%s has a damaged data block at byte %llu", fileName, (unsigned long long)offset);
}

static void inflateStart(struct worker *w)
/* Get ready for the next compressed data block. */
{
int err;
if (!w->zsInit)
    {
    err = inflateInit(&w->zs);
    w->zsInit = TRUE;
    w->itemsSize = bigMafRead;
    w->items = needLargeMem(w->itemsSize);
    }
else
    err = inflateReset(&w->zs);
if (err != Z_OK)
    errAbort("Can't start zlib to read %s: error %d", fileName, err);
w->itemsUsed = w->itemsScanned = 0;
}

static boolean inflatePiece(struct worker *w, char *in, size_t inSize, bits64 offset)
/* Uncompress the next piece of the data block at offset and check its whole items.
 * Return TRUE once the end of the block is reached. */
{
z_stream *zs = &w->zs;
zs->next_in = (Bytef *)in;
zs->avail_in = inSize;
for (;;)
    {
    if (w->itemsUsed == w->itemsSize)
        {
        /* An item longer than the buffer. */
        if (w->itemsSize >= MAX_LINE)
            damagedBlock(offset);
        w->items = needLargeMemResize(w->items, w->itemsSize * 2);
        w->itemsSize *= 2;
        }
    /* avail_out is 32 bits. */
    size_t room = w->itemsSize - w->itemsUsed;
    uInt out = (room > UINT_MAX) ? UINT_MAX : room;
    zs->next_out = (Bytef *)w->items + w->itemsUsed;
    zs->avail_out = out;
    int err = inflate(zs, Z_NO_FLUSH);
    if (err != Z_OK && err != Z_STREAM_END && err != Z_BUF_ERROR)
        damagedBlock(offset);
    size_t made = out - zs->avail_out;
    w->itemsUsed += made;
    size_t used = checkBigMafItems(w, w->items, w->itemsUsed, offset, &w->itemsScanned);
    if (w->stoppedEarly)
        return TRUE;
    if (used > 0)
        {
        memmove(w->items, w->items + used, w->itemsUsed - used);
        w->itemsUsed -= used;
        }
    if (err == Z_STREAM_END)
        {
        if (w->itemsUsed != 0 || zs->avail_in != 0)
            damagedBlock(offset);
        return TRUE;
        }
    /* Stop when all the input is taken and there was room for more output. */
    if (zs->avail_in == 0 && zs->avail_out > 0)
        return FALSE;
    if (made == 0 && zs->avail_out > 0)
        damagedBlock(offset);
    }
}

static void checkBigMafPart(struct worker *w)
/* Check the data blocks of one part of a bigMaf file.  A compressed block is uncompressed
 * a piece at a time, since some bigMaf files have blocks of a GB uncompressed. */
{
struct bbiFile *bbi = w->bbi;
boolean compressed = (bbi->uncompressBufSize > 0);
char *readBuf = NULL;
bits64 readBufSize = 0;
if (w->ix == 0)
    {
    /* bigMafToMaf writes this header, so line 2 is the first line of the first item. */
    char header[] = "##maf version=1";
    w->lineNum++;
    checkLine(w, header, strlen(header));
    }
long long i = w->firstDataBlock;
while (i < w->endDataBlock && !w->stoppedEarly)
    {
    /* Read data blocks that follow each other in the file with one read, up to
     * bigMafRead bytes.  A larger compressed block is read in pieces of that size. */
    bits64 offset = bmBlocks[i].offset;
    bits64 size = bmBlocks[i].size;
    long long j = i + 1;
    while (j < w->endDataBlock && bmBlocks[j].offset == offset + size
        && size < (bits64)bigMafRead && bmBlocks[j].size <= bigMafRead - size)
        size += bmBlocks[j++].size;
    boolean inPieces = (compressed && size > (bits64)bigMafRead);
    bits64 readSize = inPieces ? (bits64)bigMafRead : size;
    if (readSize + 1 > readBufSize)
        {
        freeMem(readBuf);
        readBufSize = readSize + 1;
        readBuf = needLargeMem(readBufSize);
        }
    udcSeek(bbi->udc, offset);
    if (inPieces)
        {
        /* One large block. */
        bits64 left = size;
        boolean done = FALSE;
        w->blockChromId = bmBlocks[i].chromId;
        inflateStart(w);
        while (left > 0 && !w->stoppedEarly)
            {
            bits64 piece = min(left, (bits64)bigMafRead);
            udcMustRead(bbi->udc, readBuf, piece);
            left -= piece;
            done = inflatePiece(w, readBuf, piece, offset);
            if (done && left > 0 && !w->stoppedEarly)
                damagedBlock(offset);
            }
        if (!done)
            damagedBlock(offset);
        }
    else
        {
        udcMustRead(bbi->udc, readBuf, size);
        char *block = readBuf;
        long long k;
        for (k = i; k < j && !w->stoppedEarly; k++)
            {
            bits64 blockSize = bmBlocks[k].size;
            w->blockChromId = bmBlocks[k].chromId;
            if (compressed)
                {
                inflateStart(w);
                if (!inflatePiece(w, block, blockSize, bmBlocks[k].offset))
                    damagedBlock(bmBlocks[k].offset);
                }
            else
                {
                size_t scanned = 0;
                if (checkBigMafItems(w, block, blockSize, bmBlocks[k].offset, &scanned)
                    != blockSize && !w->stoppedEarly)
                    damagedBlock(bmBlocks[k].offset);
                }
            block += blockSize;
            }
        }
    i = j;
    if (maxProblems > 0 && isStopRequested())
        w->stoppedEarly = TRUE;
    }
freeMem(readBuf);
if (w->zsInit)
    inflateEnd(&w->zs);
freez(&w->items);
}

static void *workerRun(void *v)
/* Check one part of the file, then print its problems in turn.  An error stops this part;
 * its problems so far are printed, and the parts after it print nothing. */
{
struct worker *w = v;
struct errCatch *errCatch = errCatchNew();
if (errCatchStart(errCatch))
    {
    if (w->bbi != NULL)
        checkBigMafPart(w);
    else
        checkPart(w);
    }
errCatchEnd(errCatch);
if (errCatch->gotError)
    w->errMessage = cloneString(errCatch->message->string);
errCatchFree(&errCatch);

if (!w->direct)
    waitForTurn(w);
pthreadMutexLock(&printMutex);
/* An error past the -maxProblems limit is not reported: one thread would have stopped
 * before reaching it. */
if (w->errMessage != NULL && failMessage == NULL && !stopRequested)
    failMessage = w->errMessage;
printedLines = w->lineBase + w->lineNum;
if (w->refStart >= 0)
    {
    dyStringClear(printedRefSrc);
    dyStringAppend(printedRefSrc, w->refSrc->string);
    printedRefStart = w->refStart;
    printedRefLine = w->lineBase + w->refLine;
    }
printTurn++;
int err = pthread_cond_broadcast(&printCond);
if (err != 0)
    errAbort("pthread_cond_broadcast failed: %s", strerror(err));
pthreadMutexUnlock(&printMutex);
fflush(stdout);
return NULL;
}

static boolean startsBlock(int fd, off_t pos, off_t fileSize)
/* Return TRUE if the line at pos, which starts with 'a', is one that checkLine takes as
 * an 'a' line: "a" alone or followed by a space or tab, with a carriage return allowed
 * only at the end, and with no NUL byte.  Parts must start only at such lines, so that
 * the output does not depend on the number of threads. */
{
char buf[4096];
off_t at = pos;
boolean first = TRUE;
for (;;)
    {
    ssize_t got = pread(fd, buf, sizeof buf, at);
    if (got < 0)
        errnoAbort("Can't read %s", fileName);
    if (first)
        {
        first = FALSE;
        if (got >= 2)
            {
            char c = buf[1];
            if (c == '\r')
                {
                if (got >= 3 && buf[2] != '\n')
                    return FALSE;
                }
            else if (c != ' ' && c != '\t' && c != '\n')
                return FALSE;
            }
        }
    char *nl = memchr(buf, '\n', got);
    ssize_t len = (nl != NULL) ? nl - buf : got;
    if (memchr(buf, 0, len) != NULL)
        return FALSE;
    if (nl != NULL || got < (ssize_t)sizeof buf || at + got >= fileSize)
        return TRUE;
    at += got;
    }
}

static off_t findBlockStart(int fd, off_t from, off_t fileSize)
/* Return the offset of the first 'a' line that starts after from, or fileSize. */
{
char buf[64 * 1024];
off_t pos = from;
for (;;)
    {
    ssize_t got = pread(fd, buf, sizeof buf, pos);
    ssize_t i;
    if (got < 0)
        errnoAbort("Can't read %s", fileName);
    if (got < 2)
        return fileSize;
    for (i = 0; i + 1 < got; i++)
        {
        if (buf[i] == '\n' && buf[i+1] == 'a' && startsBlock(fd, pos + i + 1, fileSize))
            return pos + i + 1;
        }
    pos += got - 1;
    }
}

static struct worker *workerNew(int ix)
/* Make a worker for one part of the file, with no reader yet. */
{
struct worker *w;
AllocVar(w);
w->ix = ix;
w->out = dyStringNew(0);
w->msg = dyStringNew(256);
w->speciesHash = hashNew(10);
w->dupSrc = dyStringNew(64);
w->refSrc = dyStringNew(64);
w->refStart = -1;
w->firstRefSrc = dyStringNew(64);
w->firstRefLabel = dyStringNew(64);
w->direct = (ix == 0);
return w;
}

static struct worker *textWorkerNew(int ix, int fd, boolean seekable, off_t start, off_t end)
/* Make a worker for one part of a MAF file. */
{
struct worker *w = workerNew(ix);
/* Each thread reads with its own file descriptor.  The kernel and network file systems
 * keep read-ahead state per open file, so threads that share one read many times slower. */
w->reader.fd = (seekable && ix > 0) ? mustOpenFd(fileName, O_RDONLY) : fd;
w->reader.seekable = seekable;
w->reader.pos = start;
w->reader.end = end;
/* The read buffer starts at 4 MB, or less for a small part, and grows for a longer line. */
w->reader.size = 4 * 1024 * 1024;
if (seekable && end - start + 1 < (off_t)w->reader.size)
    w->reader.size = max(end - start + 1, 64 * 1024);
w->reader.buf = needLargeMem(w->reader.size);
return w;
}

static void readAllSizes(struct slName *specList)
/* Read the -sizes files, each given as species=file. */
{
struct slName *spec;
sizesBySpecies = hashNew(8);
for (spec = specList; spec != NULL; spec = spec->next)
    {
    char *eq = strchr(spec->name, '=');
    if (eq == NULL || eq == spec->name || eq[1] == 0)
        errAbort("-sizes=%s is not species=file", spec->name);
    *eq = 0;
    if (hashLookup(sizesBySpecies, spec->name) != NULL)
        errAbort("-sizes is given twice for %s", spec->name);
    struct sizesFile *sf;
    AllocVar(sf);
    sf->fileName = eq + 1;
    sf->sizes = chromSizesRead(sf->fileName);
    hashAdd(sizesBySpecies, spec->name, sf);
    }
}

static void runWorkers(struct worker **workers, int threads)
/* Run the workers, each in its own thread if there is more than one. */
{
int i;
if (threads == 1)
    workerRun(workers[0]);
else
    {
    for (i = 0; i < threads; i++)
        pthreadCreate(&workers[i]->thread, NULL, workerRun, workers[i]);
    for (i = 0; i < threads; i++)
        pthreadJoin(&workers[i]->thread, NULL);
    }
}

static void finish(struct worker **workers, int threads)
/* Print the summary and exit. */
{
long long blockCount = 0, problemCount = 0;
int i;
for (i = 0; i < threads; i++)
    {
    blockCount += workers[i]->blockCount;
    problemCount += workers[i]->problemCount;
    }
if (failMessage != NULL)
    {
    fflush(stdout);
    errAbort("%s", failMessage);
    }
if (printedLines == 0)
    {
    printf("%s: file is empty\n", fileName);
    problemCount++;
    }
/* Decided by the limit alone, so that it does not depend on the number of threads. */
if (stopRequested)
    verbose(1, "stopped after %lld problems, the -maxProblems limit\n", printedProblems);
else
    verbose(1, "%lld blocks, %lld problems\n", blockCount, problemCount);
exit(problemCount > 0 ? 1 : 0);
}

static void bigMafValidate(char *inFile, int threads)
/* Check a bigMaf file, split by its data blocks into parts of about equal size. */
{
fileName = inFile;
initTextClass();
printedRefSrc = dyStringNew(64);
struct bbiFile *bbi = bigBedFileOpen(inFile);
if (bbi->fieldCount != 4)
    errAbort("%s is a bigBed file with %d fields, not a bigMaf file, which has 4 (bed3 "
        "plus a MAF block)", inFile, bbi->fieldCount);

/* The chroms by id.  The ids must be 0 to one less than the number of chroms. */
struct bbiChromInfo *chrom, *chromList = bbiChromList(bbi);
bits64 chromCount = bbi->chromBpt->itemCount;
if (chromCount > UINT_MAX - 1)
    errAbort("%s has %llu chroms; the file is damaged", inFile,
        (unsigned long long)chromCount);
bmChromCount = chromCount;
AllocArray(bmChromNames, max(bmChromCount, 1));
AllocArray(bmChromSizes, max(bmChromCount, 1));
for (chrom = chromList; chrom != NULL; chrom = chrom->next)
    {
    if (chrom->id >= bmChromCount || bmChromNames[chrom->id] != NULL)
        errAbort("%s has a chrom with id %u, which is out of range or repeated; the file "
            "is damaged", inFile, chrom->id);
    bmChromNames[chrom->id] = chrom->name;
    bmChromSizes[chrom->id] = chrom->size;
    }
bits32 id;
for (id = 0; id < bmChromCount; id++)
    if (bmChromNames[id] == NULL)
        errAbort("%s has no chrom with id %u; the file is damaged", inFile, id);

/* The data blocks of each chrom in turn, in name order as bigMafToMaf reads them, and in
 * file order within a chrom.  A block with items of two chroms is listed for each.  Each
 * must lie within the file. */
off_t bigBedSize = fileSize(inFile);
bbiAttachUnzoomedCir(bbi);
long long alloc = bbi->unzoomedCir->itemCount + 1;
if (alloc < 1 || (bits64)alloc > (bits64)bigBedSize)
    errAbort("%s has an index of %llu data blocks; the file is damaged", inFile,
        (unsigned long long)bbi->unzoomedCir->itemCount);
bmBlocks = needLargeMem(alloc * sizeof bmBlocks[0]);
bmBlockCount = 0;
bits64 totalSize = 0;
for (chrom = chromList; chrom != NULL; chrom = chrom->next)
    {
    struct fileOffsetSize *el, *next;
    struct fileOffsetSize *chromBlocks = cirTreeFindOverlappingBlocks(bbi->unzoomedCir,
        chrom->id, 0, 0xffffffff);
    for (el = chromBlocks; el != NULL; el = next)
        {
        next = el->next;
        if (el->size == 0 || el->size > UINT_MAX || el->offset > (bits64)bigBedSize
            || el->size > (bits64)bigBedSize - el->offset)
            errAbort("%s has a data block of %llu bytes at byte %llu, which is not within "
                "the file; the file is damaged", inFile, (unsigned long long)el->size,
                (unsigned long long)el->offset);
        if (bmBlockCount == alloc)
            {
            bmBlocks = needLargeMemResize(bmBlocks, 2 * alloc * sizeof bmBlocks[0]);
            alloc *= 2;
            }
        bmBlocks[bmBlockCount].offset = el->offset;
        bmBlocks[bmBlockCount].size = el->size;
        bmBlocks[bmBlockCount++].chromId = chrom->id;
        totalSize += el->size;
        freeMem(el);
        }
    }
verbose(2, "%lld data blocks, %llu bytes, uncompress buffer %u bytes\n", bmBlockCount,
    (unsigned long long)totalSize, bbi->uncompressBufSize);

/* Parts of about equal size in the file.  Each thread opens the file for itself. */
if (threads > 256)
    threads = 256;
if (threads < 1)
    threads = 1;
struct worker **workers;
AllocArray(workers, threads);
long long first = 0;
bits64 sizeSoFar = 0;
int t;
for (t = 0; t < threads; t++)
    {
    struct worker *w = workers[t] = workerNew(t);
    w->bbi = (t == 0) ? bbi : bigBedFileOpen(inFile);
    w->itemLabel = dyStringNew(64);
    long long end = first;
    bits64 goal = (t + 1 == threads) ? totalSize : totalSize / threads * (t + 1);
    while (end < bmBlockCount && (sizeSoFar < goal || t + 1 == threads))
        sizeSoFar += bmBlocks[end++].size;
    w->firstDataBlock = first;
    w->endDataBlock = end;
    w->lastPart = (end == bmBlockCount);
    first = end;
    }
runWorkers(workers, threads);
for (t = 0; t < threads; t++)
    bbiFileClose(&workers[t]->bbi);
finish(workers, threads);
}

void mafValidate(char *inFile, int threads)
/* mafValidate - report obvious problems in a MAF file. */
{
struct lineFile *lf = lineFileOpen(inFile, TRUE);
int fd = lf->fd;
struct stat st;
if (fstat(fd, &st) != 0)
    errnoAbort("Can't stat %s", inFile);
/* Only a regular file can be read in parts.  A pipe, a FIFO or /dev/stdin is read as a
 * stream, with one thread. */
boolean seekable = (lf->pl == NULL && S_ISREG(st.st_mode));
struct worker **workers;
int i;
off_t size = 0;

fileName = inFile;
initTextClass();
printedRefSrc = dyStringNew(64);
if (seekable)
    {
    size = st.st_size;
    }
else
    threads = 1;
if (threads > 256)
    threads = 256;
if (threads < 1)
    threads = 1;
AllocArray(workers, threads);
off_t start = 0;
for (i = 0; i < threads; i++)
    {
    off_t end = size;
    if (i + 1 < threads)
        {
        end = findBlockStart(fd, (size / threads) * (i + 1), size);
        if (end < start)
            end = start;
        }
    workers[i] = textWorkerNew(i, fd, seekable, start, end);
    workers[i]->lastPart = (end == size);
    start = end;
    }
runWorkers(workers, threads);
for (i = 0; i < threads; i++)
    {
    if (workers[i]->reader.fd != fd)
        mustCloseFd(&workers[i]->reader.fd);
    }
lineFileClose(&lf);
finish(workers, threads);
}

int main(int argc, char *argv[])
/* Process command line. */
{
optionInit(&argc, argv, options);
if (argc != 2)
    usage();
readAllSizes(optionMultiVal("sizes", NULL));
maxBuffered = optionLongLong("maxBuffered", maxBuffered);
bigMafRead = optionLongLong("bigMafRead", bigMafRead);
if (bigMafRead < 16)
    errAbort("-bigMafRead must be 16 or more");
maxProblems = optionLongLong("maxProblems", 0);
allowDuplicates = optionExists("allowDuplicates");
if (maxProblems < 0)
    errAbort("-maxProblems must be 0 or more");
if (bigBedIsFile(argv[1]))
    bigMafValidate(argv[1], optionInt("threads", 1));
else
    mafValidate(argv[1], optionInt("threads", 1));
return 0;
}
