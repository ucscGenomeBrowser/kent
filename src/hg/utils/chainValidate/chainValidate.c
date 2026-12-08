/* chainValidate - report obvious problems in a chain file. */

/* Copyright (C) 2026 The Regents of the University of California
 * See kent/LICENSE or http://genome.ucsc.edu/license/ for licensing information. */

#include <limits.h>
#include "common.h"
#include "linefile.h"
#include "hash.h"
#include "options.h"
#include "obscure.h"
#include "localmem.h"
#include "memalloc.h"
#include "bigBed.h"
#include "sig.h"
#include "portable.h"

void usage()
/* Explain usage and exit. */
{
errAbort(
"chainValidate - report obvious problems in a chain file\n"
"usage:\n"
"   chainValidate in.chain\n"
"or\n"
"   chainValidate in.bigChain.bb in.bigLink.bb\n"
"The chain file may be compressed.  Each problem is printed on one line to stdout.\n"
"The exit status is 1 if any problem was found, 0 otherwise.\n"
"Problems reported:\n"
"   - a chain header with the wrong number of fields or a field that is not a number\n"
"   - a chain ID, size, position, block size or gap above 2147483647, which other tools\n"
"     cannot read\n"
"   - a target strand other than + or a query strand other than + or -\n"
"   - a start that is not before the end, or an end past the sequence size\n"
"   - a sequence size that differs between chains, or from a chrom.sizes file\n"
"   - block lines that do not add up to the start and end in the header\n"
"   - a block size that is not positive, or a negative gap\n"
"   - a duplicate chain ID.  This is reported after all the others, once the whole\n"
"     file is read.\n"
"A bigChain file is checked as the chain file it was made from, with each chain's\n"
"links in place of its block lines.  Problems are given by item number in the\n"
"bigChain file, in the order bigBedToBed lists them.  Also reported for a bigChain:\n"
"   - a chain with no links, or whose first link is not at the chain start\n"
"   - links whose chain ID has no chain on that chromosome\n"
"   - two chains on one chromosome with the same ID.  The links cannot tell them\n"
"     apart, so their links are not checked.\n"
"   - a target size that differs from the bigChain file's chromosome list, unless\n"
"     -tSizes is given\n"
"   - a chromosome whose size differs between the bigChain and link files\n"
"options:\n"
"   -tSizes=target.chrom.sizes - check target sequence sizes against this file\n"
"   -qSizes=query.chrom.sizes - check query sequence sizes against this file\n"
"   -joinable - also report a chain that starts exactly where another chain ends on\n"
"      both assemblies, on the same strand.  Such chains could be one chain.  Most chain\n"
"      files have some, so they are not reported unless this is given.  They are\n"
"      reported last, once the whole file is read.\n"
);
}

static struct optionSpec options[] = {
    {"tSizes", OPTION_STRING},
    {"qSizes", OPTION_STRING},
    {"joinable", OPTION_BOOLEAN},
    {NULL, 0},
};

struct seqInfo
/* What we keep about one sequence name. */
    {
    long long size;             /* Size the first chain on this sequence gave. */
    int ix;                     /* Index in seqTable.names. */
    };

struct seqTable
/* The sequence names on one side of the alignment, each given a small index so
 * that the per-chain records need not hold the names. */
    {
    struct hash *hash;          /* Name to struct seqInfo. */
    char **names;               /* Indexed by seqInfo.ix; the strings belong to the hash. */
    int count, alloced;
    };

struct chainInfo
/* The chain being read.  Only one exists; it is reused for each chain. */
    {
    char id[24];                /* Chain ID as written (may be cut short), or "?" if missing. */
    long long numId;            /* Chain ID as a number, or -1 if missing or not a number. */
    long long line;             /* Line number of the chain header. */
    boolean headerOk;           /* TRUE if the header parsed and passed its own checks. */
    int tIx, qIx;               /* Sequence indexes in the target and query seqTables. */
    char qStrand;               /* + or - */
    long long tStart, tEnd, tSize;
    long long qStart, qEnd, qSize;
    long long tSum, qSum;       /* Where the blocks so far end, from tStart and qStart. */
    int blockCount;             /* Number of block lines read. */
    boolean blocksOk;           /* FALSE if any block line was bad. */
    boolean ended;              /* TRUE after the one-number last block line. */
    boolean lastLineBad;        /* TRUE if the last block line read had the wrong field count. */
    };

struct chainRec
/* What we keep about every chain until the whole file is read, for the duplicate
 * ID and abutting chain checks.  Kept small, since there may be hundreds of
 * millions of chains. */
    {
    long long id;               /* Chain ID, or -1 if missing or not a number. */
    long long tStart, tEnd, qStart, qEnd;
    long long line;             /* Line number of the chain header. */
    int tIx;                    /* Target sequence index, or -1 if the chain had a problem. */
    int qKey;                   /* Query sequence index * 2, plus 1 for the - strand. */
    };

static struct chainRec *recs = NULL;   /* Array of all kept chain records. */
static size_t recCount = 0, recAlloced = 0;

static int problemCount = 0;

/* Report chains that could be joined (the -joinable option). */
static boolean joinable = FALSE;

/* What a location number counts: a line of a chain file, or a chain item of a
 * bigChain file, in the order the file lists them. */
static char *placeWord = "line";

/* What a chain's blocks are called in messages. */
static char *blockWord = "block lines";

/* Where target sizes came from, for messages. */
static char *tSizesWhat = "the sizes file";

/* Line number of the line being read.  lf->lineIx is an int and wraps on files of
 * more than 2^31 lines, so we count lines ourselves. */
static long long lineNum = 0;

/* Number of chains read. */
static long long chainCount = 0;

static void problem(char *fileName, long long line, char *id, char *format, ...)
/* Print one problem line and count it.  id may be NULL. */
#if defined(__GNUC__)
__attribute__((format(printf, 4, 5)))
#endif
;

static void problem(char *fileName, long long line, char *id, char *format, ...)
/* Print one problem line and count it.  id may be NULL.  line is -1 for a problem
 * that is not at one line or item. */
{
va_list args;
va_start(args, format);
printf("%s", fileName);
if (line >= 0)
    printf(" %s %lld", placeWord, line);
if (id != NULL)
    printf(" chain %s", id);
printf(": ");
vprintf(format, args);
printf("\n");
va_end(args);
problemCount++;
}

static boolean parseCount(char *s, long long *ret)
/* Parse a number that may not be negative.  Return FALSE if s is not one. */
{
if (!isAllDigits(s) || strlen(s) > 15)
    return FALSE;
*ret = atoll(s);
return TRUE;
}

static boolean parseSigned(char *s, long long *ret)
/* Parse a number that may be negative.  Return FALSE if s is not one. */
{
char *digits = (*s == '-') ? s + 1 : s;
if (!isAllDigits(digits) || strlen(digits) > 15)
    return FALSE;
*ret = atoll(s);
return TRUE;
}

static boolean checkMax(char *fileName, long long line, char *id, char *what,
    long long val)
/* Report a number other chain readers cannot hold, since they keep it in an int.
 * Return FALSE if it is too large. */
{
if (val > INT_MAX)
    {
    problem(fileName, line, id, "%s %lld is above %d, the largest number other tools can read",
        what, val, INT_MAX);
    return FALSE;
    }
return TRUE;
}

static boolean isNumber(char *s)
/* Return TRUE if all of s is a number, as a chain score is written. */
{
char *end;
strtod(s, &end);
return end != s && *end == 0;
}

static void formatId(char *buf, int bufSize, long long id)
/* Write a numeric chain ID as text, or "?" if there is none. */
{
if (id < 0)
    safecpy(buf, bufSize, "?");
else
    safef(buf, bufSize, "%lld", id);
}

static struct hash *readSizes(char *fileName)
/* Read a chrom.sizes file into a hash of long long values keyed by sequence name. */
{
struct hash *hash = hashNew(0);
struct lineFile *lf = lineFileOpen(fileName, TRUE);
char *row[2];
while (lineFileRow(lf, row))
    {
    long long *size;
    lmAllocVar(hash->lm, size);
    if (!parseCount(row[1], size))
        errAbort("%s line %d: size '%s' is not a number", fileName, lf->lineIx, row[1]);
    hashAdd(hash, row[0], size);
    }
lineFileClose(&lf);
return hash;
}

static int checkSize(char *fileName, struct chainInfo *ci, char *side, char *name,
    long long size, struct hash *sizesFromFile, struct seqTable *seen, struct lm *lm)
/* Check one sequence size against the chrom.sizes file, if given, and against the
 * size the first chain on this sequence gave.  Return the sequence index. */
{
if (sizesFromFile != NULL)
    {
    long long *fileSize = hashFindVal(sizesFromFile, name);
    if (fileSize == NULL)
        problem(fileName, ci->line, ci->id, "%s sequence %s is not in the %s sizes file",
            side, name, side);
    else if (*fileSize != size)
        problem(fileName, ci->line, ci->id, "%s size of %s is %lld, %s says %lld",
            side, name, size, (*side == 't') ? tSizesWhat : "the sizes file", *fileSize);
    }
struct seqInfo *si = hashFindVal(seen->hash, name);
if (si == NULL)
    {
    lmAllocVar(lm, si);
    si->size = size;
    si->ix = seen->count;
    struct hashEl *hel = hashAdd(seen->hash, name, si);
    if (seen->count == seen->alloced)
        {
        int newAlloced = (seen->alloced == 0) ? 1024 : 2 * seen->alloced;
        ExpandArray(seen->names, seen->alloced, newAlloced);
        seen->alloced = newAlloced;
        }
    seen->names[seen->count++] = hel->name;
    }
else if (si->size != size)
    problem(fileName, ci->line, ci->id, "%s size of %s is %lld, an earlier chain said %lld",
        side, name, size, si->size);
return si->ix;
}

static void parseHeader(char *fileName, char **row, int wordCount, struct chainInfo *ci,
    struct hash *tSizes, struct hash *qSizes, struct seqTable *tSeen, struct seqTable *qSeen,
    struct lm *lm)
/* Parse and check a chain header line into ci.  ci is always filled in, so the block
 * lines after a bad header are still read and skipped. */
{
ZeroVar(ci);
ci->line = lineNum;
safecpy(ci->id, sizeof ci->id, "?");
ci->numId = -1;
ci->blocksOk = TRUE;
if (wordCount == 13)
    snprintf(ci->id, sizeof ci->id, "%s", row[12]);
if (wordCount != 12 && wordCount != 13)
    {
    problem(fileName, ci->line, NULL, "chain header has %d fields, expecting 12 or 13", wordCount);
    return;
    }
boolean ok = TRUE;
if (wordCount == 13)
    {
    if (!parseCount(row[12], &ci->numId))
        {
        ci->numId = -1;
        problem(fileName, ci->line, ci->id, "chain ID is not a number");
        ok = FALSE;
        }
    else if (!checkMax(fileName, ci->line, ci->id, "chain ID", ci->numId))
        ok = FALSE;     /* numId is kept, so the duplicate check still sees it */
    }
if (!isNumber(row[1]))
    {
    problem(fileName, ci->line, ci->id, "score '%s' is not a number", row[1]);
    ok = FALSE;
    }
if (!parseCount(row[3], &ci->tSize) || !parseCount(row[5], &ci->tStart)
    || !parseCount(row[6], &ci->tEnd))
    {
    problem(fileName, ci->line, ci->id, "target size, start or end is not a number");
    ok = FALSE;
    }
if (!parseCount(row[8], &ci->qSize) || !parseCount(row[10], &ci->qStart)
    || !parseCount(row[11], &ci->qEnd))
    {
    problem(fileName, ci->line, ci->id, "query size, start or end is not a number");
    ok = FALSE;
    }
if (!sameString(row[4], "+"))
    {
    problem(fileName, ci->line, ci->id, "target strand is '%s', expecting +", row[4]);
    ok = FALSE;
    }
if (!sameString(row[9], "+") && !sameString(row[9], "-"))
    {
    problem(fileName, ci->line, ci->id, "query strand is '%s', expecting + or -", row[9]);
    ok = FALSE;
    }
if (!ok)
    return;
if (!checkMax(fileName, ci->line, ci->id, "target size", ci->tSize)
    || !checkMax(fileName, ci->line, ci->id, "query size", ci->qSize))
    return;
char *tName = row[2], *qName = row[7];
ci->qStrand = row[9][0];
if (ci->tStart >= ci->tEnd)
    {
    problem(fileName, ci->line, ci->id, "target start %lld is not before target end %lld",
        ci->tStart, ci->tEnd);
    ok = FALSE;
    }
if (ci->qStart >= ci->qEnd)
    {
    problem(fileName, ci->line, ci->id, "query start %lld is not before query end %lld",
        ci->qStart, ci->qEnd);
    ok = FALSE;
    }
if (ci->tEnd > ci->tSize)
    {
    problem(fileName, ci->line, ci->id, "target end %lld is past the end of %s (size %lld)",
        ci->tEnd, tName, ci->tSize);
    ok = FALSE;
    }
if (ci->qEnd > ci->qSize)
    {
    problem(fileName, ci->line, ci->id, "query end %lld is past the end of %s (size %lld)",
        ci->qEnd, qName, ci->qSize);
    ok = FALSE;
    }
ci->tIx = checkSize(fileName, ci, "target", tName, ci->tSize, tSizes, tSeen, lm);
ci->qIx = checkSize(fileName, ci, "query", qName, ci->qSize, qSizes, qSeen, lm);
ci->tSum = ci->tStart;
ci->qSum = ci->qStart;
ci->headerOk = ok;
}

static void parseBlock(char *fileName, char **row, int wordCount, struct chainInfo *ci)
/* Parse and check one block line of the current chain. */
{
if (ci->ended)
    {
    problem(fileName, lineNum, ci->id, "block line after the last block (the one with one number)");
    ci->blocksOk = FALSE;
    return;
    }
ci->blockCount++;
if (wordCount != 1 && wordCount != 3)
    {
    problem(fileName, lineNum, ci->id, "block line has %d fields, expecting 1 or 3", wordCount);
    ci->blocksOk = FALSE;
    ci->lastLineBad = TRUE;
    return;
    }
ci->lastLineBad = FALSE;
long long size, dt = 0, dq = 0;
if (!parseSigned(row[0], &size) || (wordCount == 3 &&
    (!parseSigned(row[1], &dt) || !parseSigned(row[2], &dq))))
    {
    problem(fileName, lineNum, ci->id, "block line has a field that is not a number");
    ci->blocksOk = FALSE;
    ci->ended = (wordCount == 1);   // a one-field line is still the last block
    return;
    }
if (size <= 0)
    {
    problem(fileName, lineNum, ci->id, "block size %lld is not positive", size);
    ci->blocksOk = FALSE;
    }
if (dt < 0 || dq < 0)
    {
    problem(fileName, lineNum, ci->id, "negative gap (target %lld, query %lld)", dt, dq);
    ci->blocksOk = FALSE;
    }
if (!checkMax(fileName, lineNum, ci->id, "block size", size)
    || !checkMax(fileName, lineNum, ci->id, "target gap", dt)
    || !checkMax(fileName, lineNum, ci->id, "query gap", dq))
    ci->blocksOk = FALSE;
ci->tSum += size + dt;
ci->qSum += size + dq;
if (wordCount == 1)
    ci->ended = TRUE;
}

static void addRec(struct chainRec *rec)
/* Append a copy of rec to the recs array. */
{
if (recCount == recAlloced)
    {
    size_t newAlloced = (recAlloced == 0) ? 1024 * 1024 : 2 * recAlloced;
    recs = needLargeMemResize(recs, newAlloced * sizeof recs[0]);
    recAlloced = newAlloced;
    }
recs[recCount++] = *rec;
}

static void finishChain(char *fileName, struct chainInfo *ci)
/* Check that the blocks of a chain agree with its header.  Keep a record of the
 * chain if it is good, or if it has an ID to check for duplicates. */
{
boolean good = ci->headerOk && ci->blocksOk;
if (ci->blockCount == 0)
    {
    problem(fileName, ci->line, ci->id, "chain has no %s", blockWord);
    good = FALSE;
    }
else
    {
    if (!ci->ended)
        {
        if (!ci->lastLineBad)
            problem(fileName, ci->line, ci->id, "last block line has more than one number");
        good = FALSE;
        }
    boolean checkSums = good;
    if (checkSums && ci->tSum != ci->tEnd)
        {
        problem(fileName, ci->line, ci->id, "blocks end at target %lld, the header says %lld",
            ci->tSum, ci->tEnd);
        good = FALSE;
        }
    if (checkSums && ci->qSum != ci->qEnd)
        {
        problem(fileName, ci->line, ci->id, "blocks end at query %lld, the header says %lld",
            ci->qSum, ci->qEnd);
        good = FALSE;
        }
    }
if (!good && ci->numId < 0)
    return;
struct chainRec rec;
ZeroVar(&rec);
rec.id = ci->numId;
rec.line = ci->line;
rec.tIx = -1;
if (good)
    {
    rec.tStart = ci->tStart;
    rec.tEnd = ci->tEnd;
    rec.qStart = ci->qStart;
    rec.qEnd = ci->qEnd;
    rec.tIx = ci->tIx;
    rec.qKey = ci->qIx * 2 + (ci->qStrand == '-');
    }
addRec(&rec);
}

static int cmpLongLong(long long a, long long b)
/* Compare two long longs without overflow. */
{
return (a < b) ? -1 : ((a > b) ? 1 : 0);
}

static int recCmpId(const void *va, const void *vb)
/* Compare to sort records by ID, then line. */
{
const struct chainRec *a = va, *b = vb;
int diff = cmpLongLong(a->id, b->id);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static int cmpPos(int aT, int aQ, long long aTPos, long long aQPos,
    int bT, int bQ, long long bTPos, long long bQPos)
/* Compare two positions given as target index, query key (index and strand) and a
 * position on each. */
{
int diff = aT - bT;
if (diff == 0)
    diff = aQ - bQ;
if (diff == 0)
    diff = cmpLongLong(aTPos, bTPos);
if (diff == 0)
    diff = cmpLongLong(aQPos, bQPos);
return diff;
}

static int recCmpStart(const void *va, const void *vb)
/* Compare to sort records by sequences, strand, then start; records of chains with
 * problems (tIx -1) sort first. */
{
const struct chainRec *a = va, *b = vb;
int diff = cmpPos(a->tIx, a->qKey, a->tStart, a->qStart,
                  b->tIx, b->qKey, b->tStart, b->qStart);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static int endOrderCmp(const void *va, const void *vb)
/* Compare to sort indexes into recs by the record's sequences, strand, then end. */
{
const struct chainRec *a = &recs[*(const unsigned *)va];
const struct chainRec *b = &recs[*(const unsigned *)vb];
int diff = cmpPos(a->tIx, a->qKey, a->tEnd, a->qEnd,
                  b->tIx, b->qKey, b->tEnd, b->qEnd);
if (diff == 0)
    diff = cmpLongLong(a->line, b->line);
return diff;
}

static void checkDuplicateIds(char *fileName)
/* Report each chain whose ID an earlier chain already used.  Sorts recs by ID. */
{
qsort(recs, recCount, sizeof recs[0], recCmpId);
size_t i, first = 0;
for (i = 0; i < recCount; ++i)
    {
    if (recs[i].id < 0)
        {
        first = i + 1;
        continue;
        }
    if (recs[i].id != recs[first].id)
        first = i;
    else if (i != first)
        {
        char idBuf[32];
        formatId(idBuf, sizeof idBuf, recs[i].id);
        problem(fileName, recs[i].line, idBuf, "duplicate chain ID, first used on %s %lld",
            placeWord, recs[first].line);
        }
    }
}

static void checkAbutting(char *fileName, struct seqTable *tSeen, struct seqTable *qSeen)
/* Report each chain that starts exactly where another chain ends on both assemblies.
 * Sorts recs by start, and walks them against an index sorted by end. */
{
qsort(recs, recCount, sizeof recs[0], recCmpStart);
size_t firstGood = 0;
while (firstGood < recCount && recs[firstGood].tIx < 0)
    ++firstGood;
size_t goodCount = recCount - firstGood;
if (recCount > 0xffffffffULL)   /* endOrder holds indexes into recs as unsigned */
    errAbort("too many chains (%llu) for checkAbutting", (unsigned long long)recCount);
unsigned *endOrder = needLargeMem((goodCount + 1) * sizeof endOrder[0]);
size_t i;
for (i = 0; i < goodCount; ++i)
    endOrder[i] = firstGood + i;
qsort(endOrder, goodCount, sizeof endOrder[0], endOrderCmp);

size_t s = firstGood, e = 0;
while (s < recCount && e < goodCount)
    {
    struct chainRec *start = &recs[s];
    struct chainRec *end = &recs[endOrder[e]];
    int diff = cmpPos(start->tIx, start->qKey, start->tStart, start->qStart,
                      end->tIx, end->qKey, end->tEnd, end->qEnd);
    if (diff < 0)
        ++s;
    else if (diff > 0)
        ++e;
    else
        {
        /* Report this start against every chain ending here, then go on to the next
         * start, which may match the same ends. */
        size_t e2;
        for (e2 = e; e2 < goodCount; ++e2)
            {
            struct chainRec *prev = &recs[endOrder[e2]];
            if (cmpPos(start->tIx, start->qKey, start->tStart, start->qStart,
                       prev->tIx, prev->qKey, prev->tEnd, prev->qEnd) != 0)
                break;
            char idBuf[32], prevIdBuf[32];
            formatId(idBuf, sizeof idBuf, start->id);
            formatId(prevIdBuf, sizeof prevIdBuf, prev->id);
            problem(fileName, start->line, idBuf, "starts where chain %s (%s %lld) ends, at target "
                "%s:%lld and query %s:%lld (%c strand); they could be one chain",
                prevIdBuf, placeWord, prev->line, tSeen->names[start->tIx], start->tStart,
                qSeen->names[start->qKey / 2], start->qStart,
                (start->qKey & 1) ? '-' : '+');
            }
        ++s;
        }
    }
freeMem(endOrder);
}

static void chainFileRead(char *inFile, struct hash *tSizes, struct hash *qSizes,
    struct seqTable *tSeen, struct seqTable *qSeen, struct lm *lm)
/* Read and check every chain in a chain file. */
{
struct lineFile *lf = lineFileOpen(inFile, TRUE);
struct chainInfo ci;
boolean inChain = FALSE;
char *line;
char *row[14];
while (lineFileNext(lf, &line, NULL))
    {
    ++lineNum;
    line = skipLeadingSpaces(line);
    if (line[0] == 0 || line[0] == '#')
        continue;   /* blank or comment line, as lineFileNextReal skips */
    // Count all the fields first: row only holds the first few.
    int wordCount = chopByWhite(line, NULL, 0);
    chopByWhite(line, row, ArraySize(row));
    if (sameString(row[0], "chain"))
        {
        if (inChain)
            finishChain(inFile, &ci);
        parseHeader(inFile, row, wordCount, &ci, tSizes, qSizes, tSeen, qSeen, lm);
        inChain = TRUE;
        chainCount++;
        }
    else if (!inChain)
        problem(inFile, lineNum, NULL, "line before the first chain header");
    else
        parseBlock(inFile, row, wordCount, &ci);
    }
if (inChain)
    finishChain(inFile, &ci);
lineFileClose(&lf);
}

struct linkRec
/* One block of a chain, from the link file. */
    {
    struct linkRec *next;
    long long tStart, tEnd, qStart;
    };

struct linkGroup
/* The links on one chromosome that name one chain ID. */
    {
    struct linkGroup *next;     /* In order of first use, by a link or a chain. */
    char *name;                 /* The chain ID. */
    struct linkRec *links;      /* In file order, which is target start order. */
    int linkCount;              /* Number of links. */
    int chainCount;             /* Number of chains on this chromosome with this ID. */
    };

struct chainItem
/* One item of a bigChain file, its fields split apart. */
    {
    struct chainItem *next;
    char startBuf[16], endBuf[16];  /* The target start and end as text. */
    char *name, *strand, *tSize, *qName, *qSize, *qStart, *qEnd, *chainScore;
    };

static struct bbiFile *openBigChainFile(char *fileName, int fieldCount, int bedFieldCount,
    char *what)
/* Open a bigBed and check that it has the fields of a bigChain or bigLink file: fieldCount
 * fields, of which the first bedFieldCount are standard BED fields. */
{
struct bbiFile *bbi = bigBedFileOpen(fileName);
if (bbi->fieldCount != fieldCount || bbi->definedFieldCount != bedFieldCount)
    {
    char type[32];
    int extra = bbi->fieldCount - bbi->definedFieldCount;
    if (extra > 0)
        safef(type, sizeof type, "bed%d+%d", bbi->definedFieldCount, extra);
    else
        safef(type, sizeof type, "bed%d", bbi->definedFieldCount);
    errAbort("%s is a %s file, a %s file is bed%d+%d.  Give the bigChain file first, "
        "then its link file.", fileName, type, what, bedFieldCount, fieldCount - bedFieldCount);
    }
return bbi;
}

static void chopItem(char *fileName, char *chrom, struct bigBedInterval *bb, char **row,
    int fieldCount)
/* Split the fields after chromEnd of a bigBed item in place, in its local memory.  Stop
 * with an error if there are not fieldCount of them.  row must hold fieldCount + 1. */
{
int count = (bb->rest == NULL) ? 0 : chopByChar(bb->rest, '\t', row, fieldCount + 1);
if (count != fieldCount)
    errAbort("%s: the item at %s:%u has %d fields after chromEnd, it should have %d; "
        "the file is damaged", fileName, chrom, bb->start, count, fieldCount);
}

static struct linkGroup *findOrAddGroup(struct hash *hash, struct linkGroup **pList,
    char *name, struct lm *lm)
/* Return the link group for a chain ID, making an empty one if there is none. */
{
struct linkGroup *group = hashFindVal(hash, name);
if (group == NULL)
    {
    lmAllocVar(lm, group);
    group->name = name;
    hashAdd(hash, name, group);
    slAddHead(pList, group);
    }
return group;
}

static void feedLinks(char *fileName, struct chainInfo *ci, struct linkRec *links)
/* Turn the links of one chain into chain block lines and check them as such. */
{
if (links != NULL && ci->headerOk
    && (links->tStart != ci->tStart || links->qStart != ci->qStart))
    {
    problem(fileName, ci->line, ci->id, "first link starts at target %lld and query %lld, "
        "the chain starts at target %lld and query %lld",
        links->tStart, links->qStart, ci->tStart, ci->qStart);
    ci->blocksOk = FALSE;
    }
struct linkRec *link;
for (link = links; link != NULL; link = link->next)
    {
    char sizeBuf[32], dtBuf[32], dqBuf[32];
    char *row[3] = {sizeBuf, dtBuf, dqBuf};
    long long size = link->tEnd - link->tStart;
    safef(sizeBuf, sizeof sizeBuf, "%lld", size);
    struct linkRec *next = link->next;
    if (next == NULL)
        parseBlock(fileName, row, 1, ci);
    else
        {
        safef(dtBuf, sizeof dtBuf, "%lld", next->tStart - link->tEnd);
        safef(dqBuf, sizeof dqBuf, "%lld", next->qStart - (link->qStart + size));
        parseBlock(fileName, row, 3, ci);
        }
    }
}

static void bigChainChrom(char *chainFile, struct bbiFile *chainBbi, char *linkFile,
    struct bbiFile *linkBbi, char *chrom, bits32 chromSize, bits32 linkChromSize,
    struct hash *tSizes,
    struct hash *qSizes, struct seqTable *tSeen, struct seqTable *qSeen, struct lm *seqLm)
/* Read and check the chains and links on one chromosome.  Each item is split once, in
 * place, so every string points into this chromosome's local memory. */
{
struct lm *lm = lmInit(0);
/* Most chromosomes have few chain IDs: start small and let the hash grow. */
struct hash *groups = hashNew(6);
struct linkGroup *group, *groupList = NULL;
char *row[10];

/* Group the links by chain ID.  Read to the end of the chromosome as the link file has it,
 * so links past the end the bigChain file gives are seen too. */
struct bigBedInterval *bb, *linkList = NULL;
if (linkChromSize > 0)
    linkList = bigBedIntervalQuery(linkBbi, chrom, 0, linkChromSize, 0, lm);
for (bb = linkList; bb != NULL; bb = bb->next)
    {
    chopItem(linkFile, chrom, bb, row, 2);
    struct linkRec *link;
    lmAllocVar(lm, link);
    link->tStart = bb->start;
    link->tEnd = bb->end;
    if (!parseCount(row[1], &link->qStart))
        {
        problem(linkFile, -1, row[0], "link at %s:%u has query start '%s', not a number",
            chrom, bb->start, row[1]);
        continue;
        }
    group = findOrAddGroup(groups, &groupList, row[0], lm);
    slAddHead(&group->links, link);
    group->linkCount++;
    }

/* Split the chains and count the chains with each ID, so links shared by two chains
 * are not checked. */
struct chainItem *item, *itemList = NULL;
struct bigBedInterval *chainList = bigBedIntervalQuery(chainBbi, chrom, 0, chromSize, 0, lm);
for (bb = chainList; bb != NULL; bb = bb->next)
    {
    chopItem(chainFile, chrom, bb, row, 9);
    lmAllocVar(lm, item);
    safef(item->startBuf, sizeof item->startBuf, "%u", bb->start);
    safef(item->endBuf, sizeof item->endBuf, "%u", bb->end);
    item->name = row[0];
    item->strand = row[2];
    item->tSize = row[3];
    item->qName = row[4];
    item->qSize = row[5];
    item->qStart = row[6];
    item->qEnd = row[7];
    item->chainScore = row[8];
    slAddHead(&itemList, item);
    findOrAddGroup(groups, &groupList, item->name, lm)->chainCount++;
    }
slReverse(&itemList);
slReverse(&groupList);
for (group = groupList; group != NULL; group = group->next)
    slReverse(&group->links);

for (item = itemList; item != NULL; item = item->next)
    {
    lineNum = ++chainCount;
    /* The same fields in the order of a chain header line. */
    char *header[13] = {"chain", item->chainScore, chrom, item->tSize, "+", item->startBuf,
                        item->endBuf, item->qName, item->qSize, item->strand, item->qStart,
                        item->qEnd, item->name};
    struct chainInfo ci;
    parseHeader(chainFile, header, ArraySize(header), &ci, tSizes, qSizes, tSeen, qSeen,
        seqLm);
    group = hashMustFindVal(groups, item->name);
    if (group->chainCount > 1)
        {
        problem(chainFile, ci.line, ci.id, "another chain on %s has this ID, so the links "
            "cannot tell the two apart; links not checked", chrom);
        ci.blockCount = 1;
        ci.ended = TRUE;
        ci.blocksOk = FALSE;
        }
    else
        feedLinks(chainFile, &ci, group->links);
    finishChain(chainFile, &ci);
    }

/* Links that name no chain on this chromosome, one report per ID, in link file order. */
for (group = groupList; group != NULL; group = group->next)
    {
    if (group->chainCount > 0 || group->links == NULL)
        continue;
    problem(linkFile, -1, group->name, "%d link%s on %s, starting at %s:%lld, but no chain "
        "on %s has this ID", group->linkCount, (group->linkCount == 1) ? "" : "s", chrom,
        chrom, group->links->tStart, chrom);
    }
hashFree(&groups);
lmCleanup(&lm);
}

static void bigChainRead(char *chainFile, char *linkFile, struct hash *tSizes,
    struct hash *qSizes, struct seqTable *tSeen, struct seqTable *qSeen, struct lm *lm)
/* Read and check every chain in a bigChain file and its link file. */
{
placeWord = "item";
blockWord = "links in the link file";
struct bbiFile *chainBbi = openBigChainFile(chainFile, 12, 6, "bigChain");
struct bbiFile *linkBbi = openBigChainFile(linkFile, 5, 4, "bigLink");
struct bbiChromInfo *chrom, *chromList = bbiChromList(chainBbi);
struct bbiChromInfo *linkChromList = bbiChromList(linkBbi);
struct hash *chainChroms = hashNew(0);
struct hash *linkChroms = hashNew(0);
for (chrom = linkChromList; chrom != NULL; chrom = chrom->next)
    hashAdd(linkChroms, chrom->name, chrom);
if (tSizes == NULL)
    {
    /* Check the target sizes in the chains against the bigChain's own list. */
    tSizes = hashNew(0);
    tSizesWhat = "the bigChain chromosome list";
    for (chrom = chromList; chrom != NULL; chrom = chrom->next)
        {
        long long *size;
        lmAllocVar(tSizes->lm, size);
        *size = chrom->size;
        hashAdd(tSizes, chrom->name, size);
        }
    }
for (chrom = chromList; chrom != NULL; chrom = chrom->next)
    {
    hashAdd(chainChroms, chrom->name, NULL);
    struct bbiChromInfo *linkChrom = hashFindVal(linkChroms, chrom->name);
    bits32 linkChromSize = (linkChrom == NULL) ? 0 : linkChrom->size;
    if (linkChrom != NULL && linkChromSize != chrom->size)
        problem(linkFile, -1, NULL, "size of %s is %u, %s says %u", chrom->name,
            linkChromSize, chainFile, chrom->size);
    bigChainChrom(chainFile, chainBbi, linkFile, linkBbi, chrom->name, chrom->size,
        linkChromSize, tSizes, qSizes, tSeen, qSeen, lm);
    }

/* Links on a chromosome that has no chains at all. */
for (chrom = linkChromList; chrom != NULL; chrom = chrom->next)
    {
    if (hashLookup(chainChroms, chrom->name))
        continue;
    struct lm *chromLm = lmInit(0);
    struct bigBedInterval *linkList = bigBedIntervalQuery(linkBbi, chrom->name, 0,
        chrom->size, 0, chromLm);
    int linkCount = slCount(linkList);
    if (linkCount > 0)
        problem(linkFile, -1, NULL, "%d link%s on %s, which has no chains in %s",
            linkCount, (linkCount == 1) ? "" : "s", chrom->name, chainFile);
    lmCleanup(&chromLm);
    }
bbiChromInfoFreeList(&linkChromList);
bbiChromInfoFreeList(&chromList);
hashFree(&chainChroms);
hashFree(&linkChroms);
bbiFileClose(&linkBbi);
bbiFileClose(&chainBbi);
}

void chainValidate(char *inFile, char *linkFile, char *tSizesFile, char *qSizesFile)
/* chainValidate - report obvious problems in a chain file, or in a bigChain file and
 * its link file if linkFile is not NULL. */
{
struct hash *tSizes = (tSizesFile != NULL) ? readSizes(tSizesFile) : NULL;
struct hash *qSizes = (qSizesFile != NULL) ? readSizes(qSizesFile) : NULL;
struct seqTable tSeen = {hashNew(0), NULL, 0, 0};
struct seqTable qSeen = {hashNew(0), NULL, 0, 0};
struct lm *lm = lmInit(0);
if (linkFile != NULL)
    bigChainRead(inFile, linkFile, tSizes, qSizes, &tSeen, &qSeen, lm);
else
    chainFileRead(inFile, tSizes, qSizes, &tSeen, &qSeen, lm);
checkDuplicateIds(inFile);
if (joinable)
    checkAbutting(inFile, &tSeen, &qSeen);
verbose(1, "%lld chains, %d problems\n", chainCount, problemCount);
freez(&recs);
}

static boolean startsWithBigBedSig(char *fileName)
/* Return TRUE if a local file begins with the bigBed signature.  Only the start is
 * read, so an empty or compressed chain file is fine.  Only a regular file is read: from
 * a pipe such as /dev/stdin, the read would take data that the chain reader needs. */
{
if (!isRegularFile(fileName))
    return FALSE;
FILE *f = mustOpen(fileName, "r");
bits32 magic = 0;
boolean isBig = (fread(&magic, sizeof magic, 1, f) == 1)
    && (magic == bigBedSig || byteSwap32(magic) == bigBedSig);
carefulClose(&f);
return isBig;
}

int main(int argc, char *argv[])
/* Process command line. */
{
optionInit(&argc, argv, options);
joinable = optionExists("joinable");
if (argc != 2 && argc != 3)
    usage();
if (argc == 2 && startsWithBigBedSig(argv[1]))
    errAbort("%s is a bigBed file.  To check a bigChain, give its link file too:\n"
        "   chainValidate %s link.bb", argv[1], argv[1]);
/* The chain record array is one block, over the default 16 GB limit when a file has
 * more than about 300 million chains. */
setMaxAlloc((size_t)1024 * 1024 * 1024 * 1024);
chainValidate(argv[1], (argc == 3) ? argv[2] : NULL, optionVal("tSizes", NULL),
    optionVal("qSizes", NULL));
return (problemCount > 0) ? 1 : 0;
}
